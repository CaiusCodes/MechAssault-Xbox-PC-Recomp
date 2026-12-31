// The relay's rules and the player's side of it (relay.h, client.h) against each other, over a made-up network with a
// made-up clock: messages get lost, doubled, late and out of order, addresses change, the server starts anew. Then
// broken messages by the hundred thousand into both sides. Run it with the address and undefined-behaviour sanitizers
// (tests/run.sh does). Prints one line for each check that fails, and how many there were.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "../client.h"
#include "../relay.h"
#include "../siphash.h"

using namespace net;

namespace {

int g_checks = 0, g_failed = 0;
#define CHECK(what)                                                       \
    do {                                                                  \
        g_checks++;                                                       \
        if (!(what)) g_failed++, std::printf("line %d: %s\n", __LINE__, #what); \
    } while (0)

std::mt19937_64 g_chance(20261226);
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

struct Got {
    int seat;
    uint32_t standin;
    uint16_t from, to;
    std::vector<uint8_t> data;
};

struct World;
struct Person {
    World* world;
    Address at;
    std::unique_ptr<Client> client;
    std::vector<Got> got;
    bool cut = false;  // nothing gets through, either way
};

struct World {
    struct Flying {
        bool to_server;
        Address from, to;
        std::vector<uint8_t> data;
    };
    RelaySettings settings;
    std::unique_ptr<Relay> relay;
    std::multimap<int64_t, Flying> flying;
    std::vector<std::unique_ptr<Person>> people;
    int64_t now = 5000000000;  // as a device that has been on for two months
    double lost = 0, doubled = 0;
    int64_t least = 5, most = 5;  // how long a message takes, ms
    std::map<uint16_t, std::pair<uint64_t, uint64_t>> bytes;  // by port: to the server, from it

    explicit World(RelaySettings s = {}) : settings(s) {
        settings.secret.fill(9);  // kept from one start to the next
        Start();
    }
    void Start() { relay = std::make_unique<Relay>(settings, Chance, FromServer, this); }
    void Fly(Flying f) {
        if (OneIn(lost)) return;
        const int64_t takes = std::uniform_int_distribution<int64_t>(least, most)(g_chance);
        if (OneIn(doubled)) flying.emplace(now + takes + most, f);
        flying.emplace(now + takes, std::move(f));
    }
    static void FromServer(void* user, const Address& to, const uint8_t* data, size_t size) {
        auto& w = *static_cast<World*>(user);
        w.bytes[to.port].second += size;
        w.Fly({false, {}, to, {data, data + size}});
    }
    Person& New(uint8_t home, uint8_t version = 1, uint8_t key = 0) {
        auto p = std::make_unique<Person>();
        Person& r = *p;
        people.push_back(std::move(p));
        r.world = this;
        r.at = At(home, uint16_t(40000 + people.size()));
        Client::Identity id;
        id.key.fill(key ? key : uint8_t(people.size()));
        id.version.game = version;
        id.standin = 0x0A000100u + uint32_t(people.size());
        id.build = 7;
        Boot(r, id);
        return r;
    }
    void Boot(Person& r, const Client::Identity& id) {
        Person* p = &r;
        r.client = std::make_unique<Client>(
            id,
            [this, p](const uint8_t* data, size_t size) {
                if (p->cut) return;
                bytes[p->at.port].first += size;
                Fly({true, p->at, {}, {data, data + size}});
            },
            [p](int seat, uint32_t standin, uint16_t from, uint16_t to, const uint8_t* data, size_t size) {
                p->got.push_back({seat, standin, from, to, {data, data + size}});
            },
            Chance);
    }
    void Run(int64_t ms) {
        for (const int64_t end = now + ms; now < end; now += 5) {
            while (!flying.empty() && flying.begin()->first <= now) {
                Flying f = std::move(flying.begin()->second);
                flying.erase(flying.begin());
                if (f.to_server) relay->Receive(f.from, f.data.data(), f.data.size(), now);
                else
                    for (auto& p : people)
                        if (p->at == f.to && !p->cut) p->client->Receive(f.data.data(), f.data.size(), now);
            }
            if (now % 25 == 0)
                for (auto& p : people) p->client->Tick(now);
            if (now % 250 == 0) relay->Tick(now);
        }
    }
    // until it is so, for at most `ms`
    template <class F>
    bool Until(int64_t ms, F&& so) {
        for (int64_t t = 0; t < ms && !so(); t += 25) Run(25);
        return so();
    }
};

const std::vector<uint8_t> kGame = {'X', 'V', 'N', 'O', 1, 2, 3, 4, 5};

// a host with his announcement, in a room
Person& Hosting(World& w, uint8_t home, int seats = 8) {
    Person& h = w.New(home);
    h.client->Host(seats, "", 0);
    CHECK(w.Until(9000, [&] { return h.client->place() == Client::Place::In; }));
    h.client->Announce(1001, kGame.data(), kGame.size());
    w.Run(2500);
    return h;
}
Person& Joined(World& w, uint8_t home, const std::string& code) {
    Person& p = w.New(home);
    p.client->Join(code);
    CHECK(w.Until(9000, [&] { return p.client->place() == Client::Place::In; }));
    w.Run(100);
    return p;
}
Reason Asked(World& w, Person& p, const std::string& code) {
    p.client->LookUp(code);
    w.Until(9000, [&] { return !p.client->looking(); });
    return p.client->look() == Client::Look::No ? p.client->look_reason() : Reason::None;
}
Reason Tried(World& w, Person& p, const std::string& code) {
    p.client->Join(code);
    w.Until(9000, [&] { return p.client->place() != Client::Place::Asking; });
    return p.client->place() == Client::Place::Over ? p.client->place_reason() : Reason::None;
}
bool Hears(World& w, Person& from, Person& to, int64_t ms = 300) {
    to.got.clear();
    const uint8_t word[] = {9, 8, 7};
    from.client->Play(to.client->seat(), 1000, 1000, word, sizeof(word));
    return w.Until(ms, [&] { return !to.got.empty(); }) && to.got[0].data == std::vector<uint8_t>(word, word + 3) &&
           to.got[0].seat == from.client->seat();
}

void Checksum() {  // the paper's example (appendix A), and the reference program's first two
    uint8_t key[16], in[15];
    for (uint8_t i = 0; i < 16; i++) key[i] = i;
    for (uint8_t i = 0; i < 15; i++) in[i] = i;
    CHECK(SipHash(key, in, 15) == 0xa129ca6149be45e5ull);
    CHECK(SipHash(key, in, 0) == 0x726fdb47dd0e0e31ull);
    CHECK(SipHash(key, in, 1) == 0x74f839c593dc67fdull);
}

void AnEvening() {
    World w;
    Person& h = w.New(1);
    h.client->Greet();
    w.Run(100);
    CHECK(h.client->service() == Client::Service::Ready);
    h.client->Host(8, "", 0);
    CHECK(w.Until(1000, [&] { return h.client->place() == Client::Place::In; }));
    const std::string code = h.client->code();
    CHECK(code.size() == 7 && code[0] == 'A' && ValidCode(code.c_str()) && h.client->seat() == 0);

    Person& a = w.New(2);
    a.client->LookUp(code);
    w.Run(200);
    CHECK(a.client->look() == Client::Look::NotReady);  // the host's game has not announced itself
    h.client->Announce(1001, kGame.data(), kGame.size());
    w.Run(100);
    a.client->LookUp(code);
    w.Run(100);
    CHECK(a.client->look() == Client::Look::Found && a.client->match().announcement == kGame && a.client->match().port == 1001);
    CHECK(a.client->match().standin == 0x0A000101u);
    a.client->Join(code);
    w.Run(200);
    CHECK(a.client->place() == Client::Place::In && a.client->seat() == 1);
    Person& b = Joined(w, 3, code);
    CHECK(h.client->players().size() == 3 && a.client->players().size() == 3 && b.client->players().size() == 3);
    CHECK(a.client->SeatOf(0x0A000101u) == 0 && a.client->SeatOf(0x0A000103u) == 2 && a.client->SeatOf(5) == -1);

    CHECK(Hears(w, a, h) && Hears(w, h, b) && Hears(w, b, a));
    CHECK(b.got.size() == 1);  // what a said to h did not reach b
    CHECK(a.got[0].standin == 0x0A000103u && a.got[0].from == 1000 && a.got[0].to == 1000);
    h.got.clear(), a.got.clear(), b.got.clear();
    std::vector<uint8_t> longest(kMaxPayload, 0x5A);
    CHECK(h.client->Play(kAllSeats, 1001, 1001, longest.data(), longest.size()));
    CHECK(!h.client->Play(kAllSeats, 1001, 1001, longest.data(), longest.size() + 1));
    w.Run(50);
    CHECK(h.got.empty() && a.got.size() == 1 && b.got.size() == 1 && a.got[0].data == longest && a.got[0].to == 1001);
    CHECK(h.client->round_trip() >= 0 && h.client->round_trip() <= 20);

    // another match on the same server hears none of it
    Person& h2 = Hosting(w, 4);
    CHECK(h2.client->code() != code);
    a.client->Play(kAllSeats, 1000, 1000, kGame.data(), 3);
    w.Run(50);
    CHECK(h2.got.empty());

    // one leaves, the next gets his seat
    a.client->Leave();
    w.Run(100);
    CHECK(h.client->players().size() == 2 && h.client->SeatOf(0x0A000102u) == -1);
    CHECK(!a.client->Play(0, 1000, 1000, kGame.data(), 3));
    Person& c = Joined(w, 5, code);
    CHECK(c.client->seat() == 1);
    // the host leaves: everybody hears why
    h.client->Leave();
    w.Run(100);
    CHECK(b.client->place() == Client::Place::Over && b.client->place_reason() == Reason::HostLeft);
    CHECK(c.client->place_reason() == Reason::HostLeft && w.relay->OpenRooms() == 1);
}

void Refusals() {
    World w;
    Person& h = Hosting(w, 1, 3);
    const std::string code = h.client->code();
    Person& p = w.New(2);
    CHECK(Asked(w, p, "A234567") == Reason::NoRoom);
    CHECK(Asked(w, p, "nonsens") == Reason::NoRoom && Asked(w, p, "A23") == Reason::NoRoom);
    CHECK(Asked(w, p, code) == Reason::None);
    Person& old = w.New(3, 2);
    CHECK(Asked(w, old, code) == Reason::Version && Tried(w, old, code) == Reason::Version);
    CHECK(old.client->theirs().game == 1);  // what the host has
    CHECK(Tried(w, p, "A234567") == Reason::NoRoom);
    Joined(w, 4, code);
    Person& third = Joined(w, 5, code);
    CHECK(Asked(w, p, code) == Reason::Full && Tried(w, p, code) == Reason::Full);
    third.client->Leave();
    w.Run(50);
    h.client->TakesPlayers(false);
    w.Run(2100);
    CHECK(Asked(w, p, code) == Reason::Started && Tried(w, p, code) == Reason::Started);
    h.client->TakesPlayers(true);
    w.Run(2100);
    CHECK(Asked(w, p, code) == Reason::None);

    // two devices with the same stand-in address
    Client::Identity same;
    same.key.fill(77);
    same.version.game = 1;
    same.standin = 0x0A000101u;
    Person& twin = w.New(6);
    w.Boot(twin, same);
    CHECK(Tried(w, twin, code) == Reason::Address);

    // the switches
    RelaySettings s = w.settings;
    s.paused = true;
    s.notice = "Back at eight";
    w.relay->Change(s);
    p.client->Greet();
    w.Run(100);
    CHECK(p.client->service() == Client::Service::Paused && p.client->notice() == "Back at eight");
    CHECK(Asked(w, p, code) == Reason::Paused && Tried(w, p, code) == Reason::Paused);
    Person& late = w.New(9);  // the word came with the refusal, without a greeting
    CHECK(Asked(w, late, code) == Reason::Paused && late.client->service() == Client::Service::Paused);
    Person& other = w.New(7);
    other.client->Host(8, "", 0);
    w.Run(200);
    CHECK(other.client->place() == Client::Place::Over && other.client->place_reason() == Reason::Paused);
    CHECK(h.client->place() == Client::Place::In);  // matches under way go on
    s.paused = false;
    s.oldest_build = 8;
    w.relay->Change(s);
    p.client->Greet();
    w.Run(100);
    CHECK(p.client->service() == Client::Service::Update);
    Person& fresh = w.New(8);
    CHECK(Asked(w, fresh, code) == Reason::Update && Tried(w, fresh, code) == Reason::Update);

    // no server at all
    World none;
    none.lost = 1;
    Person& alone = none.New(1);
    CHECK(Asked(none, alone, code) == Reason::Unreachable && alone.client->service() == Client::Service::Unreachable);
    CHECK(Tried(none, alone, code) == Reason::Unreachable);
}

void BadNetwork() {
    World w;
    w.lost = 0.25, w.doubled = 0.1, w.least = 10, w.most = 180;
    Person& h = Hosting(w, 1);
    std::vector<Person*> all{&h};
    for (uint8_t i = 2; i <= 8; i++) all.push_back(&Joined(w, i, h.client->code()));
    CHECK(w.Until(20000, [&] {
        for (Person* p : all)
            if (p->client->players().size() != 8) return false;
        return true;
    }));
    CHECK(w.relay->Players() == 8);
    for (Person* p : all) p->got.clear();
    for (int i = 0; i < 1000; i++) {
        h.client->Play(kAllSeats, 1000, 1000, kGame.data(), kGame.size());
        w.Run(50);
    }
    w.Run(500);
    for (size_t i = 1; i < all.size(); i++) {  // 0.75 on each of the two ways, a tenth of each doubled: about 680
        CHECK(all[i]->got.size() > 560 && all[i]->got.size() < 800);
        for (const Got& g : all[i]->got)
            if (g.data != kGame || g.seat != 0) CHECK(!"a message arrived changed");
    }
    CHECK(w.relay->Players() == 8);
    // a new announcement gets there however many tries it takes
    const std::vector<uint8_t> again(400, 7);
    h.client->Announce(1001, again.data(), again.size());
    w.Run(15000);
    all[1]->client->Leave();
    w.Run(3000);
    Person& late = w.New(9);
    CHECK(Asked(w, late, h.client->code()) == Reason::None && late.client->match().announcement == again);
}

void ComingBack() {
    World w;
    Person& h = Hosting(w, 1);
    const std::string code = h.client->code();
    Person& a = Joined(w, 2, code);
    Person& b = Joined(w, 3, code);
    // the host's game restarts without a word: his device's key gets him the same code
    Client::Identity host;
    host.key.fill(1), host.version.game = 1, host.standin = 0x0A000101u, host.build = 7;
    w.Boot(h, host);
    h.at.port = 50001;
    h.client->Host(8, code, 0);
    w.Run(300);
    CHECK(h.client->place() == Client::Place::In && h.client->code() == code);
    CHECK(a.client->place_reason() == Reason::HostLeft && b.client->place_reason() == Reason::HostLeft);
    CHECK(Tried(w, a, code) == Reason::None && Tried(w, b, code) == Reason::None && Hears(w, a, h) && Hears(w, h, b));
    // the same after a word, a little later; nobody else gets the code meanwhile
    h.client->Leave();
    w.Run(1000);
    CHECK(Asked(w, a, code) == Reason::Closed && Tried(w, b, code) == Reason::Closed);
    const uint64_t proof = h.client->proof();
    CHECK(proof);
    a.client->Host(8, code, proof);  // nor with the host's own proof: it is good for one device
    w.Run(300);
    CHECK(a.client->place() == Client::Place::In && a.client->code() != code);
    a.client->Leave();
    w.Run(55 * 60 * 1000);
    h.client->Host(8, code, proof);
    w.Run(300);
    CHECK(h.client->code() == code && h.client->proof() == proof);
    h.client->Leave();
    w.Run(61 * 60 * 1000);  // too late
    h.client->Host(8, code, proof);
    w.Run(300);
    CHECK(h.client->place() == Client::Place::In && h.client->code() != code);

    // a player's game restarts in a match under way: his seat is still his, a stranger's it is not
    const std::string next = h.client->code();
    CHECK(Tried(w, b, next) == Reason::None);
    const int seat = b.client->seat();
    h.client->TakesPlayers(false);
    w.Run(2100);
    Client::Identity guest;
    guest.key.fill(3), guest.version.game = 1, guest.standin = 0x0A000199u, guest.build = 7;
    w.Boot(b, guest);
    b.at.port = 50002;
    CHECK(Tried(w, b, next) == Reason::None && b.client->seat() == seat);
    CHECK(Tried(w, a, next) == Reason::Started);
    w.Run(100);
    CHECK(h.client->SeatOf(0x0A000199u) == seat && h.client->players().size() == 2 && Hears(w, h, b));

    // the server starts anew: everybody hears so within one sign of life
    w.Start();
    w.Run(2500);
    CHECK(h.client->place() == Client::Place::Over && h.client->place_reason() == Reason::Unknown);
    CHECK(b.client->place_reason() == Reason::Unknown);
    // nobody has the host's code now. Everybody he invited knows it, but only he can prove that it was his
    CHECK(Tried(w, b, next) == Reason::NoRoom);
    const uint64_t shown = h.client->proof();
    CHECK(shown && shown != proof && !b.client->proof());
    for (const uint64_t made_up : {uint64_t(0), uint64_t(1), proof, shown, shown + 1}) {
        a.client->Host(8, next, made_up);
        w.Run(300);
        CHECK(a.client->place() == Client::Place::In && a.client->code() != next && a.client->code()[0] == 'A');
    }
    h.client->Host(8, next, shown);
    w.Run(300);
    CHECK(h.client->place() == Client::Place::In && h.client->code() == next && h.client->proof() == shown);
    CHECK(Tried(w, b, next) == Reason::None && Hears(w, h, b) && Hears(w, b, h));
    // with another secret nobody can prove anything: a new code, and all goes on
    w.settings.secret.fill(10);
    w.Start();
    w.Run(2500);
    h.client->Host(8, next, shown);
    w.Run(300);
    CHECK(h.client->place() == Client::Place::In && h.client->code() != next);
    const std::string third = h.client->code();
    const uint64_t new_proof = h.client->proof();
    // a server that has run for an hour knows its codes itself, and an old one is worth nothing any more
    w.Start();
    w.Run(62 * 60 * 1000);
    h.client->Host(8, third, new_proof);
    w.Run(300);
    CHECK(h.client->place() == Client::Place::In && h.client->code() != third);
    // and when it stops, at once
    Person& last = Hosting(w, 8);
    w.relay->Stop();
    w.Run(50);
    CHECK(last.client->place_reason() == Reason::Stopping);
}

// Seven players of one home in the match when the server is started again, and the host is slower than they are: none of them is taken for
// somebody who tries codes out. After the first minute whoever does is
void ServerStartedAgain() {
    World w;
    Person& h = Hosting(w, 1);
    const std::string code = h.client->code();
    std::vector<Person*> players;
    for (int i = 0; i < 7; i++) players.push_back(&Joined(w, 2, code));
    w.Start();
    w.Run(2500);
    for (int round = 0; round < 5; round++)
        for (Person* p : players) CHECK(Tried(w, *p, code) == Reason::NoRoom);
    h.client->Host(8, code, h.client->proof());
    w.Run(300);
    CHECK(h.client->code() == code);
    h.client->TakesPlayers(false);  // the match is under way: who was in it is let in again, a newcomer hears that he is late
    w.Run(2500);
    Person& late = w.New(4);
    CHECK(Asked(w, late, code) == Reason::Started);
    for (Person* p : players) CHECK(Tried(w, *p, code) == Reason::None && Hears(w, h, *p));
    w.Run(13000);
    CHECK(Asked(w, late, code) == Reason::Started && Tried(w, late, code) == Reason::Started);
    CHECK(Hears(w, h, *players[6]));
    w.Run(45000);
    Person& guesser = w.New(3);
    int looked = 0, held = 0;
    for (int i = 0; i < 20; i++) {
        const Reason why = i & 1 ? Asked(w, guesser, "A222222") : Tried(w, guesser, "A222222");
        looked += why == Reason::NoRoom, held += why == Reason::Limit;
    }
    CHECK(looked >= 10 && looked <= 11 && held == 20 - looked);
    // a host's wish tells him nothing about a code either, and costs nothing
    guesser.client->Host(8, code, 0);
    w.Run(300);
    CHECK(guesser.client->place() == Client::Place::In && guesser.client->code() != code && Hears(w, h, *players[0]));
}

// This device stood still, or did not want anything of the server for a while, with a question on its way: no "nobody answers" then
void StoodStill() {
    World w;
    Person& h = Hosting(w, 1);
    Person& a = w.New(2);
    for (const bool looks : {false, true}) {
        a.cut = true;
        if (looks) a.client->LookUp(h.client->code());
        else a.client->Greet();
        w.Run(1000);
        std::unique_ptr<Client> still = std::move(a.client);  // its Tick is not called
        Client::Identity nobody;
        w.Boot(a, nobody);
        w.Run(60000);
        a.client = std::move(still);
        a.cut = false;
        w.Run(25);
        CHECK(a.client->service() != Client::Service::Unreachable);
        w.Run(1000);
        CHECK(a.client->service() == Client::Service::Ready);
    }
    CHECK(a.client->look() == Client::Look::Found);
}

void NewAddress() {  // Wi-Fi to mobile data
    World w;
    w.least = 5, w.most = 60;
    Person& h = Hosting(w, 1);
    Person& a = Joined(w, 2, h.client->code());
    CHECK(Hears(w, h, a));
    a.at = At(77, 1234);
    w.Run(2200);
    CHECK(Hears(w, h, a) && Hears(w, a, h));
    // a sign of life the old address sent earlier comes late: nothing changes
    CHECK(a.client->place() == Client::Place::In && w.relay->Players() == 2);
    // back and forth, with a third of it lost
    w.lost = 0.33;
    for (int i = 0; i < 20; i++) {
        a.at = i & 1 ? At(77, 1234) : At(2, uint16_t(3000 + i));
        w.Run(6000);
        CHECK(a.client->place() == Client::Place::In && w.relay->Players() == 2);
    }
    w.lost = 0;
    w.Run(4500);
    CHECK(Hears(w, h, a) && Hears(w, a, h));
    // asking again for a code that was found keeps what there is until the answer
    Person& seeker = w.New(12);
    CHECK(Asked(w, seeker, h.client->code()) == Reason::None);
    seeker.client->LookUp(h.client->code());
    CHECK(seeker.client->look() == Client::Look::Found && seeker.client->match().announcement == kGame);
    w.Run(300);
    CHECK(seeker.client->look() == Client::Look::Found);
    // silence: his seat goes after half a minute, not before
    a.cut = true;
    w.Run(25000);
    CHECK(w.relay->Players() == 2);
    w.Run(8000);
    CHECK(w.relay->Players() == 1 && h.client->players().size() == 1);
    CHECK(a.client->place_reason() == Reason::Silent);
    a.cut = false;
    CHECK(Tried(w, a, h.client->code()) == Reason::None);
    // the host falls silent: the room goes, the code waits for him
    h.cut = true;
    w.Run(32000);
    CHECK(w.relay->OpenRooms() == 0 && a.client->place_reason() == Reason::Away);
    CHECK(Asked(w, a, h.client->code()) == Reason::Away);
}

void SentOut() {  // a host sends a player out, and he stays out
    for (const double lost : {0.0, 0.3}) {
        World w;
        Person& h = Hosting(w, 1);
        const std::string code = h.client->code();
        Person& a = Joined(w, 2, code);
        Person& b = Joined(w, 3, code);
        const uint32_t his = 0x0A000102u;
        CHECK(h.client->SeatOf(his) == a.client->seat());
        w.lost = lost;
        a.client->Remove(0x0A000103u);  // nobody but the host can
        b.client->Remove(0x0A000101u);
        w.Run(2000);
        CHECK(h.client->players().size() == 3);
        h.client->Remove(0x0A000101u);  // not himself
        h.client->Remove(0x0A0001FFu);  // nobody
        w.Run(2000);
        CHECK(h.client->players().size() == 3 && h.client->place() == Client::Place::In);
        h.client->Remove(his);
        CHECK(w.Until(20000, [&] { return h.client->players().size() == 2; }));
        CHECK(w.Until(40000, [&] { return a.client->place() == Client::Place::Over; }));
        w.lost = 0;
        w.Run(3000);
        CHECK(b.client->place() == Client::Place::In && Hears(w, b, h) && Hears(w, h, b) && b.client->players().size() == 2);
        if (!lost) CHECK(a.client->place_reason() == Reason::Removed);
        CHECK(Tried(w, a, code) == Reason::Removed);
        Client::Identity again;  // his game started again, from another network
        again.key.fill(2), again.version.game = 1, again.standin = 0x0A000199u, again.build = 7;
        w.Boot(a, again);
        a.at = At(9, 50009);
        CHECK(Tried(w, a, code) == Reason::Removed);
        Person& c = Joined(w, 4, code);  // his seat is another's now, and a late word about the first one does not hurt that one
        CHECK(c.client->seat() == 1);
        h.client->Remove(his);
        w.Run(1000);
        CHECK(c.client->place() == Client::Place::In);
        // the host's game restarts after the match: the same code, and he is out of that one too
        const uint64_t proof = h.client->proof();
        h.client->Host(8, code, proof);
        CHECK(w.Until(9000, [&] { return h.client->place() == Client::Place::In; }) && h.client->code() == code);
        CHECK(Tried(w, a, code) == Reason::Removed && Tried(w, b, code) == Reason::None);
        // but not out of another host's
        Person& other = Hosting(w, 5);
        CHECK(Tried(w, a, other.client->code()) == Reason::None);
    }
}

void HostAway() {  // his app is behind another one: whoever asks waits for him
    World w;
    Person& h = Hosting(w, 1);
    const std::string code = h.client->code();
    Person& a = Joined(w, 2, code);
    Person& b = w.New(3);
    Person& c = w.New(4, 2);  // another version
    h.client->Away(true);
    w.Run(100);  // told at once, not with the next sign of life
    CHECK(Asked(w, b, code) == Reason::Away && Tried(w, b, code) == Reason::Away && Asked(w, c, code) == Reason::Version);
    CHECK(a.client->place() == Client::Place::In && Hears(w, a, h));
    Client::Identity again;  // whose game restarts meanwhile has his seat back
    again.key.fill(2), again.version.game = 1, again.standin = 0x0A000199u, again.build = 7;
    w.Boot(a, again);
    a.at.port = 50003;
    CHECK(Tried(w, a, code) == Reason::None && Hears(w, a, h));
    h.client->Away(false);
    w.Run(100);
    CHECK(Asked(w, b, code) == Reason::None && Tried(w, b, code) == Reason::None);
    b.client->Leave();
    // away with a match under way, and back
    h.client->TakesPlayers(false);
    h.client->Away(true);
    w.Run(100);
    CHECK(Asked(w, b, code) == Reason::Away);
    h.client->Away(false);
    w.Run(100);
    CHECK(Asked(w, b, code) == Reason::Started);
    // the system stops his app altogether: his code waits, and so may the others
    h.client->Away(true);
    w.Run(100);
    h.cut = true;
    w.Run(33000);
    CHECK(w.relay->OpenRooms() == 0 && a.client->place_reason() == Reason::Away);
    CHECK(Asked(w, b, code) == Reason::Away && Tried(w, a, code) == Reason::Away && Asked(w, c, code) == Reason::Version);
    w.Run(50 * 60 * 1000);
    CHECK(Asked(w, b, code) == Reason::Away);
    h.cut = false;
    h.client->Host(8, code, 0);
    w.Run(300);
    CHECK(h.client->place() == Client::Place::In && h.client->code() == code);
    CHECK(Asked(w, b, code) == Reason::Away);  // his game is not ready yet
    h.client->Away(false);
    w.Run(100);
    CHECK(Asked(w, b, code) == Reason::None && Tried(w, a, code) == Reason::None && Hears(w, h, a));
    // a word that he leaves is something else
    h.client->Away(true);
    w.Run(100);
    h.client->Leave();
    w.Run(100);
    CHECK(Asked(w, b, code) == Reason::Closed);
    w.Run(61 * 60 * 1000);
    CHECK(Asked(w, b, code) == Reason::NoRoom);
}

// a raw request with a cookie of one's own choice
std::vector<uint8_t> LookUpWith(uint64_t cookie, const char* code) {
    Writer w(kLookUp);
    w.U64(cookie);
    w.U32(5);
    for (int i = 0; i < 16; i++) w.U8(1);
    w.U32(7);
    w.Bytes(code, kCodeLength);
    return {w.data(), w.data() + w.size()};
}

struct Answers {
    std::vector<std::vector<uint8_t>> all;
    size_t bytes = 0;
    static void Take(void* user, const Address&, const uint8_t* data, size_t size) {
        auto& a = *static_cast<Answers*>(user);
        a.all.emplace_back(data, data + size);
        a.bytes += size;
    }
};
std::vector<uint8_t> HelloOf(uint8_t version = kVersion) {
    Writer w(kHello);
    for (uint8_t i = 0; i < 8; i++) w.U8(i);
    w.U32(7);
    w.FillTo(kHelloSize);
    std::vector<uint8_t> d(w.data(), w.data() + w.size());
    d[2] = version;
    return d;
}
uint64_t CookieIn(const std::vector<uint8_t>& info) {
    Reader r(info.data() + kHead + 8, info.size() - kHead - 8);
    return r.U64();
}

void Strangers() {
    Answers out;
    RelaySettings s;
    s.notice = std::string(300, 'n');  // cut to 160
    Relay relay(s, Chance, Answers::Take, &out);
    int64_t now = 1000000;
    auto give = [&](const Address& from, std::vector<uint8_t> d) {
        out.all.clear();
        out.bytes = 0;
        relay.Receive(from, d.data(), d.size(), now);
        return out.bytes;
    };
    // no answer to an address that proved nothing is longer than what came from it
    CHECK(give(At(1, 1), HelloOf()) <= kHelloSize && out.all.size() == 1);
    const uint64_t cookie = CookieIn(out.all[0]);
    CHECK(give(At(1, 1), HelloOf(9)) <= kHelloSize && out.all.size() == 1 && out.all[0][kHead + 16] == uint8_t(State::Update));
    std::vector<uint8_t> brief = HelloOf();
    brief.resize(kHelloSize - 1);
    CHECK(give(At(1, 1), brief) == 0);
    for (uint8_t kind : {kToPlayer, kLife, kAnnounce, kLeave}) {
        Writer w{Kind(kind)};
        w.U64(0x1234567890ABCDEFull);
        std::vector<uint8_t> d(w.data(), w.data() + w.size());
        CHECK(give(At(1, 1), d) == 0);  // too short for an answer that is not longer
        d.push_back(0);
        CHECK(give(At(1, 1), d) == d.size() && out.all[0][3] == kClosed);
    }
    // a cookie is for one address, and for a minute
    const auto refusal = [&] { return out.all.empty() || out.all[0][3] != kRefused ? Reason::None : Reason(out.all[0][8]); };
    give(At(1, 1), LookUpWith(cookie, "A234567"));
    CHECK(refusal() == Reason::NoRoom);
    for (const Address& other : {At(1, 2), At(2, 1)}) {
        CHECK(give(other, LookUpWith(cookie, "A234567")) < 47);
        CHECK(refusal() == Reason::StaleCookie);
    }
    now += 32000;
    give(At(1, 1), LookUpWith(cookie, "A234567"));
    CHECK(refusal() == Reason::NoRoom);
    now += 32000;
    give(At(1, 1), LookUpWith(cookie, "A234567"));
    CHECK(refusal() == Reason::StaleCookie);

    // guessing codes: ten tries at once, then one every six seconds. (The first minute after a start is over by now: ServerStartedAgain)
    give(At(3, 1), HelloOf());
    const uint64_t mine = CookieIn(out.all[0]);
    int looked = 0, held = 0;
    for (int i = 0; i < 25; i++) {
        give(At(3, 1), LookUpWith(mine, "A234567"));
        looked += refusal() == Reason::NoRoom;
        held += refusal() == Reason::Limit;
    }
    CHECK(looked == 10 && held == 15);
    now += 13000;
    give(At(3, 1), HelloOf());  // another port of the same home has no tries of its own
    looked = 0;
    for (uint16_t port = 10; port < 20; port++) {
        give(At(3, port), HelloOf());
        const uint64_t c = CookieIn(out.all[0]);
        give(At(3, port), LookUpWith(c, "A234567"));
        looked += refusal() == Reason::NoRoom;
    }
    CHECK(looked == 2);

    // asking for what is there: a hundred at once, then five a second
    RelaySettings open;
    Answers room;
    Relay other(open, Chance, Answers::Take, &room);
    std::vector<uint8_t> hello = HelloOf();
    other.Receive(At(5, 5), hello.data(), hello.size(), now);
    const uint64_t theirs = CookieIn(room.all.at(0));
    Writer host(kHost);
    host.U64(theirs);
    host.U32(1);
    host.FillTo(host.size() + 16 + 4 + 16);
    host.U32(0x0A000001u);
    host.U8(8);
    host.FillTo(host.size() + kCodeLength + kProof);
    std::vector<uint8_t> asks(host.data(), host.data() + host.size());
    int served = 0;
    for (int i = 0; i < 300; i++) {
        room.all.clear();
        other.Receive(At(5, 5), asks.data(), asks.size(), now + 1000);
        served += !room.all.empty() && room.all[0][3] == kSeat;
    }
    CHECK(served == 100);

    // a flood of hellos: 5,000 answers a second, no more
    now += 5000;
    size_t answered = 0;
    for (int i = 0; i < 20000; i++) {
        give(At(uint8_t(i), uint16_t(i)), HelloOf());
        answered += out.all.size();
    }
    CHECK(answered == 5000);
}

void Limits() {
    RelaySettings s;
    s.rooms = 3;
    s.rooms_a_home = 2;
    s.players_a_home = 3;
    World w(s);
    Person& a = Hosting(w, 1);
    Hosting(w, 1);
    Person& c = w.New(1);
    c.client->Host(8, "", 0);
    w.Run(300);
    CHECK(c.client->place_reason() == Reason::Limit);  // rooms a home
    CHECK(Tried(w, c, a.client->code()) == Reason::None);
    Person& d = w.New(1);
    CHECK(Tried(w, d, a.client->code()) == Reason::Limit);  // players a home
    Person& e = Hosting(w, 2);
    Person& f = w.New(3);
    f.client->Host(8, "", 0);
    w.Run(300);
    CHECK(f.client->place_reason() == Reason::Busy);
    // a kept code gives its place to a new room
    const std::string gone = e.client->code();
    e.client->Leave();
    w.Run(50);
    f.client->Host(8, "", 0);
    w.Run(300);
    CHECK(f.client->place() == Client::Place::In && w.relay->OpenRooms() == 3);
    CHECK(Asked(w, d, gone) == Reason::NoRoom);

    // one player floods: he is held back, and the others play on
    Person& g = Joined(w, 5, a.client->code());
    a.got.clear();
    for (int i = 0; i < 200; i++) {
        for (int k = 0; k < 100; k++) c.client->Play(0, 1000, 1000, kGame.data(), kGame.size());
        g.client->Play(0, 1000, 1000, kGame.data(), 4);
        w.Run(10);
    }
    w.Run(50);  // the last ones' way
    size_t from_c = 0, from_g = 0;
    for (const Got& m : a.got) (m.seat == g.client->seat() ? from_g : from_c)++;
    CHECK(from_g == 200 && from_c >= 3900 && from_c <= 4100);  // 2 seconds' burst and 2 seconds
    CHECK(w.relay->counts().too_many > 15000);
    // to all others at once: it counts once for each of the three
    w.Run(5000);
    a.got.clear();
    for (int i = 0; i < 4000; i++) c.client->Play(kAllSeats, 1000, 1000, kGame.data(), kGame.size());
    w.Run(100);
    CHECK(a.client->players().size() == 3 && a.got.size() == 1000);
}

void Broken() {
    // both sides, with a room under way, get messages that are cut, lengthened, changed or made up
    World w;
    Person& h = Hosting(w, 1);
    Person& a = Joined(w, 2, h.client->code());
    std::vector<std::vector<uint8_t>> seen;  // what really goes back and forth
    Answers out;
    for (int i = 0; i < 400; i++) {
        a.client->Play(i % 3 ? 0 : kAllSeats, 1000, 1001, kGame.data(), 1 + size_t(i) % kGame.size());
        w.Run(5);
        for (const auto& f : w.flying) seen.push_back(f.second.data);
        if (i % 50 == 0) a.client->LookUp(h.client->code());
        if (i % 80 == 0) h.client->Announce(1001, kGame.data(), 1 + size_t(i / 80));
    }
    CHECK(seen.size() > 300);
    seen.push_back(HelloOf());
    const char* many = std::getenv("BROKEN");
    const int count = many ? std::atoi(many) : 300000;
    for (int i = 0; i < count; i++) {
        std::vector<uint8_t> d = seen[g_chance() % seen.size()];
        switch (g_chance() % 6) {
        case 0: d.resize(g_chance() % (d.size() + 1)); break;
        case 1: d.resize(d.size() + g_chance() % 600, uint8_t(g_chance())); break;
        case 2:
            for (uint64_t n = 1 + g_chance() % 6; n && !d.empty(); n--) d[g_chance() % d.size()] = uint8_t(g_chance());
            break;
        case 3:  // another kind on the same bytes
            if (d.size() > 3) d[3] = uint8_t(g_chance() % 8 ? 1 + g_chance() % 19 : 129 + g_chance() % 19);
            break;
        case 4:
            d.resize(4 + g_chance() % 700);
            Chance(d.data(), d.size());
            d[0] = 'M', d[1] = 'R', d[2] = kVersion, d[3] = uint8_t(1 + g_chance() % 160);
            break;
        default: break;  // as it was, again
        }
        // on the heap in its exact size, so that the sanitizer sees a read one byte too far
        std::unique_ptr<uint8_t[]> exact(new uint8_t[std::max<size_t>(d.size(), 1)]);
        std::copy(d.begin(), d.end(), exact.get());
        Person& p = *w.people[g_chance() % 2];
        if (i & 1) w.relay->Receive(OneIn(0.9) ? p.at : At(uint8_t(g_chance()), 9), exact.get(), d.size(), w.now);
        else p.client->Receive(exact.get(), d.size(), w.now);
        if (i % 50 == 0) w.Run(5);
        if (i % 2000 == 0 && a.client->place() != Client::Place::In) {  // some of it is a leave or a close that counts
            if (h.client->place() != Client::Place::In) h.client->Host(8, h.client->code(), h.client->proof());
            w.Run(500);
            a.client->Join(h.client->code());
            w.Run(500);
        }
    }
    CHECK(w.relay->OpenRooms() <= 4 && w.relay->Players() <= 32);
    CHECK(w.relay->counts().junk > uint64_t(count / 20));
    // and it still works
    w.Run(40000);
    Person& h2 = Hosting(w, 20);
    Person& b = Joined(w, 21, h2.client->code());
    CHECK(Hears(w, h2, b) && Hears(w, b, h2));
}

// What the review of 2026-12-26 found, each as it was done (docs/records/2026-12-26-relay.md).
Address At6(uint16_t net48, uint16_t net64, uint16_t port) {
    Address a;
    a.ip = {0x20, 0x01, 0x0d, 0xb8, uint8_t(net48 >> 8), uint8_t(net48), uint8_t(net64 >> 8), uint8_t(net64), 0, 0, 0, 0, 0, 0, 0, 1};
    a.port = port;
    return a;
}
struct Raw {  // somebody who writes his messages by hand
    Answers out;
    std::map<uint16_t, size_t> bytes;  // what went to each port
    std::unique_ptr<Relay> relay;
    int64_t now = 1000000;
    explicit Raw(const RelaySettings& s) {
        relay = std::make_unique<Relay>(s, Chance, [](void* user, const Address& to, const uint8_t* d, size_t n) {
            auto& r = *static_cast<Raw*>(user);
            r.bytes[to.port] += n;
            Answers::Take(&r.out, to, d, n);
        }, this);
    }
    const std::vector<uint8_t>& Give(const Address& from, const Writer& w) {
        static const std::vector<uint8_t> none;
        out.all.clear();
        std::vector<uint8_t> d(w.data(), w.data() + w.size());
        relay->Receive(from, d.data(), d.size(), now);
        return out.all.empty() ? none : out.all[0];
    }
    uint64_t Cookie(const Address& at) {
        std::vector<uint8_t> d = HelloOf();
        out.all.clear();
        relay->Receive(at, d.data(), d.size(), now);
        return out.all.empty() ? 0 : CookieIn(out.all[0]);
    }
    // a room or a seat; the pass, or 0 with the reason
    uint64_t Sit(const Address& at, uint32_t who, const std::string& code = "", Reason* why = nullptr, std::string* got = nullptr) {
        Writer w(code.empty() ? kHost : kJoin);
        w.U64(Cookie(at));
        w.U32(++number);
        for (int i = 0; i < 4; i++) w.U32(1);
        w.U32(7);
        for (int i = 0; i < 4; i++) w.U32(who);
        w.U32(0x0A000000u + who);
        if (code.empty()) {
            w.U8(8);
            w.FillTo(w.size() + kCodeLength + kProof);
        } else {
            w.Bytes(code.data(), kCodeLength);
        }
        const std::vector<uint8_t> a = Give(at, w);
        Reader r(a.data() + kHead, a.size() < kHead ? 0 : a.size() - kHead);
        r.U32();
        if (a.size() < kHead || a[3] != kSeat) {
            if (why) *why = Reason(r.U8());
            return 0;
        }
        const uint64_t pass = r.U64();
        r.U16();
        if (got) got->assign(reinterpret_cast<const char*>(r.at()), kCodeLength);
        return pass;
    }
    const std::vector<uint8_t>& Life(const Address& from, uint64_t pass, uint32_t clock, uint64_t cookie) {
        Writer w(kLife);
        w.U64(pass);
        w.U32(clock);
        w.U16(0);
        w.U8(kTakesPlayers);
        w.U64(cookie);
        return Give(from, w);
    }
    void Leave(const Address& from, uint64_t pass) {
        Writer w(kLeave);
        w.U64(pass);
        Give(from, w);
    }
    uint32_t number = 0;
};

void Attacks() {
    // a room full of one's own players, turned on somebody who never asked for anything
    Raw r{RelaySettings{}};
    std::string code;
    uint64_t pass[8] = {r.Sit(At(9, 1), 1, "", nullptr, &code)};
    for (uint32_t i = 1; i < 8; i++) pass[i] = r.Sit(At(9, uint16_t(1 + i)), 1 + i, code);
    CHECK(r.relay->Players() == 8);
    const Address victim = At(200, 53), far = At(66, 6);
    size_t spoken = 0;
    for (int i = 0; i < 8; i++) {
        const std::vector<uint8_t> a = r.Life(victim, pass[i], 1000, 12345);
        CHECK(a.size() == kHead + 16 && a[3] == kProve && a.size() < 27);
        spoken += 27;
    }
    Writer shout(kToPlayer);
    shout.U64(pass[0]);
    shout.U8(kAllSeats);
    shout.U32(0);
    shout.FillTo(kMaxMessage);
    for (int i = 0; i < 40; i++) {
        r.now += 1000;
        for (int k = 0; k < 50; k++) r.Give(far, shout);  // the pass counts, from wherever it comes
        r.relay->Tick(r.now);
    }
    CHECK(r.bytes[53] == 8 * 20 && r.bytes[53] < spoken);  // the one question to each, and never more than came from it
    CHECK(r.relay->Players() == 0);  // nobody spoke from the addresses that had proved themselves: their seats went
    const uint64_t leaves = r.Sit(At(9, 1), 1);
    r.Leave(victim, leaves);
    CHECK(r.bytes[53] == 8 * 20 && r.relay->Players() == 0);

    // the same with an address that is one's own for a moment and is then left: it hears no more after half a minute
    pass[0] = r.Sit(At(9, 1), 1, "", nullptr, &code);
    pass[1] = r.Sit(At(9, 2), 2, code);
    const Address moment = At(10, 77);
    const uint64_t cookie = r.Cookie(moment);
    CHECK(r.Life(moment, pass[1], 5, cookie)[3] == kLifeBack);
    Writer word(kToPlayer);
    word.U64(pass[0]);
    word.U8(1);
    word.U32(0);
    word.U32(1);
    for (int i = 0; i < 40; i++) {
        r.now += 1000;
        r.Life(At(9, 1), pass[0], uint32_t(i + 10), 0);
        Writer from_far(kToPlayer);
        from_far.U64(pass[1]);
        from_far.U8(0);
        from_far.U32(0);
        from_far.U32(1);
        r.Give(At(66, 6), from_far);  // his pass, from anywhere
        r.Give(At(9, 1), word);
        r.relay->Tick(r.now);
    }
    CHECK(r.relay->Players() == 1);
    // an old sign of life with the right cookie does not bring the old address back
    Raw o{RelaySettings{}};
    const uint64_t one = o.Sit(At(1, 1), 1);
    o.Life(At(1, 1), one, 100, 0);
    CHECK(o.Life(At(2, 2), one, 101, o.Cookie(At(2, 2)))[3] == kLifeBack);
    const size_t before = o.bytes[1];
    CHECK(o.Life(At(1, 1), one, 99, o.Cookie(At(1, 1))).empty() || o.bytes[1] <= before + 200);
    o.out.all.clear();
    CHECK(o.Life(At(2, 2), one, 102, 0)[3] == kLifeBack);

    // rooms counted where they were opened, not where their hosts went
    Raw h{RelaySettings{}};
    Reason why = Reason::None;
    int opened = 0;
    for (uint32_t i = 0; i < 80; i++) {
        const Address home = At(1, uint16_t(100 + i)), mobile = At(2, uint16_t(100 + i));
        const uint64_t p = h.Sit(home, 100 + i, "", &why);
        if (!p) break;
        opened++;
        h.Life(mobile, p, 1, h.Cookie(mobile));
    }
    CHECK(opened == 4 && why == Reason::Limit && h.Sit(At(3, 1), 999) != 0);

    // kept codes: one home cannot push another's out
    std::string his;
    Raw k{RelaySettings{}};
    k.Leave(At(1, 1), k.Sit(At(1, 1), 1, "", nullptr, &his));
    for (uint32_t i = 0; i < 90; i++) {
        k.now += 300;
        const uint64_t p = k.Sit(At(2, 2), 1000 + i);
        CHECK(p);
        k.Leave(At(2, 2), p);
    }
    std::string again;
    CHECK(k.Sit(At(1, 9), 1, "", nullptr, &again) && again == his);  // by his device's key alone

    // an IPv6 /48 is one home, however many nets it has
    Raw v{RelaySettings{}};
    opened = 0;
    for (uint16_t net = 0; net < 40; net++) opened += v.Sit(At6(1, net, 5), 2000u + net) != 0;
    CHECK(opened == 4 && v.Sit(At6(2, 0, 5), 5000) != 0);
    int looked = 0;
    v.now += 60000;  // the minute in which wrong codes cost nothing
    for (uint16_t net = 100; net < 200; net++) {
        const std::vector<uint8_t> d = LookUpWith(v.Cookie(At6(3, net, 5)), "A234567");
        Writer w(kLookUp);
        w.Bytes(d.data() + kHead, d.size() - kHead);
        const std::vector<uint8_t> a = v.Give(At6(3, net, 5), w);
        looked += a.size() > 8 && Reason(a[8]) == Reason::NoRoom;
    }
    CHECK(looked == 10);

    // passes nobody has, by the ten thousand: new players still get their answer
    int greeted = 0;
    for (int i = 0; i < 1000; i++) {
        v.now += 1;
        for (int j = 0; j < 50; j++) {
            Writer w(kLeave);
            w.U64(77);
            w.U8(0);
            v.Give(At(uint8_t(j), 5), w);
        }
        if (i % 10 == 0) greeted += v.Cookie(At(50, 50)) != 0;
    }
    CHECK(greeted == 100);

    // the other way round: an older announcement that comes late
    Raw n{RelaySettings{}};
    std::string room;
    const uint64_t host = n.Sit(At(1, 1), 1, "", nullptr, &room);
    for (const uint32_t number : {1u, 3u, 2u}) {
        Writer w(kAnnounce);
        w.U64(host);
        w.U32(number);
        w.U16(1001);
        w.U16(1);
        w.U8(uint8_t(number));
        w.U8(99);  // more behind it, from a later app
        CHECK(n.Give(At(1, 1), w)[3] == kAnnounced);
    }
    const std::vector<uint8_t> d = LookUpWith(n.Cookie(At(2, 1)), room.c_str());
    Writer w(kLookUp);
    w.Bytes(d.data() + kHead, 12);
    for (int i = 0; i < 4; i++) w.U32(1);
    w.U32(7);
    w.Bytes(room.data(), kCodeLength);
    const std::vector<uint8_t> found = n.Give(At(2, 1), w);
    CHECK(found.size() == 24 && found[3] == kFound && found[23] == 3);
    // stand-in addresses are 10.x.y.z, nothing else
    CHECK(!ValidStandIn(0xFFFFFFFFu) && !ValidStandIn(0x0A000000u) && !ValidStandIn(0xC0A80001u) && ValidStandIn(0x0A000001u));
}

void Codes() {  // every letter about as often as another, none twice at once
    Answers out;
    RelaySettings s;
    s.letter = 'K';
    s.rooms = 4000;
    s.rooms_a_home = s.players_a_home = 1 << 20;
    Relay relay(s, Chance, Answers::Take, &out);
    std::map<char, int> letters;
    std::map<std::string, int> codes;
    for (int i = 0; i < 4000; i++) {
        Address at = At(uint8_t(i), uint16_t(1000 + i));
        at.ip[13] = uint8_t(i >> 8);
        std::vector<uint8_t> hello = HelloOf();
        const int64_t now = 1000000 + i;
        out.all.clear();
        relay.Receive(at, hello.data(), hello.size(), now);
        Writer w(kHost);
        w.U64(CookieIn(out.all.at(0)));
        w.U32(1);
        for (int k = 0; k < 16; k++) w.U8(1);
        w.U32(7);
        for (int k = 0; k < 16; k++) w.U8(uint8_t(i >> (8 * (k & 1))));
        w.U32(0x0A000001u + uint32_t(i));
        w.U8(8);
        w.FillTo(w.size() + kCodeLength + kProof);
        std::vector<uint8_t> d(w.data(), w.data() + w.size());
        out.all.clear();
        relay.Receive(at, d.data(), d.size(), now);
        CHECK(!out.all.empty() && out.all[0][3] == kSeat);
        if (out.all.empty() || out.all[0][3] != kSeat) return;
        const std::string code(reinterpret_cast<const char*>(out.all[0].data()) + 4 + 4 + 8 + 2, kCodeLength);
        CHECK(code[0] == 'K' && ValidCode(code.c_str()));
        codes[code]++;
        for (size_t k = 1; k < code.size(); k++) letters[code[k]]++;
    }
    CHECK(codes.size() == 4000 && letters.size() == size_t(kCodeLetterCount));
    for (const auto& [letter, n] : letters) CHECK(n > 640 && n < 960);  // 800 each
}

}  // namespace

int main() {
    Checksum();
    AnEvening();
    Refusals();
    BadNetwork();
    ComingBack();
    ServerStartedAgain();
    StoodStill();
    NewAddress();
    HostAway();
    SentOut();
    Strangers();
    Limits();
    Attacks();
    Codes();
    Broken();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
