// The game side's address checks (net/privacy.cpp), the same cases as the server's (signal/test).
#include "privacy.h"

#include <cstdio>
#include <string>

using namespace online;

static int failures = 0;

#define CHECK(condition)                                                                           \
	do {                                                                                           \
		if (!(condition)) {                                                                        \
			std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #condition);                         \
			++failures;                                                                            \
		}                                                                                          \
	} while (0)

int main() {
	const std::string host = "candidate:1 1 UDP 2122317823 192.168.8.20 52001 typ host";
	const std::string srflx = "candidate:2 1 UDP 1686052607 203.0.113.9 52001 typ srflx raddr 192.168.8.20 rport 52001";
	const std::string relay = "candidate:3 1 UDP 16777215 104.30.1.2 40000 typ relay raddr 203.0.113.9 rport 52001 generation 0";

	CHECK(CandidateType(host) == "host");
	CHECK(CandidateType("a=" + srflx) == "srflx");
	CHECK(CandidateType(relay) == "relay");
	CHECK(CandidateType("m=application 9") == "");

	// A peer's candidates: addresses only, never names to look up.
	CHECK(UsableRemoteCandidate(host) == host);
	CHECK(UsableRemoteCandidate(relay) == relay);
	CHECK(!UsableRemoteCandidate("candidate:4 1 UDP 2122317821 localhost 5000 typ host"));
	CHECK(!UsableRemoteCandidate("candidate:4 1 UDP 2122317821 0f3c9a.local 5000 typ host"));
	CHECK(!UsableRemoteCandidate("candidate:4 1 UDP 2122317821 attacker.example 5000 typ host"));
	CHECK(!UsableRemoteCandidate("candidate:4 1 TCP 2122317821 10.0.0.1 5000 typ host tcptype passive"));
	CHECK(!UsableRemoteCandidate("candidate:4 1 UDP 2122317821 10.0.0.1 0 typ host"));
	// addresses no peer can be at: a candidate naming one would aim this PC's checks at itself or a whole network
	for (const char *never : {"0.0.0.0", "0.1.2.3", "127.0.0.1", "127.255.0.9", "224.0.0.251", "239.255.255.250",
	                          "240.0.0.1", "255.255.255.255", "::", "::1", "0:0:0:0:0:0:0:1", "ff02::1", "FF05::1:3",
	                          "::ffff:127.0.0.1", "::ffff:7f00:1", "::ffff:255.255.255.255", "::127.0.0.1", "1:2:3",
	                          "1::2::3", "12345::1", "::ffff:1.2.3"}) {
		CHECK(NeverAPeer(never));
		CHECK(!UsableRemoteCandidate(std::string("candidate:4 1 UDP 2122317821 ") + never + " 5000 typ host"));
	}
	// the local tests' allowance: loopback IPv4 only, nothing else
	CHECK(!NeverAPeer("127.0.0.1", true));
	CHECK(UsableRemoteCandidate("candidate:4 1 UDP 2122317821 127.0.0.1 5000 typ host", true));
	CHECK(NeverAPeer("0.0.0.0", true) && NeverAPeer("::1", true) && NeverAPeer("224.0.0.1", true));
	// ordinary, private and link-local addresses stay usable (two players on one LAN)
	for (const char *peer : {"1.2.3.4", "10.0.0.1", "172.16.5.4", "192.168.8.20", "169.254.3.3", "100.64.0.1",
	                         "223.255.255.254", "2001:db8::1", "fe80::1c2b:3a4d", "fd00::5", "::ffff:192.168.1.2",
	                         "2606:4700:4700::1111", "1:2:3:4:5:6:7:8"}) {
		CHECK(!NeverAPeer(peer));
		const std::string line = std::string("candidate:4 1 UDP 2122317821 ") + peer + " 5000 typ host";
		CHECK(UsableRemoteCandidate(line) == line);
	}
	const std::string remote = "v=0\r\na=mid:0\r\na=" + host + "\r\na=candidate:4 1 UDP 1 attacker.example 5000 typ host\r\na=" +
	                           relay + "\r\na=" + srflx + "\r\n";
	const std::string usable = UsableRemoteSdp(remote, 2);
	CHECK(usable.find("attacker.example") == std::string::npos);
	CHECK(usable.find(host) != std::string::npos);
	CHECK(usable.find(relay) != std::string::npos);
	CHECK(usable.find(srflx) == std::string::npos); // over the limit of two

	std::printf("%s (%d failure%s)\n", failures ? "FAILED" : "ok", failures, failures == 1 ? "" : "s");
	return failures ? 1 : 0;
}
