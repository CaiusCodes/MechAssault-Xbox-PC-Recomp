// Online Play's per-socket datagram queue (sdk/runtime/xdk/datagram_queue.h): order, bounds, dropping the newest
// when full, clearing, and one producer and one consumer under a lock as xnet.cpp uses it
#include "xdk/datagram_queue.h"

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <vector>

static int g_failed = 0;
#define CHECK(c)                                                       \
    do {                                                               \
        if (!(c)) {                                                    \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            g_failed++;                                                \
        }                                                              \
    } while (0)

using xnet::DatagramQueue;
using xnet::QueuedDatagram;

static std::vector<uint8_t> Bytes(size_t n, uint8_t fill) { return std::vector<uint8_t>(n, fill); }

static void Order() {
    DatagramQueue q;
    for (uint8_t i = 0; i < 10; i++) {
        auto d = Bytes(i + 1u, i);
        CHECK(q.Push(0x0100000A + i, uint16_t(1000 + i), d.data(), d.size()));
    }
    CHECK(q.Count() == 10);
    CHECK(q.Bytes() == 55);
    for (uint8_t i = 0; i < 10; i++) {
        QueuedDatagram d;
        CHECK(q.Pop(d));
        CHECK(d.address == 0x0100000Au + i);
        CHECK(d.port == 1000 + i);
        CHECK(d.data.size() == i + 1u);
        CHECK(d.data.empty() || d.data.front() == i);
    }
    QueuedDatagram none;
    CHECK(!q.Pop(none));
    CHECK(q.Empty() && q.Bytes() == 0);
}

static void CountBound() {
    DatagramQueue q;
    auto d = Bytes(4, 7);
    for (size_t i = 0; i < DatagramQueue::kMaxDatagrams; i++) CHECK(q.Push(1, 2, d.data(), d.size()));
    CHECK(!q.Push(1, 3, d.data(), d.size()));  // the newest is the one dropped
    CHECK(q.Dropped() == 1);
    QueuedDatagram first;
    CHECK(q.Pop(first) && first.port == 2);
    CHECK(q.Push(1, 4, d.data(), d.size()));  // room again
}

static void ByteBound() {
    DatagramQueue q;
    auto big = Bytes(1472, 1);
    size_t fit = DatagramQueue::kMaxBytes / big.size();
    for (size_t i = 0; i < fit; i++) CHECK(q.Push(1, 2, big.data(), big.size()));
    CHECK(!q.Push(1, 2, big.data(), big.size()));
    CHECK(q.Bytes() <= DatagramQueue::kMaxBytes);
    auto small = Bytes(DatagramQueue::kMaxBytes - q.Bytes(), 2);
    CHECK(q.Push(1, 2, small.data(), small.size()));  // exactly full is allowed
    CHECK(q.Bytes() == DatagramQueue::kMaxBytes);
    CHECK(q.Dropped() == 1);
}

static void ClearDropsAll() {
    DatagramQueue q;
    auto d = Bytes(100, 3);
    for (int i = 0; i < 5; i++) q.Push(1, 2, d.data(), d.size());
    q.Clear();
    QueuedDatagram x;
    CHECK(q.Empty() && q.Bytes() == 0 && !q.Pop(x));
}

// a network thread pushing while the title's thread waits and reads, both under one lock with a condition variable
static void Threads() {
    std::mutex lock;
    std::condition_variable arrived;
    DatagramQueue q;
    constexpr uint32_t kCount = 200000;
    uint32_t got = 0, expect = 0, lost = 0;
    bool done = false;
    std::thread producer([&] {
        for (uint32_t i = 0; i < kCount; i++) {
            uint8_t b[8];
            for (int k = 0; k < 4; k++) b[k] = uint8_t(i >> (8 * k));
            std::lock_guard<std::mutex> g(lock);
            q.Push(i, 0, b, sizeof(b));
            arrived.notify_all();
        }
        std::lock_guard<std::mutex> g(lock);
        done = true;
        arrived.notify_all();
    });
    for (;;) {
        std::unique_lock<std::mutex> g(lock);
        arrived.wait_for(g, std::chrono::milliseconds(50), [&] { return !q.Empty() || done; });
        QueuedDatagram d;
        bool any = false;
        while (q.Pop(d)) {
            any = true;
            uint32_t v = uint32_t(d.data[0]) | uint32_t(d.data[1]) << 8 | uint32_t(d.data[2]) << 16 |
                         uint32_t(d.data[3]) << 24;
            CHECK(v == d.address);
            CHECK(v >= expect);  // never out of order; a gap only where the queue was full
            if (v > expect) lost += v - expect;
            expect = v + 1;
            got++;
        }
        if (done && !any && q.Empty()) break;
    }
    producer.join();
    lost += kCount - expect;  // the last ones, when the queue was full as they came
    CHECK(got + lost == kCount);
    CHECK(lost == q.Dropped());
    std::printf("threads: %u read, %u dropped while full\n", got, lost);
}

int main() {
    Order();
    CountBound();
    ByteBound();
    ClearDropsAll();
    Threads();
    if (g_failed) {
        std::printf("%d checks failed\n", g_failed);
        return 1;
    }
    std::printf("datagram_queue_test: all passed\n");
    return 0;
}
