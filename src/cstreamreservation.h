//  Copyright (c) 2026 Luc Engelmann (LX1IQ)
//  Maintenance and further development of XLX.
#ifndef cstreamreservation_h
#define cstreamreservation_h

#include <cstdint>

class CPacketStream;

// Borrowed slot and its local identity at capture time. Presence alone
// never authorizes a mutation. Compare under the slot lock.
struct CStreamReservation
{
    CPacketStream *slot = nullptr;
    std::uint64_t generation = 0;

    CStreamReservation() = default;
    CStreamReservation(CPacketStream *s, std::uint64_t g) : slot(s), generation(g) {}

    explicit operator bool() const { return slot != nullptr && generation != 0; }
    bool operator==(const CStreamReservation &other) const
    {
        return slot == other.slot && generation == other.generation;
    }
    CPacketStream *operator->() const { return slot; }
};

#endif
