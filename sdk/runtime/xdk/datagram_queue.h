// mechassault-recomp patch: the datagrams Online Play hands to one of the title's UDP sockets (xnet.cpp), kept in
// memory in the order they came until the title reads them. Before, each went to the socket's port through a
// loopback socket of this process, behind a secret header; now nothing of Online Play passes through the host's
// network stack between the peer connection and the title.
//
// As a UDP socket's own receive buffer, the queue is bounded: past kMaxDatagrams or kMaxBytes a new datagram is
// dropped (counted), never an older one, and the title reads the rest in order. Not thread safe on its own: xnet.cpp
// holds its socket lock around every call.
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

namespace xnet {

struct QueuedDatagram {
    uint32_t address = 0;  // the sender's stand-in address, network order
    uint16_t port = 0;     // the sender's port, network order
    std::vector<uint8_t> data;
};

class DatagramQueue {
public:
    // Windows' default UDP receive buffer is 64 KB; twice that, as a game's burst after a pause can be large
    static constexpr size_t kMaxDatagrams = 256;
    static constexpr size_t kMaxBytes = 128 * 1024;

    // false when it was dropped: the queue is full
    bool Push(uint32_t address, uint16_t port, const uint8_t* data, size_t size) {
        if (items_.size() >= kMaxDatagrams || bytes_ + size > kMaxBytes) {
            dropped_++;
            return false;
        }
        QueuedDatagram d;
        d.address = address;
        d.port = port;
        d.data.assign(data, data + size);
        bytes_ += size;
        items_.push_back(std::move(d));
        return true;
    }

    // the oldest datagram, taken off; false when none waits
    bool Pop(QueuedDatagram& out) {
        if (items_.empty()) return false;
        out = std::move(items_.front());
        items_.pop_front();
        bytes_ -= out.data.size();
        return true;
    }

    void Clear() {
        items_.clear();
        bytes_ = 0;
    }

    bool Empty() const { return items_.empty(); }
    size_t Count() const { return items_.size(); }
    size_t Bytes() const { return bytes_; }
    uint64_t Dropped() const { return dropped_; }

private:
    std::deque<QueuedDatagram> items_;
    size_t bytes_ = 0;
    uint64_t dropped_ = 0;
};

}  // namespace xnet
