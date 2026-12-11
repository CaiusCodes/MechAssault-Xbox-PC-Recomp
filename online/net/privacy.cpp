#include "privacy.h"

#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <sstream>
#include <vector>

namespace online {

namespace {

std::vector<std::string> Fields(const std::string &text) {
	std::vector<std::string> fields;
	std::istringstream in(text);
	std::string field;
	while (in >> field)
		fields.push_back(field);
	return fields;
}

bool AllDigits(const std::string &s, size_t maxLength) {
	if (s.empty() || s.size() > maxLength)
		return false;
	for (char c : s)
		if (!std::isdigit(static_cast<unsigned char>(c)))
			return false;
	return true;
}

bool Ipv4(const std::string &s) {
	int parts = 0;
	size_t start = 0;
	while (start <= s.size()) {
		size_t dot = s.find('.', start);
		std::string part = s.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
		if (!AllDigits(part, 3) || std::atoi(part.c_str()) > 255 || (part.size() > 1 && part[0] == '0'))
			return false;
		++parts;
		if (dot == std::string::npos)
			break;
		start = dot + 1;
	}
	return parts == 4;
}

bool Ipv6(const std::string &s) {
	if (s.size() < 2 || s.size() > 45 || s.find(':') == std::string::npos)
		return false;
	for (char c : s)
		if (!std::isxdigit(static_cast<unsigned char>(c)) && c != ':' && c != '.')
			return false;
	return true;
}

// mechassault-recomp: an address no peer can be at, so a candidate naming it could only point this PC's connectivity
// checks at itself or at a whole network: unspecified (0.0.0.0/8, ::), loopback (127.0.0.0/8, ::1), multicast
// (224.0.0.0/4, ff00::/8), reserved and broadcast (240.0.0.0/4), and the same inside an IPv4-mapped IPv6 address.
// Private and link-local addresses stay usable: two players on one LAN reach each other through them.
bool NeverAPeerV4(const uint8_t a[4]) { return a[0] == 0 || a[0] == 127 || a[0] >= 224; }

bool ParseV4(const std::string &s, uint8_t out[4]) {
	if (!Ipv4(s))
		return false;
	std::istringstream in(s);
	for (int i = 0; i < 4; i++) {
		int v = 0;
		char dot = 0;
		in >> v;
		if (i < 3)
			in >> dot;
		out[i] = static_cast<uint8_t>(v);
	}
	return true;
}

bool HexGroups(const std::string &text, std::vector<uint16_t> &groups) {
	if (text.empty())
		return true;
	size_t start = 0;
	for (;;) {
		size_t colon = text.find(':', start);
		std::string g = text.substr(start, colon == std::string::npos ? std::string::npos : colon - start);
		if (g.empty() || g.size() > 4)
			return false;
		for (char c : g)
			if (!std::isxdigit(static_cast<unsigned char>(c)))
				return false;
		groups.push_back(static_cast<uint16_t>(std::strtoul(g.c_str(), nullptr, 16)));
		if (colon == std::string::npos)
			return true;
		start = colon + 1;
	}
}

bool ParseV6(std::string text, uint8_t out[16]) {
	for (char &c : text)
		c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	size_t last = text.rfind(':');
	if (last == std::string::npos)
		return false;
	uint8_t v4[4] = {};
	bool embedded = text.find('.', last) != std::string::npos;
	if (embedded) {
		if (!ParseV4(text.substr(last + 1), v4))
			return false;
		text = text.substr(0, last + 1) + "0:0";
	}
	std::vector<uint16_t> head, tail;
	size_t gap = text.find("::");
	if (gap == std::string::npos) {
		if (!HexGroups(text, head) || head.size() != 8)
			return false;
	} else {
		if (text.find("::", gap + 1) != std::string::npos)
			return false;
		if (!HexGroups(text.substr(0, gap), head) || !HexGroups(text.substr(gap + 2), tail) || head.size() + tail.size() > 7)
			return false;
	}
	std::vector<uint16_t> all = head;
	all.resize(8 - tail.size(), 0);
	all.insert(all.end(), tail.begin(), tail.end());
	for (int i = 0; i < 8; i++) {
		out[2 * i] = static_cast<uint8_t>(all[size_t(i)] >> 8);
		out[2 * i + 1] = static_cast<uint8_t>(all[size_t(i)]);
	}
	if (embedded)
		for (int i = 0; i < 4; i++)
			out[12 + i] = v4[i];
	return true;
}

// The candidate's fields without "a=", or empty when the line is not a candidate.
std::vector<std::string> CandidateFields(const std::string &line, std::string *prefix) {
	std::string body = line;
	std::string pre;
	if (body.rfind("a=", 0) == 0) {
		pre = "a=";
		body = body.substr(2);
	}
	if (body.rfind("candidate:", 0) != 0 || body.find_first_of("\r\n", 0) != std::string::npos)
		return {};
	auto fields = Fields(body);
	if (fields.size() < 8 || fields[6] != "typ")
		return {};
	if (prefix)
		*prefix = pre;
	return fields;
}

} // namespace

std::string CandidateType(const std::string &line) {
	auto fields = CandidateFields(line, nullptr);
	return fields.empty() ? std::string() : fields[7];
}

bool NeverAPeer(const std::string &address, bool allowLoopback) {
	uint8_t a[16] = {};
	if (ParseV4(address, a))
		return !(allowLoopback && a[0] == 127) && NeverAPeerV4(a);
	if (!ParseV6(address, a))
		return true; // not an address at all
	bool zero_prefix = true;
	for (int i = 0; i < 10; i++)
		zero_prefix = zero_prefix && a[i] == 0;
	if (zero_prefix && ((a[10] == 0xFF && a[11] == 0xFF) || (a[10] == 0 && a[11] == 0))) {
		bool low_zero = true;
		for (int i = 12; i < 15; i++)
			low_zero = low_zero && a[i] == 0;
		if (a[10] == 0 && low_zero && a[15] <= 1)
			return true; // :: and ::1
		return NeverAPeerV4(a + 12); // IPv4-mapped or IPv4-compatible
	}
	return a[0] == 0xFF; // multicast
}

std::optional<std::string> UsableRemoteCandidate(const std::string &line, bool allowLoopback) {
	auto f = CandidateFields(line, nullptr);
	if (f.empty())
		return std::nullopt;
	std::string transport = f[2];
	for (char &c : transport)
		c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
	if (transport != "UDP" || !(Ipv4(f[4]) || Ipv6(f[4])) || NeverAPeer(f[4], allowLoopback))
		return std::nullopt;
	if (!AllDigits(f[5], 5) || std::atoi(f[5].c_str()) == 0 || std::atoi(f[5].c_str()) > 65535)
		return std::nullopt;
	return line;
}

std::string UsableRemoteSdp(const std::string &sdp, size_t maxCandidates, bool allowLoopback) {
	const std::string eol = sdp.find("\r\n") != std::string::npos ? "\r\n" : "\n";
	std::string out;
	size_t kept = 0;
	std::istringstream in(sdp);
	std::string line;
	while (std::getline(in, line)) {
		while (!line.empty() && line.back() == '\r')
			line.pop_back();
		if (line.rfind("a=candidate:", 0) == 0) {
			if (kept >= maxCandidates || !UsableRemoteCandidate(line, allowLoopback))
				continue;
			++kept;
		}
		if (!line.empty())
			out += line + eol;
	}
	return out;
}

} // namespace online
