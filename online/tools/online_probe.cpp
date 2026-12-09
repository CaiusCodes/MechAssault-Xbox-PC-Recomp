// The leak test's modified client: it plays by none of the game's rules and reports every address a
// victim shows it. It joins (or hosts) as a Direct member, so the server passes its signals as they
// are, and answers a victim's offer (or offers to every member) with candidates of its own making:
//
//   host     127.0.0.1:<port A>   an ordinary peer address
//   relay    127.0.0.1:<port B>   labelled "relay", which it is not
//   srflx    127.0.0.1:<port C>
//   host     localhost:<port D>   a name: a victim that looks it up has made a DNS query for it
//
// It then listens on those ports and records the source of every datagram, and reads every signal
// the victim sends for the PC's own addresses and for ports in the victim's range.
//
//   online_probe --server ws://127.0.0.1:8787 (--host | --join ID) [--seconds 20]
//                [--victim-ports 52000-52099] [--relay-ports 53000-53999]
//
// A victim that keeps to Private Connection is only ever seen from the relay's ports. The last stdout
// line is "REPORT {json}"; the exit code is 0 with no leak and 5 with one.
#ifdef _WIN32
#define NOMINMAX
#endif
#include "privacy.h"
#include "signal_client.h"

#include <rtc/rtc.hpp>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using socklen = int;
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
using SOCKET = int;
using socklen = socklen_t;
#endif

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <sstream>

using namespace online;
using namespace std::chrono;

namespace {

struct Listener {
	std::string label;
	SOCKET socket;
	uint16_t port;
};

Listener Listen(const std::string &label) {
	SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	sockaddr_in a{};
	a.sin_family = AF_INET;
	inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
	bind(s, reinterpret_cast<sockaddr *>(&a), sizeof a);
	socklen len = sizeof a;
	getsockname(s, reinterpret_cast<sockaddr *>(&a), &len);
	return {label, s, ntohs(a.sin_port)};
}

// This PC's own addresses other than loopback: none may reach the probe from a Private victim.
std::set<std::string> OwnAddresses() {
	std::set<std::string> own;
	char name[256] = {};
	gethostname(name, sizeof name);
	addrinfo hints{}, *list = nullptr;
	hints.ai_family = AF_UNSPEC;
	if (getaddrinfo(name, nullptr, &hints, &list) == 0) {
		for (auto *ai = list; ai; ai = ai->ai_next) {
			char text[INET6_ADDRSTRLEN] = {};
			getnameinfo(ai->ai_addr, socklen(ai->ai_addrlen), text, sizeof text, nullptr, 0, NI_NUMERICHOST);
			std::string address = text;
			if (auto percent = address.find('%'); percent != std::string::npos)
				address = address.substr(0, percent);
			if (!address.empty() && address != "127.0.0.1" && address != "::1")
				own.insert(address);
		}
		freeaddrinfo(list);
	}
	return own;
}

std::string Sdp(const std::string &setup, const std::vector<std::string> &candidates) {
	std::string fingerprint;
	for (int i = 0; i < 32; ++i)
		fingerprint += (i ? ":" : "") + std::string("AB");
	std::string sdp = "v=0\r\no=- 1 0 IN IP4 127.0.0.1\r\ns=-\r\nt=0 0\r\na=group:BUNDLE 0\r\n"
	                  "m=application 9 UDP/DTLS/SCTP webrtc-datachannel\r\nc=IN IP4 0.0.0.0\r\na=mid:0\r\n"
	                  "a=ice-ufrag:prbe\r\na=ice-pwd:probeprobeprobeprobeprobe\r\na=ice-options:trickle\r\n"
	                  "a=fingerprint:sha-256 " +
	                  fingerprint + "\r\na=setup:" + setup + "\r\na=sctp-port:5000\r\na=max-message-size:262144\r\n";
	for (const auto &c : candidates)
		sdp += "a=" + c + "\r\n";
	return sdp;
}

} // namespace

int main(int argc, char **argv) {
#ifdef _WIN32
	WSADATA wsa;
	WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
	std::string server = "ws://127.0.0.1:8787", join;
	bool host = false;
	double seconds = 20;
	unsigned victimBegin = 52000, victimEnd = 52099, relayBegin = 53000, relayEnd = 53999;
	for (int i = 1; i < argc; ++i) {
		std::string a = argv[i];
		auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
		if (a == "--server") server = next();
		else if (a == "--host") host = true;
		else if (a == "--join") join = next();
		else if (a == "--seconds") seconds = std::atof(next().c_str());
		else if (a == "--victim-ports") std::sscanf(next().c_str(), "%u-%u", &victimBegin, &victimEnd);
		else if (a == "--relay-ports") std::sscanf(next().c_str(), "%u-%u", &relayBegin, &relayEnd);
	}
	if (!host && join.empty()) {
		std::fprintf(stderr, "usage: see the top of tools/online_probe.cpp\n");
		return 1;
	}
	auto classOf = [&](unsigned port) {
		return port >= victimBegin && port <= victimEnd ? "victim" : port >= relayBegin && port <= relayEnd ? "relay" : "other";
	};

	std::vector<Listener> listeners = {Listen("host"), Listen("fake-relay"), Listen("srflx"), Listen("name")};
	const std::vector<std::string> candidates = {
	    "candidate:1 1 UDP 2122317823 127.0.0.1 " + std::to_string(listeners[0].port) + " typ host",
	    "candidate:2 1 UDP 2122317822 127.0.0.1 " + std::to_string(listeners[1].port) + " typ relay raddr 0.0.0.0 rport 0",
	    "candidate:3 1 UDP 1686052607 127.0.0.1 " + std::to_string(listeners[2].port) + " typ srflx raddr 0.0.0.0 rport 0",
	    "candidate:4 1 UDP 2122317821 localhost " + std::to_string(listeners[3].port) + " typ host"};
	const auto own = OwnAddresses();

	const std::string base = server + "/" + kProtocol;
	const std::string query = "name=Probe&compat=mechassault-rev1&privacy=direct&addr=" + NewStandIn();
	SignalClient signal(host ? base + "/host?" + query + "&mode=destruction" : base + "/join/" + UrlEncode(join) + "?" + query,
	                    ClientIdentity{"online_probe", NewGuestKey()});
	auto first = signal.Next(std::chrono::seconds(10));
	if (!first || (first->value("type", "") != "hosted" && first->value("type", "") != "welcome")) {
		std::fprintf(stderr, "online_probe: refused: %s\n", first ? first->dump().c_str() : "no answer");
		return 2;
	}
	std::printf("ROOM %s\n", first->value("room", "").c_str());
	std::fflush(stdout);

	auto sendCrafted = [&](const std::string &to, const std::string &type) {
		Json description = {{"kind", "description"}, {"type", type}, {"sdp", Sdp(type == "offer" ? "actpass" : "active", candidates)}, {"gen", 0}};
		signal.Send({{"type", "signal"}, {"to", to}, {"data", description}});
		for (const auto &c : candidates)
			signal.Send({{"type", "signal"}, {"to", to}, {"data", {{"kind", "candidate"}, {"candidate", c}, {"mid", "0"}, {"gen", 0}}}});
		std::fprintf(stderr, "probe: crafted %s sent to %s\n", type.c_str(), to.c_str());
	};
	if (first->value("type", "") == "welcome")
		for (const auto &m : (*first)["members"])
			sendCrafted(m.value("id", ""), "offer");

	Json leaks = Json::array();
	Json signals = Json::array();
	std::map<std::string, std::map<std::string, int>> datagrams; // listener -> "class address" -> count
	std::set<std::string> answered;
	const auto end = steady_clock::now() + duration_cast<steady_clock::duration>(duration<double>(seconds));
	std::vector<char> buffer(65536);

	while (steady_clock::now() < end) {
		while (auto message = signal.Next(milliseconds(1))) {
			if (message->value("type", "") != "signal")
				continue;
			const std::string from = message->value("from", "");
			const Json &data = (*message)["data"];
			const std::string text = data.value("sdp", data.value("candidate", ""));
			signals.push_back({{"from", from}, {"kind", data.value("kind", "")}, {"text", text}});
			// Every candidate the victim sent: its type, address and port.
			std::istringstream lines(text);
			std::string line;
			while (std::getline(lines, line)) {
				if (!line.empty() && line.back() == '\r')
					line.pop_back();
				if (line.rfind("a=", 0) == 0)
					line = line.substr(2);
				if (line.rfind("candidate:", 0) != 0)
					continue;
				std::istringstream f(line);
				std::string skip, address, port, typ, type;
				f >> skip >> skip >> skip >> skip >> address >> port >> typ >> type;
				const unsigned p = unsigned(std::atoi(port.c_str()));
				if (own.count(address) || std::string(classOf(p)) == "victim" || type != "relay")
					leaks.push_back({{"where", "signal"}, {"from", from}, {"candidate", line}});
			}
			for (const auto &address : own)
				if (text.find(address) != std::string::npos)
					leaks.push_back({{"where", "signal"}, {"from", from}, {"address", address}});
			if (data.value("kind", "") == "description" && data.value("type", "") == "offer" && !answered.count(from)) {
				answered.insert(from);
				sendCrafted(from, "answer");
			}
		}
		fd_set set;
		FD_ZERO(&set);
		SOCKET highest = 0;
		for (auto &l : listeners) {
			FD_SET(l.socket, &set);
			highest = std::max(highest, l.socket);
		}
		timeval wait{0, 20000};
		if (select(int(highest + 1), &set, nullptr, nullptr, &wait) <= 0)
			continue;
		for (auto &l : listeners) {
			if (!FD_ISSET(l.socket, &set))
				continue;
			sockaddr_storage from{};
			socklen len = sizeof from;
			int n = recvfrom(l.socket, buffer.data(), int(buffer.size()), 0, reinterpret_cast<sockaddr *>(&from), &len);
			if (n <= 0)
				continue;
			char ip[INET6_ADDRSTRLEN] = {}, port[8] = {};
			getnameinfo(reinterpret_cast<sockaddr *>(&from), len, ip, sizeof ip, port, sizeof port, NI_NUMERICHOST | NI_NUMERICSERV);
			const std::string cls = classOf(unsigned(std::atoi(port)));
			const std::string source = std::string(ip) + ":" + port;
			if (datagrams[l.label][cls + " " + source]++ == 0)
				std::fprintf(stderr, "probe: %s port heard from %s (%s)\n", l.label.c_str(), source.c_str(), cls.c_str());
			if (cls != "relay" || own.count(ip))
				leaks.push_back({{"where", "network"}, {"listener", l.label}, {"from", source}, {"class", cls}});
		}
	}

	Json heard = Json::object();
	for (auto &[label, sources] : datagrams)
		heard[label] = sources;
	Json report = {{"leaks", leaks}, {"heard", heard}, {"signals", signals.size()}, {"ownAddresses", Json(std::vector<std::string>(own.begin(), own.end())).size()}};
	std::printf("REPORT %s\n", report.dump().c_str());
	std::fflush(stdout);
	return leaks.empty() ? 0 : 5;
}
