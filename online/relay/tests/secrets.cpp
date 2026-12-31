// Checks of secret.h: two to eight players over a network that loses, doubles, turns round and changes messages, and a
// server that lies. Standard C++ only.   clang++ -std=c++20 secrets.cpp ../secret.cpp monocypher.o -o secrets && ./secrets
#include "../secret.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <random>
#include <string>

#include "../monocypher/monocypher.h"

using namespace net;

static int g_checks = 0, g_failed = 0;
static void Check(bool ok, const char* what) {
    g_checks++;
    if (!ok) g_failed++, std::printf("FAILED: %s\n", what);
}
static std::mt19937_64 g_rng(12345);
static void Random(void* out, size_t n) {
    for (size_t i = 0; i < n; i++) static_cast<uint8_t*>(out)[i] = uint8_t(g_rng());
}
static bool Chance(double p) { return double(g_rng() % 10000) < p * 10000; }

struct Msg {
    int from, to;
    std::vector<uint8_t> data;
};
struct Got {
    int seat;
    uint32_t standin;
    uint16_t from, to;
    std::vector<uint8_t> data;
};
struct Net {
    std::deque<Msg> wire;
    std::vector<Msg> all;  // what the server saw
    std::vector<std::unique_ptr<Secret>> who;
    std::vector<std::vector<Got>> got;
    std::vector<Client::Seat> seats;
    std::vector<std::pair<uint32_t, Secret::Key>> named;
    Secret::Key barred{};
    double lose = 0, twice = 0, turn = 0, change = 0;
    int64_t now = 1000;
    uint32_t lists = 1;
    int mute = -1;  // whose program sends nothing

    explicit Net(int n) : got(size_t(n)) {
        for (int i = 0; i < n; i++) {
            seats.push_back({uint8_t(i), 0x0A000001u + uint32_t(i)});
            who.push_back(nullptr);
            Start(i);
        }
    }
    void Start(int i) {
        std::array<uint8_t, 16> device;
        device.fill(uint8_t(i + 1));
        who[size_t(i)] = std::make_unique<Secret>(
            device,
            [this, i](int seat, const uint8_t* d, size_t n) {
                Check(seat != i && n <= kMaxPayload, "a message goes to somebody else, and fits");
                if (i == mute) return true;
                wire.push_back({i, seat, {d, d + n}});
                all.push_back(wire.back());
                return true;
            },
            [this, i](int seat, uint32_t standin, uint16_t f, uint16_t t, const uint8_t* d, size_t n) {
                got[size_t(i)].push_back({seat, standin, f, t, {d, d + n}});
            },
            [this, i](uint32_t standin, const Secret::Key& who) {
                Check(i == 0, "only the host hears who somebody is");
                named.push_back({standin, who});
                return who != barred;
            },
            Random);
    }
    void Give(const Msg& m) {
        who[size_t(m.to)]->Receive(m.from, seats[size_t(m.from)].standin, 0, 0, m.data.data(), m.data.size(), now);
    }
    void Step(int ms) {
        for (; ms > 0; ms -= 25) {
            now += 25;
            for (size_t i = 0; i < who.size(); i++) who[i]->Tick(seats, lists, int(i), now);
            for (size_t k = wire.size() * 2; !wire.empty() && k--;) {
                Msg m = wire.front();
                wire.pop_front();
                if (Chance(lose)) continue;
                if (Chance(turn)) {
                    wire.push_back(m);
                    continue;
                }
                if (Chance(twice)) wire.push_back(m);
                if (Chance(change)) m.data[g_rng() % m.data.size()] ^= uint8_t(1 << g_rng() % 8);
                Give(m);
            }
        }
    }
    void Say(int from, int to, const std::string& s, uint16_t port = 1000) {
        who[size_t(from)]->Send(to, port, 2000, reinterpret_cast<const uint8_t*>(s.data()), s.size(), now);
    }
};
static std::string Text(const Got& g) { return {g.data.begin(), g.data.end()}; }

static void Known() {  // RFC 7748, 6.1, so that another program's X25519 is the same one
    auto hex = [](const char* s) {
        std::array<uint8_t, 32> k{};
        for (size_t i = 0; i < 32; i++) {
            unsigned v = 0;
            std::sscanf(s + 2 * i, "%2x", &v);
            k[i] = uint8_t(v);
        }
        return k;
    };
    const auto a = hex("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a");
    const auto b = hex("de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f");
    std::array<uint8_t, 32> s;
    crypto_x25519(s.data(), a.data(), b.data());
    Check(s == hex("4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742"), "X25519 is the standard's");
}

static void Plain() {
    Net n(2);
    n.Say(0, 1, "too early");
    Check(n.wire.empty(), "nothing goes out before the other one is known");
    n.Step(25);
    n.Say(0, 1, "the first words, which waited", 1234);
    n.Step(50);
    Check(n.who[0]->Ready(n.seats[1].standin) && n.who[1]->Ready(n.seats[0].standin), "keys are there within two ticks");
    Check(n.got[1].size() == 1 && Text(n.got[1][0]) == "the first words, which waited" && n.got[1][0].from == 1234 &&
              n.got[1][0].to == 2000 && n.got[1][0].seat == 0 && n.got[1][0].standin == n.seats[0].standin,
          "what waited for the key arrives, with its ports");
    const size_t quiet = n.all.size();
    n.Step(5000);
    Check(n.all.size() == quiet, "and then the keys are not sent any more");
    for (size_t size : {size_t(1), size_t(1299), size_t(1300), size_t(1301), size_t(1471), size_t(1472)}) {
        std::string s(size, 0);
        Random(s.data(), size);
        n.got[0].clear();
        n.Say(1, 0, s);
        n.Step(25);
        Check(n.got[0].size() == 1 && Text(n.got[0][0]) == s, "every size arrives whole");
        for (const Msg& m : n.all) Check(m.data.size() <= 1330, "and none is long enough to be cut up on its way");
    }
    std::string words = "MechWarrior is in the lobby";
    n.Say(0, 1, words);
    n.Say(0, 1, words);
    for (const Msg& m : n.all) {
        const std::string s(m.data.begin(), m.data.end());
        Check(s.find("MechWarrior") == std::string::npos && s.find("first words") == std::string::npos, "the server reads none of it");
    }
    Check(n.all[n.all.size() - 1].data != n.all[n.all.size() - 2].data, "the same words twice are not the same bytes");
}

static void Liar() {  // the server, or a player, does what it likes with what it passes on
    Net n(3);
    n.Step(100);
    n.Say(0, 1, "fire");
    const Msg good = n.wire.back();
    n.wire.clear();
    for (size_t i = 0; i < good.data.size(); i++)
        for (int bit = 0; bit < 8; bit++) {
            Msg m = good;
            m.data[i] ^= uint8_t(1 << bit);
            n.Give(m);
        }
    for (size_t size = 0; size < good.data.size(); size++) n.Give({0, 1, {good.data.begin(), good.data.begin() + ptrdiff_t(size)}});
    Check(n.got[1].empty(), "one changed or missing bit, and it is refused");
    n.Give({0, 2, good.data});
    Check(n.got[2].empty(), "a message for another player opens nothing");
    n.Give({2, 1, good.data});
    Check(n.got[1].empty(), "nor one that says it is somebody else's");
    n.Give({1, 0, good.data});
    Check(n.got[0].empty(), "nor one sent back to who wrote it");
    n.Give(good);
    n.Give(good);
    Check(n.got[1].size() == 1, "it counts once");
    for (int i = 0; i < 200; i++) n.Say(0, 1, "more");
    n.Step(25);
    n.got[1].clear();
    n.Give(good);
    Check(n.got[1].empty(), "and not again much later");
    n.wire.clear();
    const uint8_t open[] = "not locked";
    n.who[1]->Receive(0, n.seats[0].standin, 1000, 2000, open, sizeof(open), n.now);
    Check(n.got[1].empty(), "what is not locked is never taken");
    for (const uint8_t first : {uint8_t(0), uint8_t(1)}) {  // points everybody knows the secret of
        Net z(2);
        std::vector<uint8_t> key(43);
        key[0] = 1, key[1] = 1, key[2] = 1, key[3] = first;
        z.Give({0, 1, key});
        z.wire.clear();
        Check(z.who[1]->refused() == 1, "a key that is no key is refused");
    }
}

static void Again() {  // a game that was started again, with a new key, in the same place
    Net n(2);
    n.Step(100);
    std::vector<uint8_t> old_key;
    for (const Msg& m : n.all)
        if (m.from == 0 && m.data[0] == 1) old_key = m.data;
    n.Say(0, 1, "from the first");
    const Msg old = n.wire.back();
    n.Step(300);
    n.Start(0);
    n.got[1].clear();
    n.Step(50);
    n.Say(0, 1, "back");
    n.Say(1, 0, "hello again");
    n.Step(100);
    Check(n.got[1].size() == 1 && Text(n.got[1][0]) == "back", "the new copy is heard");
    Check(n.got[0].size() == 1 && Text(n.got[0][0]) == "hello again", "and hears");
    n.Step(500);
    n.Give({0, 1, old_key});
    n.Give(old);
    n.wire.clear();
    n.Say(0, 1, "still here");
    n.Step(100);
    Check(n.got[1].size() == 2 && Text(n.got[1][1]) == "still here", "his old key and old messages change nothing");
    n.who[1]->Reset();
    n.got[1].clear();
    n.Step(400);
    n.Say(0, 1, "new match");
    n.Step(2500);
    n.Say(0, 1, "new match");
    n.Step(100);
    Check(!n.got[1].empty() && Text(n.got[1].back()) == "new match", "after a reset on one side they find each other");
}

static void Who() {  // the host knows a player again, and nobody else can pass for him
    Net n(3);
    n.Step(200);
    Secret::Key one, two, same;
    Check(n.who[0]->Who(n.seats[1].standin, one) && n.who[0]->Who(n.seats[2].standin, two) && one != two, "the host knows who they are");
    Check(!n.who[1]->Who(n.seats[2].standin, same) && !n.who[1]->Who(n.seats[0].standin, same), "the players do not");
    for (const Msg& m : n.all) {
        const std::string s(m.data.begin(), m.data.end()), k(one.begin(), one.end());
        Check(s.find(k) == std::string::npos, "nor the server");
    }
    n.who[0]->Reset();
    n.Start(1);
    n.Step(3000);
    Check(n.who[0]->Who(n.seats[1].standin, same) && same == one, "and he is the same one in the next match");
    n.barred = one;
    n.who[0]->Reset();
    n.Start(1);
    n.got[0].clear();
    n.Step(3000);
    n.Say(1, 0, "let me in");
    n.Say(2, 0, "and me");
    n.Say(0, kAllSeats, "to all");
    n.got[1].clear();
    n.Step(300);
    Check(n.got[0].size() == 1 && Text(n.got[0][0]) == "and me", "who is not let in is not heard");
    Check(n.got[1].empty(), "and hears nothing");
    n.who[0]->Bar(n.seats[2].standin);
    n.Say(2, 0, "still me");
    n.Step(300);
    Check(n.got[0].size() == 1, "nor who was sent out");
}

static void Bad(int players, uint64_t seed) {  // a bad network: what arrives is right, and most of it does
    g_rng.seed(seed);
    Net n(players);
    n.lose = 0.2, n.twice = 0.1, n.turn = 0.2, n.change = 0.02;
    n.Step(8000);
    int ready = 0;
    for (int i = 0; i < players; i++)
        for (int j = 0; j < players; j++) ready += i != j && n.who[size_t(i)]->Ready(n.seats[size_t(j)].standin);
    Check(ready == players * (players - 1), "all have each other's keys, on a bad network too");
    int said = 0;
    std::vector<std::string> words;
    for (int k = 0; k < 200; k++) {
        std::string s = std::to_string(k) + ":";
        s.resize(20 + g_rng() % 1450, char('a' + k % 26));
        words.push_back(s);
        n.Say(k % players, kAllSeats, s);
        said += players - 1;
        n.Step(25);
    }
    n.Step(500);
    int came = 0, wrong = 0, twice = 0;
    for (auto& g : n.got) {
        std::vector<bool> had(words.size());
        for (const Got& m : g) {
            const std::string t = Text(m);
            const size_t k = size_t(std::atoi(t.c_str()));
            if (k >= words.size() || t != words[k] || int(k) % players != m.seat) wrong++;
            else if (had[k]) twice++;
            else had[k] = true, came++;
        }
    }
    Check(!wrong && !twice, "what arrives is what was said, once, by who said it");
    Check(came > said / 2, "and most of it arrives");
}

static void Noise() {  // anything at all, and nothing happens
    Net n(2);
    n.Step(100);
    for (int i = 0; i < 100000; i++) {
        std::vector<uint8_t> d(g_rng() % 1473);
        Random(d.data(), d.size());
        if (d.size() > 1 && i % 2) d[0] = uint8_t(1 + i / 2 % 2), d[1] = 1;
        n.now++;
        n.Give({0, 1, d});
    }
    n.wire.clear();
    Check(n.got[1].empty(), "noise opens nothing");
}

// A long evening in one lobby. Who comes and goes must not use the host up; a stand-in address says nothing of who has it; and
// nothing is ever locked twice with the same key and number
static void Evening() {
    Net n(2);
    const auto in = [&](uint32_t standin, bool mute) {
        n.seats.push_back({2, standin});
        n.who.push_back(nullptr);
        n.got.resize(3);
        n.mute = mute ? 2 : -1;
        n.Start(2);
        n.lists++;
    };
    const auto out = [&] {
        n.seats.pop_back();
        n.who.pop_back();
        n.wire.clear();
        n.lists++;
        n.Step(50);
    };
    const auto heard = [&] {
        n.got[0].clear();
        n.Say(2, 0, "here I am");
        n.Step(100);
        return n.got[0].size() == 1 && n.got[0][0].seat == 2;
    };
    const auto talk = [&](int ms) {  // as games do; is there a moment at which the host would let the server give his address away?
        bool known = false;
        for (; ms > 0; ms -= 250) {
            for (int i = 1; i < int(n.who.size()); i++) n.Say(i, 0, "a word");
            n.Step(250);
            known |= n.who[0]->AllKnown();
        }
        return known;
    };
    const uint32_t a_friend = 0x0A000100u;
    Check(talk(2000), "everybody is known");
    bool all = true;
    for (int i = 0; i < 100; i++, out(), n.Step(1000)) in(a_friend, false), n.Step(500), all &= heard();
    Check(all, "a player may come back as often as he likes");
    for (int i = 0; i < 300; i++, out(), n.Step(1000)) in(0x0A000200u + uint32_t(i), false), n.Step(500), all &= heard();
    Check(all, "and there may be any number of others");

    in(0x0A000900u, true);
    Check(!talk(10000), "somebody new who does not say who he is, after all of them: no direct play");
    out();
    in(a_friend, false);
    Check(talk(3000), "a friend: direct play");
    out();
    Check(talk(3000), "he has left: still");
    in(a_friend, true);
    Check(!talk(30000), "somebody else has his stand-in address, and does not say who he is: no direct play");
    Check(n.who[0]->Silent().empty(), "he may be on a bad network");
    n.now += 3600000;
    n.Step(1000);
    Check(n.who[0]->Silent().empty(), "an hour in which the host's own device slept does not count");
    talk(15000);
    Check(n.who[0]->Silent() == std::vector<uint32_t>{a_friend}, "but not for ever");
    n.who[0]->Bar(a_friend);
    out();
    in(a_friend, false);
    Check(talk(3000) && n.who[0]->Silent().empty() && heard(), "the friend himself is welcome again");
    talk(60000);
    Check(n.who[0]->Silent().empty(), "and stays");
    n.who[0]->Bar(a_friend);
    Check(!heard() && !talk(3000), "until he is barred");
    n.Start(2);
    n.Step(500);
    Check(!heard() && !talk(3000), "and another key does not help him while he is there");
    out();

    // three who show the host the same key, one after another: only the first one's
    in(0x0A000A00u, false);
    n.Step(500);
    std::vector<uint8_t> key;
    for (const Msg& m : n.all)
        if (m.from == 2 && m.to == 0 && m.data[0] == 1) key = m.data;
    out();
    n.who[0]->Reset();  // another match: the host has another key, and knows none of theirs
    n.all.clear();
    n.lists++;
    n.Step(1000);
    for (const Msg& m : n.all)
        if (m.from == 0 && m.data[0] == 1) std::copy_n(m.data.begin() + 3, 8, key.begin() + 35);
    for (int i = 0; i < 3; i++) {
        in(0x0A000B00u + uint32_t(i), true);
        n.Step(500);
        n.Give({2, 0, key});
        n.Say(0, 2, "a word to him");
        out();
    }
    std::vector<std::vector<uint8_t>> numbers;
    for (const Msg& m : n.all)
        if (m.from == 0 && m.to == 2 && m.data[0] == 2) numbers.push_back({m.data.begin() + 1, m.data.begin() + 9});
    std::sort(numbers.begin(), numbers.end());
    Check(numbers.size() >= 3 && std::adjacent_find(numbers.begin(), numbers.end()) == numbers.end(), "one key, but no number twice");
}

int main() {
    Known();
    Plain();
    Liar();
    Again();
    Who();
    Evening();
    for (uint64_t s = 1; s <= 20; s++) Bad(2 + int(s % 7), s);
    Noise();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
