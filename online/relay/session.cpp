// Online play for one running game (session.h).
#include "session.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <system_error>

namespace net {
namespace {

constexpr const char* kPort = "21100";      // the server's, when its name says none
constexpr int64_t kLookAgain = 3000;        // the match is there, its game has not announced itself yet
constexpr int kLookTries = 6;
constexpr int64_t kLookRefresh = 15000;     // a match that was found, while the game searches
// A server that was started again knows of no match before its host has asked for it again. So one that was there a moment ago is waited
// for; and if its host is in another app, who asks only when he is back, for as long as the server would have kept his code
constexpr int64_t kGone = 30000, kGoneAway = 60 * 60 * 1000, kGoneEvery = 10000;
constexpr int64_t kSearchFor = 6000;        // the game searches for so long after its last search
constexpr int64_t kAskFirst = 1000;         // the host's game is asked for its announcement, until it gives the first one
constexpr int64_t kAskEvery = 5000;         // and from then on
constexpr int64_t kAskAfter = 1500;         // somebody came or went: his game says so in its next announcement
constexpr int64_t kAnswerWithin = 3000;     // and takes no more players when it does not answer by then
constexpr int64_t kIdleLeave = 60000;       // a joined match the game sends nothing to is left
// A message for somebody who is not on the list: until this game has its own seat, and in the match only for a moment, for one who
// is just coming in. Kept longer, a host's last word to a player whom his game had given up met him in the lobby at his return, and
// threw him out again
constexpr int64_t kHoldForSeat = 5000, kHoldFor = 1000;
constexpr size_t kMostHeld = 32;
// A game greets the host's and asks to be let in with two messages. A host's game that hears somebody else ask between the two tells
// the one who has only greeted about that other before it gives him his own number: he introduces himself there without one, and is
// thrown out as the match begins. So a greeting waits for the question, and the game gets both at once. It happens when several come
// back at the same moment, after a match, over a connection that is not even, or that lets the question pass the greeting
constexpr size_t kGreeting = 16;
constexpr int64_t kGreetingWaits = 2000;
constexpr int64_t kHostAgain = 10000;       // the server would not open a room
constexpr int64_t kReplacedAgain = 30000;   // another copy with this device's key hosts, or did
constexpr size_t kMostBack = 2 * kMaxSeats;
constexpr int kSeatTries = 5;               // a seat that was lost, within the ten seconds after which the others give him up
// A game gives another one up when it has heard nothing of it for 10 seconds. The clock of a host's game stands still with it behind
// another app: when he comes back later than that, the others are gone, and his game takes as long again to notice. Until then it does not
// let them in again: whoever asks for his match waits a little longer
constexpr int64_t kGivenUp = 7000, kNotices = 12000;
constexpr int64_t kHostSilent = 9000;       // a host whom the others' games are about to give up
constexpr int64_t kSilence = 5000;          // nothing heard for so long: another socket, another look at the server's name
constexpr int64_t kNameAgain = 10000;
constexpr int64_t kNameTakes = 3000;        // the first look at it: only after so long does the player hear that nobody answers
constexpr int64_t kGreetAgain = 15000;      // a server that was paused or did not answer
// What one player may send this game, ten times what a full match does: more is dropped before the game sees it
constexpr double kMessagesASecond = 200, kBytesASecond = 64 * 1024, kBurst = 2;
const uint32_t kAsker = htonl(0x0AFFFF00);  // who asks a host's own game: 10.255.255.0, which no player has

// A refusal by a later server that this app does not know: not now
bool Later(Reason r) { return r >= Reason::Away && r < Reason::HostLeft; }

// The address behind a name; size stays 0 if there is none. IPv4 first: many a small server has nothing else to offer
void Ask(const std::string& name, const std::string& port, int flags, sockaddr_storage& to, socklen_t& size) {
    addrinfo hint{}, *all = nullptr;
    hint.ai_socktype = SOCK_DGRAM;
    hint.ai_flags = flags;
    if (getaddrinfo(name.c_str(), port.c_str(), &hint, &all) != 0) return;
    const addrinfo* best = nullptr;
    for (const addrinfo* a = all; a && !(best && best->ai_family == AF_INET); a = a->ai_next)
        if (a->ai_family == AF_INET || (a->ai_family == AF_INET6 && !best)) best = a;
    if (best) std::memcpy(&to, best->ai_addr, best->ai_addrlen), size = socklen_t(best->ai_addrlen);
    freeaddrinfo(all);
}

bool FromSystem(const sockaddr_storage& from, Address& a) {
    if (from.ss_family == AF_INET) {
        const auto& v4 = reinterpret_cast<const sockaddr_in&>(from);
        a.ip = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF};
        std::memcpy(a.ip.data() + 12, &v4.sin_addr, 4);
        a.port = ntohs(v4.sin_port);
        return true;
    }
    if (from.ss_family != AF_INET6) return false;
    const auto& v6 = reinterpret_cast<const sockaddr_in6&>(from);
    std::memcpy(a.ip.data(), &v6.sin6_addr, 16);
    a.port = ntohs(v6.sin6_port);
    return true;
}

}  // namespace

// Its thread may outlive the session, on a network that loses the question: it knows nothing but this
struct Session::Lookup {
    char letter = 0;
    sockaddr_storage to{};
    socklen_t size = 0;
    std::atomic<bool> done{false};  // the last thing its thread writes
};

int64_t Session::Now() { return sys::Now(); }  // goes on while the game stands still, and while the device sleeps

void Session::Random(void* out, size_t size) { sys::Random(out, size); }

static std::array<uint8_t, 16> ByChance() {
    std::array<uint8_t, 16> b;
    Session::Random(b.data(), b.size());
    return b;
}

Session::Session(const std::string& server, const Client::Identity& identity, GameSide game, const std::array<uint8_t, 16>* own)
    : server_(server), game_(std::move(game)), standin_(htonl(identity.standin)),
      client_(identity, [this](const uint8_t* d, size_t n) { Write(d, n); },
              [this](int seat, uint32_t standin, uint16_t from, uint16_t to, const uint8_t* d, size_t n) {
                  secret_.Receive(seat, standin, from, to, d, n, Now());
              },
              Random),
      secret_(own ? *own : ByChance(), [this](int seat, const uint8_t* d, size_t n) {
                  return direct_.Play(seat, d, n, Now()) || client_.Play(seat, 0, 0, d, n);
              },
              [this](int seat, uint32_t standin, uint16_t from, uint16_t to, const uint8_t* d, size_t n) {
                  Take(seat, standin, from, to, d, n);
              },
              [this](uint32_t standin, const Secret::Key& who) {
                  if (std::find(out_.begin(), out_.end(), who) == out_.end()) return true;
                  sent_out_.push_back(standin);
                  Log("online: a player whom this host sent out or blocked is not let in");
                  return false;
              },
              Random),
      direct_([this](const Address& to, const uint8_t* d, size_t n) { WriteTo(to, d, n); },
              [this](int seat, uint32_t standin, const uint8_t* d, size_t n) { secret_.Receive(seat, standin, 0, 0, d, n, Now()); }) {
    client_.OnMeeting([this](const Client::Meeting& m) { direct_.Meet(m, Now()); });
    sys::Prepare();
    thread_ = std::thread([this] { Run(); });
}

Session::~Session() {
    stop_ = true;
    Wake();
    thread_.join();
    client_.Leave();
    if (socket_ != sys::kNone) sys::Close(socket_);
}

void Session::Log(const char* format, ...) {
    if (!game_.log) return;
    char line[200];
    va_list v;
    va_start(v, format);
    std::vsnprintf(line, sizeof(line), format, v);
    va_end(v);
    game_.log(line);
}

void Session::Wake() { wake_.Wake(); }

// ---- what the game says ---------------------------------------------------------------------------------------------

void Session::Choose(bool online) {
    if (chosen_.exchange(online) == online) return;
    if (online) {
        std::lock_guard<std::mutex> lock(lock_);
        client_.Greet();
    }
    Wake();
}

void Session::Hosting(bool on) {
    hosting_ = on;
    Wake();
}

void Session::Left() {
    left_ = true;
    Wake();
}

void Session::Goodbye() {
    chosen_ = false;
    std::lock_guard<std::mutex> lock(lock_);
    client_.Leave();
}

void Session::Out(const std::vector<Secret::Key>& keys) {
    std::lock_guard<std::mutex> lock(lock_);
    out_ = keys;
}

bool Session::Remove(uint32_t standin, Secret::Key& who) {
    std::lock_guard<std::mutex> lock(lock_);
    standin = ntohl(standin);
    if (role_ != Role::Host || client_.SeatOf(standin) < 1 || !secret_.Who(standin, who)) return false;
    if (std::find(out_.begin(), out_.end(), who) == out_.end()) out_.push_back(who);
    secret_.Bar(standin);
    sent_out_.push_back(standin);
    Log("online: a player is sent out");
    Wake();
    return true;
}

bool Session::Removed() {
    std::lock_guard<std::mutex> lock(lock_);
    return removed_;
}

void Session::PlayDirect(bool on) {
    std::lock_guard<std::mutex> lock(lock_);
    if (directly_ == on) return;
    directly_ = on;
    client_.Direct(on);
    if (!on) direct_.Reset();
    Wake();
}

void Session::HandOver() {
    stop_ = true;  // the old copy waits for the new one's window, and would ask for the seat back that the new one has taken
    Wake();
    std::lock_guard<std::mutex> lock(lock_);
    if (socket_ != sys::kNone) sys::Close(socket_);
    socket_ = sys::kNone;
}

void Session::LastCode(const std::string& code, uint64_t proof) {
    std::lock_guard<std::mutex> lock(lock_);
    host_code_ = code;
    host_proof_ = proof;
}

uint64_t Session::HostProof() {
    std::lock_guard<std::mutex> lock(lock_);
    return host_proof_;
}

std::string Session::HostCode() {
    std::lock_guard<std::mutex> lock(lock_);
    if (!hosting_ || role_ != Role::Host) return "";
    // while it is asked for again the code stays, but not when the server is gone, or will not open the match
    const bool good = client_.place() == Client::Place::In || (client_.service() == Client::Service::Ready && !refused_);
    return good ? seen_code_ : "";
}

void Session::LookUp(const std::string& code) {
    {
        std::lock_guard<std::mutex> lock(lock_);
        code_ = code;
        look_tries_ = 0;
        look_next_ = 0;
        ended_ = Reason::None;
        host_away_ = gone_ = false;
        seen_ = 0;
        client_.LookUp("");
        client_.LookUp(code);
    }
    Wake();
}

Session::Found Session::found(Reason& why) {
    std::lock_guard<std::mutex> lock(lock_);
    why = ended_ != Reason::None ? ended_ : client_.look_reason();
    if (code_.empty()) return Found::None;
    if (ended_ != Reason::None) return Found::No;
    if (client_.look() == Client::Look::Found) {
        if (!game_.full || !game_.full(client_.match().announcement)) return Found::Yes;
        why = Reason::Full;  // the room has seats for eight, the match may be for fewer
        return Found::No;
    }
    return client_.look() == Client::Look::No && !Later(why) && !gone_ ? Found::No : Found::Waiting;
}

bool Session::HostAway() {
    std::lock_guard<std::mutex> lock(lock_);
    return host_away_ && !code_.empty() && ended_ == Reason::None;
}

bool Session::HostLost() {
    std::lock_guard<std::mutex> lock(lock_);
    return host_heard_ && Now() - host_heard_ > kHostSilent;
}

Client::Service Session::service() {
    std::lock_guard<std::mutex> lock(lock_);
    return client_.service();
}

std::string Session::Status() {
    std::lock_guard<std::mutex> lock(lock_);
    if (!chosen_) return "Not in use.";
    if (client_.place() == Client::Place::In) {
        const int others = std::max(0, int(client_.players().size()) - 1);
        std::string s = (role_ == Role::Host ? "Hosting: " : "In a match: ") + std::to_string(others) +
                        (others == 1 ? " other player" : " other players");
        if (open_) s += open_ == others ? " (directly)" : " (" + std::to_string(open_) + " directly)";
        if (client_.round_trip() >= 0) s += ", to the server and back in " + std::to_string(client_.round_trip()) + " ms";
        return s + ".";
    }
    if (client_.place() == Client::Place::Asking) return role_ == Role::Host ? "Asking for a code." : "Joining a match.";
    switch (client_.service()) {
    case Client::Service::Unreachable: return "The server does not answer.";
    case Client::Service::Paused: return "Online play is paused.";
    case Client::Service::Update: return "This version is too old to play online.";
    case Client::Service::Ready: return client_.notice().empty() ? "Ready." : client_.notice();
    default: return "Asking the server.";
    }
}

void Session::Send(uint16_t from_port, uint32_t address, uint16_t port, const uint8_t* data, int size) {
    if (size <= 0 || size > int(kMaxPayload) || !chosen_) return;
    if (address == standin_) {
        while (!game_.inject(port, standin_, from_port, data, size)) {}
        return;
    }
    std::vector<uint8_t> answer;
    uint32_t host = 0;
    uint16_t host_port = 0;
    {
        std::lock_guard<std::mutex> lock(lock_);
        const int64_t now = Now();
        const bool in = client_.place() == Client::Place::In;
        if (address == INADDR_BROADCAST) {
            if (hosting_ && from_port == game_.games_port) {  // the host's game answers a search: its announcement
                announcement_.assign(data, data + size);
                announcement_port_ = port;
                announcement_new_ = true;
                announced_ = now;
                Wake();
                return;  // for the server alone, who gives it to whoever looks the code up
            } else if (!hosting_ && role_ == Role::None && port == game_.games_port) {  // the game searches
                searched_ = now;
                if (client_.look() == Client::Look::Found && ended_ == Reason::None) {
                    answer = client_.match().announcement;
                    host = htonl(client_.match().standin);
                    host_port = client_.match().port;
                }
            }
            if (in) secret_.Send(kAllSeats, from_port, port, data, size_t(size), now);
        } else {
            sent_ = now;
            const int seat = in ? client_.SeatOf(ntohl(address)) : -1;
            if (seat >= 0) {
                secret_.Tick(client_.players(), client_.lists(), client_.seat(), now);
                secret_.Send(seat, from_port, port, data, size_t(size), now);
                return;
            }
            if (!hosting_ && role_ == Role::None) {  // to the match his code found: this is how the game joins it
                if (client_.look() != Client::Look::Found || htonl(client_.match().standin) != address || ended_ != Reason::None)
                    return;
                join_ = code_;
                left_ = false;
                Wake();
            }
            if (held_.size() < kMostHeld) held_.push_back({address, port, from_port, {data, data + size}, now});
        }
    }
    if (!answer.empty() && game_.answer_search(data, size, host, answer))
        while (!game_.inject(port, host, host_port, answer.data(), int(answer.size()))) {}
}

// ---- the thread -----------------------------------------------------------------------------------------------------

void Session::Write(const uint8_t* data, size_t size) {  // with the lock held
    if (socket_ == sys::kNone || !to_size_) return;
    if (sys::Send(socket_, data, size, to_, to_size_) < 0 && sys::Refused())
        bad_ = true;
}

void Session::WriteTo(const Address& to, const uint8_t* data, size_t size) {  // with the lock held
    static constexpr uint8_t k4[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF};
    const bool four = std::memcmp(to.ip.data(), k4, sizeof(k4)) == 0;
    if (socket_ == sys::kNone || to_.ss_family != (four ? AF_INET : AF_INET6)) return;  // the socket is of the server's kind
    sockaddr_storage out{};
    if (four) {
        auto& v4 = reinterpret_cast<sockaddr_in&>(out);
        v4.sin_family = AF_INET;
        v4.sin_port = htons(to.port);
        std::memcpy(&v4.sin_addr, to.ip.data() + 12, 4);
        sys::Send(socket_, data, size, out, sizeof(v4));
    } else {
        auto& v6 = reinterpret_cast<sockaddr_in6&>(out);
        v6.sin6_family = AF_INET6;
        v6.sin6_port = htons(to.port);
        std::memcpy(&v6.sin6_addr, to.ip.data(), 16);
        sys::Send(socket_, data, size, out, sizeof(v6));
    }  // one that is not sent says nothing of the network: without answers the way counts as closed
}

void Session::Take(int seat, uint32_t standin, uint16_t from_port, uint16_t to_port, const uint8_t* data, size_t size) {
    const int64_t now = Now();
    if (seat == 0 && role_ == Role::Guest) host_heard_ = now;
    Allowance& a = allowed_[seat % kMaxSeats];
    const double s = a.at ? double(now - a.at) / 1000 : kBurst;
    a.messages = std::min(kMessagesASecond * kBurst, a.messages + s * kMessagesASecond);
    a.bytes = std::min(kBytesASecond * kBurst, a.bytes + s * kBytesASecond);
    a.at = now;
    if (a.messages < 1 || a.bytes < double(size)) {
        dropped_++;
        if ((dropped_ & (dropped_ - 1)) == 0)
            Log("online: a player sends more than a game does (%llu dropped)", static_cast<unsigned long long>(dropped_));
        return;
    }
    a.messages -= 1;
    a.bytes -= double(size);
    Newcomer& n = newcomers_[seat % kMaxSeats];
    if (role_ == Role::Host && n.standin != standin) {
        n = Newcomer{};
        n.standin = standin;
        n.since = now;
        if (const auto b = std::find(back_.begin(), back_.end(), standin); b != back_.end()) {
            back_.erase(b);
            n.in = true;
        }
    }
    const bool wait = role_ == Role::Host && !n.in;
    (wait ? n.first : arrived_).push_back({htonl(standin), to_port, from_port, {data, data + size}, now});
    if (!wait) return;
    (size <= kGreeting ? n.greeted : n.asked) = true;
    if (!(n.greeted && n.asked) && n.first.size() < kMostHeld && now - n.since < kGreetingWaits) return;
    n.in = true;
    for (const bool greeting : {true, false})  // in this order, whichever came first
        for (Message& m : n.first)
            if ((m.data.size() <= kGreeting) == greeting) arrived_.push_back(std::move(m));
    n.first.clear();
}

// The server is not heard any more, or did not answer
bool Session::Lost(int64_t now) const {
    return client_.place() == Client::Place::In ? client_.silent(now) >= kSilence : client_.service() == Client::Service::Unreachable;
}

// The server's address, from its name: at the start, and again whenever the server is not heard. Asking for it can take many seconds on
// a bad network, so a thread of its own does that, and meanwhile the old address holds
void Session::Resolve(int64_t now) {
    if (lookup_ && lookup_->done) {
        if (lookup_->letter == letter_) Reach(lookup_->to, lookup_->size);
        lookup_.reset();
    }
    const std::string& code = hosting_ ? host_code_ : code_;
    const size_t star = server_.find('*');
    const char letter = star == std::string::npos || code.empty() ? 'A' : code[0];
    if (letter == letter_ && (lookup_ || now - resolved_ < (to_size_ ? kNameAgain : 2000) || (to_size_ && !Lost(now)))) return;
    if (letter != letter_) to_size_ = 0;  // the one before is another server: it knows nothing of this code
    resolved_ = now;
    letter_ = letter;
    std::string name = server_, port = kPort;
    if (star != std::string::npos) name[star] = letter >= 'A' && letter <= 'Z' ? char(letter - 'A' + 'a') : letter;
    const size_t colon = name.rfind(':');
    if (colon != std::string::npos && name.find(':') == colon) {
        port = name.substr(colon + 1);
        name.resize(colon);
    }
    sockaddr_storage to{};
    socklen_t size = 0;
    Ask(name, port, AI_NUMERICHOST, to, size);  // an address in numbers: nobody has to be asked
    if (size) {
        lookup_.reset();
        return Reach(to, size);
    }
    lookup_ = std::make_shared<Lookup>();
    lookup_->letter = letter;
    try {
        std::thread([l = lookup_, name, port] {
            Ask(name, port, 0, l->to, l->size);
            l->done = true;
        }).detach();
    } catch (const std::system_error&) {  // no thread to be had: tried again like a name that is not known
        lookup_.reset();
    }
}

void Session::Reach(const sockaddr_storage& to, socklen_t size) {
    if (size) {
        if (to_.ss_family != to.ss_family) bad_ = true;  // the socket is of the other kind
        to_ = to;
        to_size_ = size;
    } else if (!to_size_) {
        Log("online: the server's name is not known");
    }
}

// A new socket: at the start, and whenever the old one may hang on a network that is gone (Wi-Fi to mobile data).
void Session::Reopen(int64_t now) {
    if (!to_size_) return;
    if (socket_ != sys::kNone) {
        if (!bad_ && !Lost(now)) return;
        if (now - opened_ < (bad_ ? 1000 : kSilence)) return;
        sys::Close(socket_);
    }
    socket_ = sys::Open(to_.ss_family);
    opened_ = now;
    bad_ = false;
}

void Session::Read(int64_t now) {
    uint8_t data[2048];
    for (int i = 0; i < 256 && socket_ != sys::kNone; i++) {
        sockaddr_storage from{};
        socklen_t n = sizeof(from);
        const int size = sys::Receive(socket_, data, sizeof(data), from, n);
        if (size < 0) return;
        // the server's, and what it says is checked by the client; or another player's, checked by direct_
        bool his = from.ss_family == to_.ss_family;
        if (his && from.ss_family == AF_INET) {
            const auto &a = reinterpret_cast<sockaddr_in&>(from), &b = reinterpret_cast<sockaddr_in&>(to_);
            his = a.sin_port == b.sin_port && a.sin_addr.s_addr == b.sin_addr.s_addr;
        } else if (his) {
            const auto &a = reinterpret_cast<sockaddr_in6&>(from), &b = reinterpret_cast<sockaddr_in6&>(to_);
            his = a.sin6_port == b.sin6_port && std::memcmp(&a.sin6_addr, &b.sin6_addr, 16) == 0;
        }
        Address who;
        if (his) client_.Receive(data, size_t(size), now);
        else if (directly_ && FromSystem(from, who)) direct_.Receive(who, data, size_t(size), now);
    }
}

void Session::Over(int64_t now) {  // the room or the seat was refused, or is no more
    const Reason why = client_.place_reason();
    // the app stood still, the network was gone, the server was started again
    const bool cut = why == Reason::Silent || why == Reason::Unknown || why == Reason::Stopping;
    if (role_ == Role::Host) {
        if (!again_) {
            const bool replaced = why == Reason::Replaced;
            if (replaced && replaced_) return;  // another copy with this device's key hosts, and asked for it twice: no quarrel
            replaced_ = replaced_ || replaced;
            refused_ = !cut;
            again_ = now + (cut ? 0 : replaced ? kReplacedAgain : kHostAgain);
            for (const Newcomer& n : newcomers_)
                if (cut && n.in && std::find(back_.begin(), back_.end(), n.standin) == back_.end()) back_.push_back(n.standin);
            if (back_.size() > kMostBack) back_.erase(back_.begin(), back_.end() - ptrdiff_t(kMostBack));
            Log("online: the match is not on the server (%d): asked again", int(why));
        }
        if (now < again_) return;
        again_ = asked_ = 0;
        client_.Host(kMaxSeats, host_code_, host_proof_);
        client_.TakesPlayers(takes_);  // it may be under way
        announcement_new_ = !announcement_.empty();
        return;
    }
    cut_ = cut_ || cut;
    // his seat may be there yet; and a server that was started again knows of no room before the host has asked for his
    if ((cut || (Later(why) && why != Reason::Away) || (cut_ && (why == Reason::NoRoom || why == Reason::Limit))) && tries_ < kSeatTries) {
        if (!again_) again_ = now + 500 * tries_;
        if (now < again_) return;
        again_ = 0;
        tries_++;
        return client_.Join(joined_);
    }
    Log("online: out of the match (%d)", int(why));
    if (why == Reason::Removed) removed_ = true;
    if (why == Reason::HostLeft || why == Reason::Removed) host_heard_ = 0;  // and not back in by itself
    if (join_ == code_ && why != Reason::Away) ended_ = why == Reason::None ? Reason::HostLeft : why;
    join_.clear();
}

void Session::DriveHost(int64_t now, bool away) {
    if (seen_code_ != client_.code()) {
        Log("online: hosting, with %s", client_.code() == host_code_ ? "the same code as last time" : "a new code");
        seen_code_ = host_code_ = client_.code();
    }
    host_proof_ = client_.proof();
    if (away) {  // no answer now does not mean that the match is under way
        asked_ = 0;
        return;
    }
    if (search_.empty()) search_ = game_.make_search();
    if (!asked_ || now - asked_ >= (announced_ ? kAskEvery : kAskFirst)) {
        asked_ = now;
        ask_ = true;
    }
    if (announcement_new_) {
        announcement_new_ = false;
        // fitted to a search that never changes, so that the same match gives the same bytes and is sent once
        std::vector<uint8_t> a = announcement_;
        const bool good = game_.answer_search(search_.data(), int(search_.size()), standin_, a) && a.size() <= kMaxAnnouncement;
        if (good) client_.Announce(announcement_port_, a.data(), a.size());
        if (!announcement_said_) Log("online: the match %s (%zu bytes)", good ? "is announced" : "cannot be announced", a.size());
        announcement_said_ = true;
    }
    if (now - asked_ >= kAnswerWithin) client_.TakesPlayers(takes_ = announced_ >= asked_);
}

void Session::DriveLook(int64_t now) {
    if (code_.empty() || role_ != Role::None || ended_ != Reason::None || client_.looking()) return;
    const bool found = client_.look() == Client::Look::Found, unready = client_.look() == Client::Look::NotReady;
    const Reason why = client_.look_reason();
    if (found || unready || why == Reason::Away) seen_ = now;
    gone_ = (why == Reason::NoRoom || why == Reason::Limit) && seen_ && now - seen_ < (host_away_ ? kGoneAway : kGone);
    if (!gone_) host_away_ = !found && why == Reason::Away;  // he may be a while: the player waits as long as he likes
    int64_t wait = 0;
    if (found) wait = searched_ && now - searched_ < kSearchFor ? kLookRefresh : 0;
    else if (gone_) wait = now - seen_ < kGone ? kLookAgain : kGoneEvery;
    else if (unready || Later(why)) wait = kLookAgain;
    if (!wait) {
        look_next_ = 0;
        return;
    }
    const bool patient = found || gone_ || host_away_;
    if (!patient && look_tries_ >= kLookTries) {
        ended_ = Reason::NoAnswer;
        return;
    }
    if (!look_next_) look_next_ = now + wait;
    if (now < look_next_) return;
    look_next_ = 0;
    look_tries_ = patient ? 0 : look_tries_ + 1;
    client_.LookUp(code_);
}

void Session::Drive(int64_t now, bool away) {
    const Role want = !chosen_ ? Role::None : hosting_ ? Role::Host : !join_.empty() && !left_ ? Role::Guest : Role::None;
    if (want != role_ || (want == Role::Guest && join_ != joined_)) {
        if (role_ != Role::None) {
            client_.Leave();
            secret_.Reset();
            direct_.Reset();
            sent_out_.clear();
            arrived_.clear();
            held_.clear();
            forget_ = true;
            Log("online: the match is left");
        }
        if (want == Role::None) join_.clear();
        role_ = want;
        again_ = asked_ = announced_ = shut_until_ = 0;
        announcement_new_ = announcement_said_ = ask_ = false;
        tries_ = 0;
        cut_ = refused_ = replaced_ = false;
        takes_ = true;
        back_.clear();
        players_ = 0;
        for (Newcomer& n : newcomers_) n = Newcomer{};
        seen_code_.clear();
        if (want == Role::Host) client_.Host(kMaxSeats, host_code_, host_proof_);
        if (want == Role::Guest) {
            Log("online: joining");
            joined_ = join_;
            removed_ = false;
            sent_ = host_heard_ = now;
            client_.Join(join_);
        }
    }
    if (away && !went_) {
        went_ = now;
        with_others_ = client_.players().size() > 1;
    } else if (!away && went_) {
        if (with_others_ && now - went_ > kGivenUp) shut_until_ = now + kNotices;
        went_ = 0;
        if (again_) again_ = now;  // no server heard: the system had stopped this thread too
    }
    const bool in = client_.place() == Client::Place::In;
    if (role_ != Role::None && client_.place() == Client::Place::Over) Over(now);
    if (in) {
        again_ = tries_ = 0;
        cut_ = refused_ = false;
    }
    if (const size_t players = client_.players().size(); in && players != players_) {
        Log("online: %d in the match", int(players));
        players_ = players;
        if (announced_) asked_ = std::min(asked_, now - kAskEvery + kAskAfter);
    }
    if (in && role_ == Role::Host) {
        for (Newcomer& n : newcomers_)
            if (n.standin && client_.SeatOf(n.standin) < 0) n = Newcomer{};
        client_.Away(away || now < shut_until_);
        for (const uint32_t s : sent_out_) client_.Remove(s);
        sent_out_.clear();
        DriveHost(now, away);
    }
    if (in && role_ == Role::Guest) {
        if (away) sent_ = now;
        if (now - sent_ > kIdleLeave) join_.clear();
    }
    DriveLook(now);
    if (role_ == Role::None && client_.service() != Client::Service::Ready && now - greeted_ >= kGreetAgain) {
        greeted_ = now;
        client_.Greet();
    }
    if (in) secret_.Tick(client_.players(), client_.lists(), client_.seat(), now);
    if (in && role_ == Role::Host)
        for (const uint32_t s : secret_.Silent()) {  // he only takes a seat, and the host's game cannot show him: nobody could send him out
            secret_.Bar(s);
            sent_out_.push_back(s);
            Log("online: somebody who does not say who he is is sent out");
        }
    // a player the host has blocked is known only once he has proved who he is, and must not have the host's address before
    client_.MayMeet(role_ != Role::Host || (sent_out_.empty() && secret_.AllKnown()));
    if (in) direct_.Tick(client_.players(), now);
    else direct_.Reset();
    if (const int open = direct_.Open(now); open != open_) Log("online: directly with %d", open_ = open);
    for (size_t i = 0; i < held_.size();) {
        const int seat = in ? client_.SeatOf(ntohl(held_[i].address)) : -1;
        if (seat >= 0) secret_.Send(seat, held_[i].from_port, held_[i].port, held_[i].data.data(), held_[i].data.size(), now);
        const int64_t most = role_ == Role::Guest && !in ? kHoldForSeat : kHoldFor;
        if (seat >= 0 || now - held_[i].at > most) held_.erase(held_.begin() + ptrdiff_t(i));
        else i++;
    }
}

void Session::Run() {
    if (game_.thread) game_.thread();
    std::vector<Message> arrived;  // for the game, which could not be reached with it the last time
    std::vector<uint8_t> search;
    while (!stop_) {
        sys::Socket s;
        bool busy;
        {
            std::lock_guard<std::mutex> lock(lock_);
            s = socket_;
            busy = role_ != Role::None || !code_.empty() || lookup_ || client_.service() != Client::Service::Ready;
        }
        wake_.Wait(s, !chosen_ ? 1000 : busy ? 25 : 250);
        const bool away = game_.away && game_.away();
        bool forget = false;
        search.clear();
        {
            std::lock_guard<std::mutex> lock(lock_);
            if (stop_) break;  // HandOver has closed the socket
            if (!chosen_ && role_ == Role::None && !forget_) {  // online play is over, for now: nobody listens any more
                if (socket_ != sys::kNone) sys::Close(socket_);
                socket_ = sys::kNone;
                arrived.clear();
                continue;
            }
            const int64_t now = Now();
            if (chosen_) Resolve(now);
            Reopen(now);
            Read(now);
            Drive(now, away);
            if (to_size_ || !lookup_ || now - resolved_ > kNameTakes) client_.Tick(now);
            std::swap(forget, forget_);
            if (forget || away) arrived.clear();
            // the game reads nothing now, and one of its threads may stand still with the socket layer's lock in its hand
            if (away) {
                arrived_.clear();
                forget_ = forget;
                continue;
            }
            for (Message& m : arrived_) arrived.push_back(std::move(m));
            arrived_.clear();
            if (ask_) search = search_;
            ask_ = false;
        }
        if (forget && !game_.forget()) {
            std::lock_guard<std::mutex> lock(lock_);
            forget_ = true;  // and what came since goes with it: the match is new, and says everything again
            continue;
        }
        size_t taken = 0;
        while (taken < arrived.size() && game_.inject(arrived[taken].port, arrived[taken].address, arrived[taken].from_port,
                                                      arrived[taken].data.data(), int(arrived[taken].data.size())))
            taken++;
        arrived.erase(arrived.begin(), arrived.begin() + ptrdiff_t(taken));
        if (!search.empty()) game_.inject(game_.games_port, kAsker, game_.games_port, search.data(), int(search.size()));
    }
}

}  // namespace net
