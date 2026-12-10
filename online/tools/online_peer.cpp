// A stand-in game for the transport tests: hosts or joins a public game through the signalling
// server, connects to every member, and sends game-sized datagrams at the game's rate.
//
//   online_peer --server ws://127.0.0.1:8787 --list
//   online_peer --server wss://NAME.workers.dev --info
//   online_peer --server URL --name Ann --privacy private|direct (--host [--seats N] | --join ID | --join-first)
//               [--expect N] [--seconds S] [--rate 20] [--size 38] [--fire-size 69] [--fire-every 4]
//               [--ports 52000-52099] [--stun stun:host:port] [--redial-after S] [--room-file PATH]
//               [--linger S] [--give-up S] [--bind ADDRESS] [--rtc-log verbose|debug|info|warning]
//               [--trace FILE] [--unsafe-stock] [--unsafe-names] [--unsafe-loopback] [--build N]
//
// --trace replays a game's own send times and sizes ("seconds size" per line, from XBE_NETLOG=2),
// looping it, in place of the fixed --rate and --size.
//
// Traffic starts once --expect peers are connected (default 1) and runs --seconds; the report is taken
// then, and the peer stays in the game --linger seconds more (so the others' reports still see it).
// The last line on
// stdout is "REPORT {json}". Exit codes: 0 done, 2 the server refused, 3 a privacy check failed,
// 4 not every expected peer connected.
#include "session.h"

#include <rtc/rtc.hpp>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <thread>

using namespace online;
using namespace std::chrono;

namespace {

struct Options {
	std::string server = "ws://127.0.0.1:8787";
	std::string name = "Peer";
	std::string compat = "mechassault-rev1";
	std::string mode = "destruction";
	std::string privacy = "private";
	std::string join;
	std::string roomFile;
	std::vector<std::pair<double, int>> trace;
	rtc::LogLevel rtcLog = rtc::LogLevel::Warning;
	ClientIdentity identity{"online_peer", ""};
	bool list = false, info = false, serverStun = false, host = false, joinFirst = false;
	int seats = 8, expect = 1;
	double seconds = 10, rate = 20, redialAfter = -1, linger = 0, giveUp = 60;
	int size = 38, fireSize = 69, fireEvery = 4;
	SessionConfig session;
};

double Since(steady_clock::time_point start) { return duration<double>(steady_clock::now() - start).count(); }

void Say(const char *format, const std::string &text) {
	std::fprintf(stderr, format, text.c_str());
	std::fflush(stderr);
}

bool Parse(int argc, char **argv, Options &o) {
	o.identity.build = 1; // as the current game (GameInfo::online_build); the server turns away older builds
	for (int i = 1; i < argc; ++i) {
		std::string a = argv[i];
		auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
		if (a == "--server") o.server = next();
		else if (a == "--name") o.name = next();
		else if (a == "--compat") o.compat = next();
		else if (a == "--mode") o.mode = next();
		else if (a == "--privacy") o.privacy = next();
		else if (a == "--list") o.list = true;
		else if (a == "--host") o.host = true;
		else if (a == "--join") o.join = next();
		else if (a == "--join-first") o.joinFirst = true;
		else if (a == "--seats") o.seats = std::atoi(next().c_str());
		else if (a == "--expect") o.expect = std::atoi(next().c_str());
		else if (a == "--seconds") o.seconds = std::atof(next().c_str());
		else if (a == "--rate") o.rate = std::atof(next().c_str());
		else if (a == "--size") o.size = std::atoi(next().c_str());
		else if (a == "--fire-size") o.fireSize = std::atoi(next().c_str());
		else if (a == "--fire-every") o.fireEvery = std::atoi(next().c_str());
		else if (a == "--redial-after") o.redialAfter = std::atof(next().c_str());
		else if (a == "--room-file") o.roomFile = next();
		else if (a == "--linger") o.linger = std::atof(next().c_str());
		else if (a == "--give-up") o.giveUp = std::atof(next().c_str());
		else if (a == "--bind") o.session.bindAddress = next();
		else if (a == "--trace") {
			std::ifstream in(next());
			double t;
			int size;
			while (in >> t >> size)
				o.trace.emplace_back(t, std::clamp(size, 4, int(kMaxGameMessage)));
			if (o.trace.size() < 2) {
				Say("online_peer: %s\n", "the trace has fewer than two datagrams");
				return false;
			}
		}
		else if (a == "--rtc-log") {
			const std::string level = next();
			o.rtcLog = level == "verbose" ? rtc::LogLevel::Verbose : level == "debug" ? rtc::LogLevel::Debug
			         : level == "info" ? rtc::LogLevel::Info : rtc::LogLevel::Warning;
		}
		else if (a == "--stun") o.session.stunServers.push_back(next());
		else if (a == "--server-stun") o.serverStun = true; // Direct: the STUN servers /v1/info lists
		else if (a == "--info") o.info = true;
		else if (a == "--guest") o.identity.guestKey = next();
		else if (a == "--build") o.identity.build = std::atoi(next().c_str());
		else if (a == "--ports") {
			unsigned b = 0, e = 0;
			std::sscanf(next().c_str(), "%u-%u", &b, &e);
			o.session.portBegin = uint16_t(b);
			o.session.portEnd = uint16_t(e ? e : b);
		} else if (a == "--unsafe-stock") o.session.unsafeAllowStockPrivate = true;
		else if (a == "--unsafe-names") o.session.unsafeAllowNamedCandidates = true;
		else if (a == "--unsafe-loopback") o.session.unsafeAllowLoopbackCandidates = true;
		else {
			Say("online_peer: unknown option %s\n", a);
			return false;
		}
	}
	if (o.privacy != "private" && o.privacy != "direct")
		return false;
	o.session.privacy = o.privacy == "private" ? Privacy::Private : Privacy::Direct;
	o.size = std::clamp(o.size, 8, int(kMaxGameMessage));
	o.fireSize = std::clamp(o.fireSize, 8, int(kMaxGameMessage));
	if (o.identity.guestKey.empty())
		o.identity.guestKey = NewGuestKey(); // a new player each run unless --guest
	return o.list || o.info || o.host || !o.join.empty() || o.joinFirst;
}

std::optional<Json> Games(const Options &o) {
	return Snapshot(o.server + "/" + kProtocol + "/games?compat=" + UrlEncode(o.compat), seconds(10), o.identity);
}

std::optional<Json> Info(const Options &o) {
	return Snapshot(o.server + "/" + kProtocol + "/info", seconds(10), o.identity);
}

struct Received {
	uint64_t count = 0;
	uint32_t first = 0, last = 0;
	bool any = false;
};

} // namespace

int main(int argc, char **argv) {
	Options o;
	if (!Parse(argc, argv, o)) {
		std::fprintf(stderr, "usage: see the top of tools/online_peer.cpp\n");
		return 1;
	}
	rtc::InitLogger(o.rtcLog, [](rtc::LogLevel, std::string text) { Say("  [rtc] %s\n", text); });

	if (o.info || o.serverStun) {
		auto info = Info(o);
		if (!info) {
			std::fprintf(stderr, "online_peer: no answer from %s\n", o.server.c_str());
			return 2;
		}
		if (o.info) {
			std::printf("%s\n", info->dump(2).c_str());
			return 0;
		}
		for (const auto &url : info->value("stun", Json::array()))
			if (url.is_string())
				o.session.stunServers.push_back(url.get<std::string>());
	}

	if (o.list || o.joinFirst) {
		auto games = Games(o);
		if (!games) {
			std::fprintf(stderr, "online_peer: no answer from %s\n", o.server.c_str());
			return 2;
		}
		if (o.list) {
			std::printf("%s\n", games->dump(2).c_str());
			return 0;
		}
		if (!(*games)["games"].is_array() || (*games)["games"].empty()) {
			std::fprintf(stderr, "online_peer: no game to join\n");
			return 2;
		}
		o.join = (*games)["games"][0].value("id", "");
	}

	const std::string base = o.server + "/" + kProtocol;
	// a key for the room's relay (relay_seal.h): members the room says to reach through it are sealed with it
	if (auto key = SealKey::Generate())
		o.session.sealKey = std::make_shared<const SealKey>(*key);
	const std::string key = o.session.sealKey ? "&key=" + o.session.sealKey->PublicText() : "";
	std::string url = o.host ? base + "/host?name=" + UrlEncode(o.name) + "&compat=" + UrlEncode(o.compat) +
	                               "&mode=" + UrlEncode(o.mode) + "&seats=" + std::to_string(o.seats) +
	                               "&privacy=" + o.privacy + "&addr=" + NewStandIn() + key
	                         : base + "/join/" + UrlEncode(o.join) + "?name=" + UrlEncode(o.name) +
	                               "&compat=" + UrlEncode(o.compat) + "&privacy=" + o.privacy + "&addr=" + NewStandIn() + key;
	SignalClient signal(url, o.identity);
	auto first = signal.Next(seconds(10));
	if (!first || (first->value("type", "") != "hosted" && first->value("type", "") != "welcome")) {
		std::fprintf(stderr, "online_peer: refused: %s\n", first ? first->dump().c_str() : "no answer");
		std::printf("REPORT %s\n", Json{{"error", first ? first->value("reason", "refused") : "no answer"}}.dump().c_str());
		return 2;
	}
	const std::string room = first->value("room", "");
	std::printf("ROOM %s\n", room.c_str());
	std::fflush(stdout);
	if (!o.roomFile.empty())
		std::ofstream(o.roomFile) << room;

	auto session = Session::Create(signal, o.session, *first);
	std::mutex receivedMutex;
	std::map<std::string, Received> received;
	session->OnData([&](const std::string &from, const std::byte *data, size_t size) {
		if (size < 4)
			return;
		uint32_t seq;
		std::memcpy(&seq, data, 4);
		std::lock_guard lock(receivedMutex);
		auto &r = received[from];
		if (!r.any)
			r.first = seq;
		r.any = true;
		r.last = std::max(r.last, seq);
		++r.count;
	});

	const auto start = steady_clock::now();
	steady_clock::time_point trafficStart{};
	bool traffic = false, redialed = false, alive = true;
	uint32_t seq = 0;
	const auto interval = duration_cast<steady_clock::duration>(duration<double>(1.0 / o.rate));
	auto nextSend = steady_clock::now();
	auto nextStatus = steady_clock::now() + seconds(5);
	std::vector<std::byte> payload(kMaxGameMessage);

	while (alive) {
		if (auto message = signal.Next(milliseconds(5)))
			alive = session->Handle(*message);
		else if (signal.Closed()) {
			Say("online_peer: %s\n", "the signalling connection closed");
			break;
		}
		session->Tick();
		for (auto &line : session->TakeLog())
			std::fprintf(stderr, "[%7.2f] %s %s\n", Since(start), o.name.c_str(), line.c_str());
		if (!session->Failure().empty() && session->Failure().rfind("privacy", 0) == 0)
			break;
		if (!traffic && int(session->OpenPeers()) >= o.expect) {
			traffic = true;
			trafficStart = steady_clock::now();
			nextSend = trafficStart;
			std::fprintf(stderr, "[%7.2f] %s traffic starts\n", Since(start), o.name.c_str());
		}
		if (!traffic && Since(start) > o.giveUp) {
			Say("online_peer: %s\n", "the expected peers did not connect in time");
			break;
		}
		if (traffic) {
			const double t = Since(trafficStart);
			if (t >= o.seconds)
				break;
			if (o.redialAfter >= 0 && !redialed && t >= o.redialAfter) {
				redialed = true;
				std::fprintf(stderr, "[%7.2f] %s re-dialling every peer\n", Since(start), o.name.c_str());
				session->Redial();
			}
			while (steady_clock::now() >= nextSend) {
				const bool firing = o.fireEvery > 0 && seq % uint32_t(o.fireEvery) == 0;
				int size = firing ? o.fireSize : o.size;
				if (!o.trace.empty()) {
					// The trace's datagram seq, at its own offset; the trace loops.
					const size_t n = o.trace.size();
					const double length = o.trace.back().first - o.trace.front().first + 0.05;
					const auto &[at, traced] = o.trace[seq % n];
					size = traced;
					const double next = (seq + 1) / n * length + (o.trace[(seq + 1) % n].first - o.trace.front().first);
					nextSend = trafficStart + duration_cast<steady_clock::duration>(duration<double>(next));
					(void)at;
					std::memcpy(payload.data(), &seq, 4);
					for (int i = 4; i < size; ++i)
						payload[i] = std::byte(uint8_t(seq + i));
					session->Broadcast(payload.data(), size_t(size));
					++seq;
					continue;
				}
				std::memcpy(payload.data(), &seq, 4);
				for (int i = 4; i < size; ++i)
					payload[i] = std::byte(uint8_t(seq + i));
				session->Broadcast(payload.data(), size_t(size));
				++seq;
				nextSend += interval;
			}
		}
		if (steady_clock::now() >= nextStatus) {
			nextStatus += seconds(5);
			std::fprintf(stderr, "[%7.2f] %s %zu peer(s) open, %u sent\n", Since(start), o.name.c_str(),
			             session->OpenPeers(), seq);
		}
	}

	Json peers = Json::array();
	size_t open = 0;
	for (auto &p : session->Report()) {
		Received r;
		{
			std::lock_guard lock(receivedMutex);
			r = received[p.id];
		}
		open += p.open;
		const uint64_t expected = r.any ? uint64_t(r.last - r.first + 1) : 0;
		peers.push_back({{"id", p.id},
		                 {"name", p.name},
		                 {"open", p.open},
		                 {"gen", p.gen},
		                 {"redials", p.redials},
		                 {"local", p.localType + " " + p.localAddress},
		                 {"remote", p.remoteType + " " + p.remoteAddress},
		                 {"messagesSent", p.messagesSent},
		                 {"messagesReceived", p.messagesReceived},
		                 {"lossPercent", expected ? 100.0 * double(expected - std::min(expected, r.count)) / double(expected) : 0.0},
		                 {"payloadBytesSent", p.bytesSent},
		                 {"payloadBytesReceived", p.bytesReceived},
		                 {"rttMs", p.rttMs}});
	}
	const std::string failure = session->Failure();
	Json report = {{"name", o.name},
	               {"me", session->Me()},
	               {"room", room},
	               {"privacy", o.privacy},
	               {"relayPolicyBuilt", kRelayPolicyBuilt},
	               {"seconds", traffic ? Since(trafficStart) : 0.0},
	               {"sent", seq},
	               {"failure", failure},
	               {"peers", peers}};
	for (const auto lingerEnd = steady_clock::now() + duration_cast<steady_clock::duration>(duration<double>(o.linger));
	     alive && steady_clock::now() < lingerEnd;) {
		if (auto message = signal.Next(milliseconds(20)))
			alive = session->Handle(*message);
		session->Tick();
	}
	session->Close();
	for (auto &line : session->TakeLog())
		std::fprintf(stderr, "[%7.2f] %s %s\n", Since(start), o.name.c_str(), line.c_str());
	std::printf("REPORT %s\n", report.dump().c_str());
	std::fflush(stdout);
	if (failure.rfind("privacy", 0) == 0)
		return 3;
	return int(open) >= o.expect ? 0 : 4;
}
