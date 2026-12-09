// A stand-in for Cloudflare's TURN service on this PC, for the proof of concept's tests.
//
//   local_turn [--turn-port 3478] [--proxy-port 3479] [--api-port 8788] [--relay-ports 53000-53999]
//
// Three parts:
//  - libjuice's TURN server on 127.0.0.1:<turn-port>, relaying from <relay-ports>.
//  - A counting proxy on 127.0.0.1:<proxy-port>, the address games are given: it forwards to the TURN
//    server, counts every datagram each way per client (what Cloudflare would bill is TURN to
//    client), learns each client's credential from its requests, and drops a revoked credential's
//    traffic, which is what a revoke at Cloudflare does.
//  - Cloudflare's credential and analytics APIs, faked on http://127.0.0.1:<api-port>, for the
//    signalling Worker's TURN_API and ANALYTICS_API settings (signal/README.md):
//      POST /v1/turn/keys/<key>/credentials/generate-ice-servers   {ttl, customIdentifier}
//      POST /v1/turn/keys/<key>/credentials/<username>/revoke
//      POST /graphql                                                usage, month or per credential
//      GET  /stats                                                  the proxy's counts
// Everything binds to 127.0.0.1 only.
#ifdef _WIN32
#define NOMINMAX
#endif
#include <juice/juice.h>
#include <nlohmann/json.hpp>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using socklen = int;
#define CLOSESOCK closesocket
#define POLL WSAPoll
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#define POLL poll
using SOCKET = int;
using socklen = socklen_t;
#define INVALID_SOCKET (-1)
#define CLOSESOCK close
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

using Json = nlohmann::json;

namespace {

struct Client {
	SOCKET upstream = INVALID_SOCKET;
	sockaddr_in address{};
	std::string username;
	bool allocated = false; // the TURN server has answered an Allocate on this upstream
	std::string allocateId;  // the transaction id of the last Allocate request (a resend keeps it)
	uint64_t toServerBytes = 0, toServerPackets = 0; // client to TURN
	uint64_t toClientBytes = 0, toClientPackets = 0; // TURN to client (Cloudflare's egress)
	uint64_t dropped = 0;
};

std::mutex gMutex;
std::map<std::string, Client> gClients; // by "ip:port"
std::map<std::string, std::string> gIdentifiers; // username -> customIdentifier
std::set<std::string> gRevoked;
std::vector<std::string> gRevokeLog;
juice_server_t *gServer = nullptr;
std::atomic<bool> gRunning{true};

std::string Key(const sockaddr_in &a) {
	char ip[INET_ADDRSTRLEN] = {};
	inet_ntop(AF_INET, &a.sin_addr, ip, sizeof ip);
	return std::string(ip) + ":" + std::to_string(ntohs(a.sin_port));
}

// The USERNAME attribute of a STUN request, if the datagram is one.
std::string StunUsername(const unsigned char *p, size_t n) {
	if (n < 20 || (p[0] & 0xC0) != 0 || p[4] != 0x21 || p[5] != 0x12 || p[6] != 0xA4 || p[7] != 0x42)
		return {};
	size_t length = (size_t(p[2]) << 8) | p[3];
	size_t end = std::min(n, 20 + length);
	for (size_t at = 20; at + 4 <= end;) {
		unsigned type = (unsigned(p[at]) << 8) | p[at + 1];
		size_t len = (size_t(p[at + 2]) << 8) | p[at + 3];
		if (at + 4 + len > end)
			break;
		if (type == 0x0006)
			return std::string(reinterpret_cast<const char *>(p + at + 4), len);
		at += 4 + ((len + 3) & ~size_t(3));
	}
	return {};
}

SOCKET UdpSocket(uint16_t port) {
	SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	sockaddr_in a{};
	a.sin_family = AF_INET;
	a.sin_port = htons(port);
	inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
	if (s == INVALID_SOCKET || bind(s, reinterpret_cast<sockaddr *>(&a), sizeof a) != 0) {
		std::fprintf(stderr, "local_turn: cannot bind UDP 127.0.0.1:%u\n", port);
		std::exit(1);
	}
	return s;
}

void Proxy(uint16_t proxyPort, uint16_t turnPort) {
	SOCKET front = UdpSocket(proxyPort);
	sockaddr_in turn{};
	turn.sin_family = AF_INET;
	turn.sin_port = htons(turnPort);
	inet_pton(AF_INET, "127.0.0.1", &turn.sin_addr);
	std::vector<unsigned char> buffer(65536);
	// poll, not select: Windows' fd_set holds only 64 sockets, and a test session makes hundreds of clients
	std::vector<pollfd> fds;
	std::vector<Client *> owners;
	while (gRunning) {
		fds.assign(1, pollfd{front, POLLIN, 0});
		owners.assign(1, nullptr);
		{
			std::lock_guard lock(gMutex);
			for (auto &[key, c] : gClients)
				if (c.upstream != INVALID_SOCKET) {
					fds.push_back(pollfd{c.upstream, POLLIN, 0});
					owners.push_back(&c);
				}
		}
		if (POLL(fds.data(), static_cast<unsigned long>(fds.size()), 200) <= 0)
			continue;
		std::lock_guard lock(gMutex);
		if (fds[0].revents & POLLIN) {
			sockaddr_in from{};
			socklen len = sizeof from;
			int n = recvfrom(front, reinterpret_cast<char *>(buffer.data()), int(buffer.size()), 0,
			                 reinterpret_cast<sockaddr *>(&from), &len);
			if (n > 0) {
				Client &c = gClients[Key(from)];
				// A new Allocate after one succeeded, or under a revoked credential, is a new client on a
				// reused port (a test run after another): it starts afresh, with a new upstream as a new
				// 5-tuple would have at a real server, and its credential learned again (the first Allocate
				// carries none). A resent Allocate (the same transaction id, a reply crossing it) is not.
				const bool allocate = n >= 20 && buffer[0] == 0x00 && buffer[1] == 0x03;
				const std::string id = allocate ? std::string(reinterpret_cast<const char *>(buffer.data()) + 8, 12) : "";
				if (allocate && ((c.allocated && id != c.allocateId) || gRevoked.count(c.username))) {
					if (c.upstream != INVALID_SOCKET)
						CLOSESOCK(c.upstream);
					c.upstream = INVALID_SOCKET;
					c.allocated = false;
					c.username.clear();
				}
				if (allocate)
					c.allocateId = id;
				if (c.upstream == INVALID_SOCKET) {
					c.upstream = UdpSocket(0);
					c.address = from;
					connect(c.upstream, reinterpret_cast<sockaddr *>(&turn), sizeof turn);
				}
				if (auto user = StunUsername(buffer.data(), size_t(n)); !user.empty())
					c.username = user;
				if (!c.username.empty() && gRevoked.count(c.username)) {
					++c.dropped;
				} else {
					c.toServerBytes += n;
					++c.toServerPackets;
					send(c.upstream, reinterpret_cast<const char *>(buffer.data()), n, 0);
				}
			}
		}
		for (size_t i = 1; i < fds.size(); ++i) {
			Client &c = *owners[i];
			// a client restarted above has a new upstream: the old one's readiness no longer applies
			if (!(fds[i].revents & POLLIN) || c.upstream != fds[i].fd)
				continue;
			int n = recv(c.upstream, reinterpret_cast<char *>(buffer.data()), int(buffer.size()), 0);
			if (n <= 0)
				continue;
			if (!c.username.empty() && gRevoked.count(c.username)) {
				++c.dropped;
				continue;
			}
			if (n >= 20 && buffer[0] == 0x01 && buffer[1] == 0x03)
				c.allocated = true; // Allocate success response
			c.toClientBytes += n;
			++c.toClientPackets;
			sendto(front, reinterpret_cast<const char *>(buffer.data()), n, 0,
			       reinterpret_cast<const sockaddr *>(&c.address), sizeof c.address);
		}
	}
}

Json Stats() {
	Json clients = Json::array();
	uint64_t egress = 0;
	for (auto &[key, c] : gClients) {
		egress += c.toClientBytes;
		clients.push_back({{"client", key},
		                   {"username", c.username},
		                   {"customIdentifier", gIdentifiers.count(c.username) ? gIdentifiers[c.username] : ""},
		                   {"revoked", gRevoked.count(c.username) > 0},
		                   {"toServerBytes", c.toServerBytes},
		                   {"toServerPackets", c.toServerPackets},
		                   {"toClientBytes", c.toClientBytes},
		                   {"toClientPackets", c.toClientPackets},
		                   {"dropped", c.dropped}});
	}
	return {{"clients", clients}, {"egressBytes", egress}, {"revoked", gRevokeLog}};
}

std::string RandomText(size_t length) {
	static std::mt19937_64 random{std::random_device{}()};
	static const char letters[] = "abcdefghijklmnopqrstuvwxyz234567";
	std::string text;
	for (size_t i = 0; i < length; ++i)
		text += letters[random() % 32];
	return text;
}

// One HTTP answer: status, JSON body (or none).
std::string Answer(const std::string &method, const std::string &path, const std::string &body, uint16_t proxyPort) {
	auto reply = [](int status, const Json *json) {
		std::string text = json ? json->dump() : "";
		const char *reason = status == 200 ? "OK" : status == 201 ? "Created" : status == 204 ? "No Content" : "Not Found";
		return "HTTP/1.1 " + std::to_string(status) + " " + reason +
		       "\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: " +
		       std::to_string(text.size()) + "\r\n\r\n" + text;
	};
	std::lock_guard lock(gMutex);
	const std::string keys = "/v1/turn/keys/";
	if (method == "GET" && path == "/stats") {
		Json stats = Stats();
		return reply(200, &stats);
	}
	if (method == "POST" && path.starts_with(keys) && path.ends_with("/credentials/generate-ice-servers")) {
		auto request = Json::parse(body, nullptr, false);
		int ttl = request.is_object() ? request.value("ttl", 0) : 0;
		if (ttl <= 0 || ttl > 172800)
			return reply(404, nullptr);
		std::string username = "u" + RandomText(15), password = RandomText(24);
		// One allocation per peer connection: a Private player in a game of eight holds seven.
		juice_server_credentials_t credentials{username.c_str(), password.c_str(), 16};
		if (juice_server_add_credentials(gServer, &credentials, static_cast<unsigned long>(ttl) * 1000) < 0)
			return reply(404, nullptr);
		gIdentifiers[username] = request.value("customIdentifier", "");
		std::string turn = "turn:127.0.0.1:" + std::to_string(proxyPort);
		Json answer = {{"iceServers",
		                {{{"urls", {"stun:127.0.0.1:" + std::to_string(proxyPort)}}},
		                 {{"urls", {turn + "?transport=udp", turn + "?transport=tcp"}},
		                  {"username", username},
		                  {"credential", password}}}}};
		std::printf("issued %s (%s), %d s\n", username.c_str(), gIdentifiers[username].c_str(), ttl);
		std::fflush(stdout);
		return reply(201, &answer);
	}
	if (method == "POST" && path.starts_with(keys) && path.ends_with("/revoke")) {
		auto end = path.size() - 7;
		auto start = path.rfind('/', end - 1) + 1;
		std::string username = path.substr(start, end - start);
		gRevoked.insert(username);
		gRevokeLog.push_back(username);
		std::printf("revoked %s\n", username.c_str());
		std::fflush(stdout);
		return reply(204, nullptr);
	}
	if (method == "POST" && path == "/graphql") {
		auto request = Json::parse(body, nullptr, false);
		std::string query = request.is_object() ? request.value("query", "") : "";
		Json groups = Json::array();
		if (query.find("RelayMonth") != std::string::npos) {
			groups.push_back({{"sum", {{"egressBytes", Stats()["egressBytes"]}}}});
		} else {
			std::map<std::string, uint64_t> byIdentifier;
			for (auto &[key, c] : gClients)
				if (gIdentifiers.count(c.username))
					byIdentifier[gIdentifiers[c.username]] += c.toClientBytes;
			for (auto &[id, bytes] : byIdentifier)
				groups.push_back({{"dimensions", {{"customIdentifier", id}}}, {"sum", {{"egressBytes", bytes}}}});
		}
		Json answer = {{"data", {{"viewer", {{"accounts", {{{"callsTurnUsageAdaptiveGroups", groups}}}}}}}}};
		return reply(200, &answer);
	}
	return reply(404, nullptr);
}

void Api(uint16_t apiPort, uint16_t proxyPort) {
	SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	sockaddr_in a{};
	a.sin_family = AF_INET;
	a.sin_port = htons(apiPort);
	inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
	if (bind(listener, reinterpret_cast<sockaddr *>(&a), sizeof a) != 0 || listen(listener, 16) != 0) {
		std::fprintf(stderr, "local_turn: cannot listen on 127.0.0.1:%u\n", apiPort);
		std::exit(1);
	}
	while (gRunning) {
		SOCKET s = accept(listener, nullptr, nullptr);
		if (s == INVALID_SOCKET)
			continue;
		std::string request;
		char chunk[4096];
		size_t headerEnd = std::string::npos, wanted = 0;
		while (request.size() < 65536) {
			int n = recv(s, chunk, sizeof chunk, 0);
			if (n <= 0)
				break;
			request.append(chunk, size_t(n));
			if (headerEnd == std::string::npos && (headerEnd = request.find("\r\n\r\n")) != std::string::npos) {
				std::string head = request.substr(0, headerEnd);
				for (auto &ch : head)
					ch = char(std::tolower(static_cast<unsigned char>(ch)));
				auto at = head.find("content-length:");
				wanted = at == std::string::npos ? 0 : std::strtoul(head.c_str() + at + 15, nullptr, 10);
			}
			if (headerEnd != std::string::npos && request.size() >= headerEnd + 4 + wanted)
				break;
		}
		std::string method = request.substr(0, request.find(' '));
		auto pathStart = request.find(' ') + 1;
		std::string path = request.substr(pathStart, request.find(' ', pathStart) - pathStart);
		std::string body = headerEnd == std::string::npos ? "" : request.substr(headerEnd + 4);
		std::string reply = Answer(method, path, body, proxyPort);
		send(s, reply.data(), int(reply.size()), 0);
		CLOSESOCK(s);
	}
}

uint16_t Arg(int argc, char **argv, const char *name, uint16_t fallback) {
	for (int i = 1; i + 1 < argc; ++i)
		if (std::strcmp(argv[i], name) == 0)
			return uint16_t(std::atoi(argv[i + 1]));
	return fallback;
}

} // namespace

int main(int argc, char **argv) {
#ifdef _WIN32
	WSADATA wsa;
	WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
	uint16_t turnPort = Arg(argc, argv, "--turn-port", 3478);
	uint16_t proxyPort = Arg(argc, argv, "--proxy-port", 3479);
	uint16_t apiPort = Arg(argc, argv, "--api-port", 8788);
	uint16_t relayBegin = 53000, relayEnd = 53999;
	for (int i = 1; i + 1 < argc; ++i)
		if (std::strcmp(argv[i], "--relay-ports") == 0)
			std::sscanf(argv[i + 1], "%hu-%hu", &relayBegin, &relayEnd);

	juice_set_log_level(JUICE_LOG_LEVEL_WARN);
	juice_server_config_t config{};
	config.max_allocations = 4096; // libjuice clients never release an allocation: each stays until its lifetime ends
	config.max_peers = 16;
	config.bind_address = "127.0.0.1";
	config.port = turnPort;
	config.relay_port_range_begin = relayBegin;
	config.relay_port_range_end = relayEnd;
	config.realm = "local";
	gServer = juice_server_create(&config);
	if (!gServer) {
		std::fprintf(stderr, "local_turn: the TURN server did not start\n");
		return 1;
	}
	std::thread proxy(Proxy, proxyPort, turnPort);
	std::thread api(Api, apiPort, proxyPort);
	std::printf("local_turn: TURN 127.0.0.1:%u (relays %u-%u), games use 127.0.0.1:%u, API http://127.0.0.1:%u\n",
	            turnPort, relayBegin, relayEnd, proxyPort, apiPort);
	std::fflush(stdout);
	proxy.join();
	api.join();
	juice_server_destroy(gServer);
	return 0;
}
