// Direct play (direct.h) between players behind made-up routers, with the relay's rules and a made-up clock. As rules.cpp:
// prints one line for each check that fails, and how many there were.
#include <cstdio>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <vector>

#include "../client.h"
#include "../direct.h"
#include "../relay.h"

using namespace net;

namespace {

int g_checks = 0, g_failed = 0;
#define CHECK(what)                                                             \
    do {                                                                        \
        g_checks++;                                                             \
        if (!(what)) g_failed++, std::printf("line %d: %s\n", __LINE__, #what); \
    } while (0)

std::mt19937_64 g_chance(20261231);
void Chance(void* out, size_t size) {
    for (size_t i = 0; i < size; i++) static_cast<uint8_t*>(out)[i] = uint8_t(g_chance());
}
bool OneIn(double share) { return std::uniform_real_distribution<double>(0, 1)(g_chance) < share; }

Address At(uint8_t home, uint16_t port) {
    Address a;
    a.ip = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF, 198, 51, 100, home};
    a.port = port;
    return a;
}
struct Lower {
    bool operator()(const Address& a, const Address& b) const { return a.ip != b.ip ? a.ip < b.ip : a.port < b.port; }
};
const Address kServer = At(1, 21100);

// Even: one port for everybody, let in is whoever was written to. EachItsOwn: another port for each it writes to
enum class Router { None, Even, EachItsOwn };

struct Person {
    Router router = Router::Even;
    uint8_t home = 0;
    uint16_t port = 0;
    std::map<Address, uint16_t, Lower> ports;              // EachItsOwn: by whom it writes to
    std::map<uint16_t, std::set<Address, Lower>> let_in;   // by its own port
    std::unique_ptr<Client> client;
    std::unique_ptr<Direct> direct;
    std::vector<std::vector<uint8_t>> got;
    std::vector<int> from;
    int named = 0;      // how often it was given somebody's address
    int directly = 0;   // game messages it sent past the server
};

struct World {
    struct Flying {
        Address from, to;
        std::vector<uint8_t> data;
    };
    std::unique_ptr<Relay> relay;
    std::multimap<int64_t, Flying> flying;
    std::vector<std::unique_ptr<Person>> people;
    int64_t now = 7000000;
    double lost = 0;
    bool cut = false;                 // between players: nothing gets through
    std::vector<Address> strangers;   // whoever else something was sent to

    World() { relay = std::make_unique<Relay>(RelaySettings{}, Chance, FromServer, this); }
    static void FromServer(void* user, const Address& to, const uint8_t* data, size_t size) {
        static_cast<World*>(user)->Fly(kServer, to, data, size);
    }
    void Fly(const Address& from, const Address& to, const uint8_t* data, size_t size) {
        if (OneIn(lost)) return;
        flying.emplace(now + 10 + int64_t(g_chance() % 30), Flying{from, to, {data, data + size}});
    }
    void Out(Person& p, const Address& to, const uint8_t* data, size_t size) {
        uint16_t port = p.port;
        if (p.router == Router::EachItsOwn) {
            uint16_t& own = p.ports[to];
            if (!own) own = uint16_t(p.port + p.ports.size() * 7);
            port = own;
        }
        p.let_in[port].insert(to);
        Fly(At(p.home, port), to, data, size);
    }
    Person& New(Router router, bool direct) {
        people.push_back(std::make_unique<Person>());
        Person& p = *people.back();
        p.router = router;
        p.home = uint8_t(10 + people.size());
        p.port = uint16_t(40000 + 100 * people.size());
        Client::Identity id;
        id.key.fill(uint8_t(people.size()));
        id.standin = 0x0A000100u + uint32_t(people.size());
        Person* q = &p;
        p.direct = std::make_unique<Direct>(
            [this, q](const Address& to, const uint8_t* d, size_t n) {
                if (n > kHead && d[3] == kDirectPlay) q->directly++;
                Out(*q, to, d, n);
            },
            [q](int seat, uint32_t, const uint8_t* d, size_t n) { q->got.push_back({d, d + n}), q->from.push_back(seat); });
        p.client = std::make_unique<Client>(
            id, [this, q](const uint8_t* d, size_t n) { Out(*q, kServer, d, n); },
            [q](int seat, uint32_t, uint16_t, uint16_t, const uint8_t* d, size_t n) { q->got.push_back({d, d + n}), q->from.push_back(seat); },
            Chance);
        p.client->OnMeeting([this, q](const Client::Meeting& m) {
            q->named += m.token != 0;
            q->direct->Meet(m, now);
        });
        p.client->Direct(direct);
        return p;
    }
    void Arrive(const Flying& f) {
        if (f.to == kServer) {
            std::vector<uint8_t> d = f.data;
            return relay->Receive(f.from, d.data(), d.size(), now);
        }
        for (auto& p : people) {
            if (At(p->home, 0).ip != f.to.ip) continue;
            if (!(f.from == kServer) && cut) return;
            const auto in = p->let_in.find(f.to.port);
            if (p->router == Router::None ? f.to.port != p->port : in == p->let_in.end() || !in->second.count(f.from)) return;
            if (f.from == kServer) p->client->Receive(f.data.data(), f.data.size(), now);
            else p->direct->Receive(f.from, f.data.data(), f.data.size(), now);
            return;
        }
        strangers.push_back(f.to);
    }
    void Run(int64_t ms) {
        for (const int64_t end = now + ms; now < end; now += 5) {
            while (!flying.empty() && flying.begin()->first <= now) {
                const Flying f = std::move(flying.begin()->second);
                flying.erase(flying.begin());
                Arrive(f);
            }
            if (now % 25 == 0)
                for (auto& p : people) p->client->Tick(now), p->direct->Tick(p->client->players(), now);
            if (now % 250 == 0) relay->Tick(now);
        }
    }
    void Say(Person& p, int seat, uint8_t what = 0) {
        const uint8_t m[20] = {2, what};
        if (!p.direct->Play(seat, m, sizeof(m), now)) p.client->Play(seat, 0, 0, m, sizeof(m));
    }
    // both talk as a match does, for so long; how many of each hundred arrived
    int Talk(Person& a, Person& b, int64_t ms) {
        a.got.clear(), b.got.clear();
        int said = 0;
        for (int64_t t = 0; t < ms; t += 50, said += 2) {
            Say(a, b.client->seat());
            Say(b, a.client->seat());
            Run(50);
        }
        Run(100);
        return int((a.got.size() + b.got.size()) * 100 / size_t(said));
    }
    void Together() {  // the first one hosts, all others join
        people[0]->client->Host(8, "", 0);
        Run(1000);
        for (size_t i = 1; i < people.size(); i++) people[i]->client->Join(people[0]->client->code()), Run(300);
        Run(1000);
        for (auto& p : people) CHECK(p->client->players().size() == people.size());
    }
};

void Way(Router one, Router other, bool opens) {
    World w;
    Person &a = w.New(one, true), &b = w.New(other, true);
    w.Together();
    w.Run(3000);
    CHECK(a.named && b.named);
    CHECK(a.direct->Open(w.now) == opens && b.direct->Open(w.now) == opens);
    const uint64_t passed = w.relay->counts().passed;
    a.directly = b.directly = 0;
    CHECK(w.Talk(a, b, 10000) == 100);
    CHECK((w.relay->counts().passed == passed) == opens);
    CHECK((a.directly == 200) == opens && (b.directly == 200) == opens);
    CHECK(w.strangers.empty());
}

void OnlyBoth() {  // nobody's address goes anywhere before he and the other one said so
    World w;
    Person &a = w.New(Router::None, true), &b = w.New(Router::None, false), &c = w.New(Router::None, true);
    w.Together();
    w.Run(5000);
    CHECK(!b.named && a.named && c.named);
    CHECK(a.direct->Open(w.now) == 1 && c.direct->Open(w.now) == 1 && b.direct->Open(w.now) == 0);
    b.client->Direct(true);
    w.Run(3000);
    CHECK(b.named && b.direct->Open(w.now) == 2 && a.direct->Open(w.now) == 2);
    // and off again: he sends nothing that way at once, and the others soon do not either
    a.client->Direct(false);
    a.direct->Reset();
    a.named = a.directly = 0;
    w.Run(1000);
    CHECK(b.direct->Open(w.now) == 1 && c.direct->Open(w.now) == 1 && a.direct->Open(w.now) == 0);
    CHECK(w.Talk(a, b, 3000) == 100 && !a.directly);
    w.Run(40000);
    CHECK(!a.named && !a.direct->Open(w.now));
    b.client->Leave();
    b.direct->Reset();
    w.Run(1000);
    CHECK(c.direct->Open(w.now) == 0);
}

void Unknown() {  // a host waits with his yes till he knows who came in; whoever played directly goes on
    World w;
    Person &a = w.New(Router::None, true), &b = w.New(Router::None, true);
    w.Together();
    w.Run(3000);
    CHECK(a.direct->Open(w.now) == 1);
    a.named = b.named = 0;
    Person& c = w.New(Router::None, true);
    // his yes as the new one comes in, over a server that has just let him in: from before he knew
    c.client->Join(a.client->code());
    for (int i = 0; i < 40 && a.client->players().size() < 3; i++) w.Run(5);
    a.client->MayMeet(a.client->players().size() < 3);
    CHECK(a.client->players().size() == 3);
    w.Run(10000);
    CHECK(c.client->players().size() == 3 && c.named > 0);  // b's: he said yes to the new list
    CHECK(c.direct->Open(w.now) == 1 && a.direct->Open(w.now) == 1 && b.direct->Open(w.now) == 2);
    a.client->MayMeet(true);
    w.Run(4000);
    CHECK(c.direct->Open(w.now) == 2 && a.direct->Open(w.now) == 2);
}

void CutOff() {  // the way closes in a match, and opens again
    World w;
    Person &a = w.New(Router::Even, true), &b = w.New(Router::Even, true);
    w.Together();
    w.Run(1000);
    CHECK(a.direct->Open(w.now) == 1);
    w.cut = true;
    CHECK(w.Talk(a, b, 2300) < 100);
    CHECK(!a.direct->Open(w.now) && !b.direct->Open(w.now));
    CHECK(w.Talk(a, b, 10000) == 100);
    w.cut = false;
    CHECK(w.Talk(a, b, 35000) == 100);
    CHECK(a.direct->Open(w.now) == 1 && b.direct->Open(w.now) == 1);
    b.port = 45678;  // another network: the server hears of it first
    b.let_in.clear();
    CHECK(w.Talk(a, b, 8000) > 70);
    CHECK(a.direct->Open(w.now) == 1 && b.direct->Open(w.now) == 1);
    CHECK(w.Talk(a, b, 5000) == 100);
}

void Bad() {  // messages get lost: about as many as without direct play, and no way that is open is given up all the time
    World w;
    w.lost = 0.1;
    Person &a = w.New(Router::Even, true), &b = w.New(Router::Even, true);
    w.people[0]->client->Host(8, "", 0);
    w.Run(4000);
    b.client->Join(a.client->code());
    w.Run(9000);
    a.directly = b.directly = 0;
    CHECK(w.Talk(a, b, 60000) >= 85);
    CHECK(a.directly + b.directly > 2300);
}

void Liars() {
    struct Sent { Address to; std::vector<uint8_t> data; };
    std::vector<Sent> sent;
    int got = 0;
    Direct d([&](const Address& to, const uint8_t* p, size_t n) { sent.push_back({to, {p, p + n}}); },
             [&](int, uint32_t, const uint8_t*, size_t) { got++; });
    const std::vector<Client::Seat> players = {{0, 0x0A000001}, {1, 0x0A000002}};
    int64_t now = 1000;
    // none that a player cannot have
    for (const uint8_t first : {0, 224, 239, 255}) {
        Address a = At(9, 5000);
        a.ip[12] = first;
        d.Meet({1, 0x0A000002, a, 77}, now);
        d.Tick(players, now);
        CHECK(sent.empty());
    }
    d.Meet({1, 0x0A000002, At(9, 0), 77}, now);
    d.Tick(players, now);
    CHECK(sent.empty());
    d.Meet({1, 0x0A000002, At(9, 5000), 77}, now);
    const auto from = [&](const Address& a, Kind kind, uint64_t token, std::vector<uint8_t> rest) {
        Writer w(kind);
        w.U64(token);
        w.Bytes(rest.data(), rest.size());
        d.Receive(a, w.data(), w.size(), now);
    };
    from(At(9, 5000), kReach, 78, {1});  // not the token
    from(At(8, 5000), kReach, 77, {1});  // not his address
    from(At(9, 5000), kReach, 77, {2});
    from(At(9, 5000), kReach, 77, {});
    from(At(8, 5000), kReach, 77, {0});
    CHECK(!d.Open(now) && sent.empty());
    from(At(9, 6000), kReach, 77, {1});  // another port of his
    CHECK(d.Open(now) == 1);
    const uint8_t locked[3] = {2, 1, 1}, key[3] = {1, 1, 1};
    CHECK(d.Play(1, locked, 3, now) && sent.back().to == At(9, 6000));
    CHECK(!d.Play(1, key, 3, now) && !d.Play(2, locked, 3, now));  // keys go through the server
    from(At(9, 6000), kDirectPlay, 77, {2, 5});
    CHECK(got == 1);
    from(At(9, 6000), kDirectPlay, 77, {1, 5});
    from(At(9, 6000), kDirectPlay, 77, {});
    from(At(7, 6000), kDirectPlay, 77, {2, 5});
    from(At(9, 6000), kDirectPlay, 76, {2, 5});
    CHECK(got == 1);
    // questions alone keep nothing open
    for (int i = 0; i < 100; i++, now += 25) from(At(9, 6000), kReach, 77, {0}), d.Tick(players, now);
    CHECK(!d.Open(now) && !d.Play(1, locked, 3, now));
    // another player in that seat
    from(At(9, 6000), kReach, 77, {1});
    CHECK(d.Open(now) == 1);
    d.Tick({{0, 0x0A000001}, {1, 0x0A000003}}, now);
    CHECK(!d.Open(now));
    for (int i = 0; i < 200000; i++) {  // anything at all
        uint8_t m[64];
        const size_t n = g_chance() % sizeof(m);
        Chance(m, n);
        if (n > 4 && g_chance() % 8) m[0] = 'M', m[1] = 'R', m[2] = kVersion, m[3] = uint8_t(kReach + g_chance() % 2);
        d.Receive(At(uint8_t(g_chance()), uint16_t(g_chance())), m, n, now);
    }
    CHECK(!d.Open(now) && got == 1);
}

}  // namespace

int main() {
    Way(Router::None, Router::None, true);
    Way(Router::Even, Router::Even, true);
    Way(Router::None, Router::EachItsOwn, true);
    Way(Router::Even, Router::EachItsOwn, false);
    Way(Router::EachItsOwn, Router::EachItsOwn, false);
    OnlyBoth();
    Unknown();
    CutOff();
    Bad();
    Liars();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed != 0;
}
