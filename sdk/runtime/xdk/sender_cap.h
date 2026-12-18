// mechassault-recomp patch (j, 2026-12-18): a generous per-sender limit on what reaches the title over LAN / Virtual
// LAN. Each sender (its IPv4 address, network order) has two token buckets: datagrams (1,000 a second, bursts of 2,000)
// and bytes (1 MiB a second, bursts of 2 MiB). A real 8-player game sends each PC about 20 datagrams a second per
// player and well under 64 KiB a second, so play never comes near either; a flood from one PC is cut to the limit
// while every other sender is untouched. At most 64 senders are tracked: a new one replaces the one heard from least
// recently. The time is passed in (milliseconds of a steady clock), so tests need no clock. Not thread safe: xnet keeps
// its one copy under its own lock.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace xnet {

class SenderCap {
public:
    static constexpr double kDatagramsPerSecond = 1000;
    static constexpr double kDatagramBurst = 2000;
    static constexpr double kBytesPerSecond = 1024.0 * 1024.0;
    static constexpr double kByteBurst = 2.0 * 1024.0 * 1024.0;
    static constexpr size_t kMaxSenders = 64;

    // a datagram of `bytes` from `address` at `now_ms`: true to let it in, false to drop it (counted)
    bool Allow(uint32_t address, size_t bytes, uint64_t now_ms) {
        Sender& s = Find(address, now_ms);
        const double dt = now_ms > s.last_ms ? double(now_ms - s.last_ms) / 1000.0 : 0.0;
        s.last_ms = now_ms;
        s.datagrams = Fill(s.datagrams + dt * kDatagramsPerSecond, kDatagramBurst);
        s.bytes = Fill(s.bytes + dt * kBytesPerSecond, kByteBurst);
        if (s.datagrams < 1.0 || s.bytes < double(bytes)) {
            s.dropped++;
            total_dropped_++;
            return false;
        }
        s.datagrams -= 1.0;
        s.bytes -= double(bytes);
        return true;
    }

    // datagrams dropped from this address while it was tracked
    uint64_t Dropped(uint32_t address) const {
        for (const Sender& s : senders_)
            if (s.address == address) return s.dropped;
        return 0;
    }
    uint64_t TotalDropped() const { return total_dropped_; }
    size_t Tracked() const { return senders_.size(); }
    void Clear() {
        senders_.clear();
        total_dropped_ = 0;
    }

private:
    struct Sender {
        uint32_t address = 0;
        uint64_t last_ms = 0;
        double datagrams = kDatagramBurst, bytes = kByteBurst;
        uint64_t dropped = 0;
    };

    static double Fill(double v, double cap) { return v > cap ? cap : v; }

    Sender& Find(uint32_t address, uint64_t now_ms) {
        for (Sender& s : senders_)
            if (s.address == address) return s;
        if (senders_.size() >= kMaxSenders) {
            size_t oldest = 0;
            for (size_t i = 1; i < senders_.size(); i++)
                if (senders_[i].last_ms < senders_[oldest].last_ms) oldest = i;
            senders_[oldest] = Sender{};
            senders_[oldest].address = address;
            senders_[oldest].last_ms = now_ms;
            return senders_[oldest];
        }
        Sender s;
        s.address = address;
        s.last_ms = now_ms;
        senders_.push_back(s);
        return senders_.back();
    }

    std::vector<Sender> senders_;
    uint64_t total_dropped_ = 0;
};

}  // namespace xnet
