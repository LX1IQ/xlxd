//
//  cpacketstream.h
//  xlxd
//
//  Created by Jean-Luc Deltombe (LX3JL) on 06/11/2015.
//  Copyright © 2015 Jean-Luc Deltombe (LX3JL). All rights reserved.
//
//  Copyright (c) 2026 Luc Engelmann (LX1IQ)
//  Maintenance and further development of XLX.
// ----------------------------------------------------------------------------
//    This file is part of xlxd.
//
//    xlxd is free software: you can redistribute it and/or modify
//    it under the terms of the GNU General Public License as published by
//    the Free Software Foundation, either version 3 of the License, or
//    (at your option) any later version.
//
//    xlxd is distributed in the hope that it will be useful,
//    but WITHOUT ANY WARRANTY; without even the implied warranty of
//    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
//    GNU General Public License for more details.
//
//    You should have received a copy of the GNU General Public License
//    along with Foobar.  If not, see <http://www.gnu.org/licenses/>. 
// ----------------------------------------------------------------------------

#ifndef cpacketstream_h
#define cpacketstream_h

#include <atomic>
#include <queue>
#include "cstreamreservation.h"
#include "cpacketqueue.h"
#include "ctimepoint.h"
#include "cdvheaderpacket.h"
#include "ctranscoder.h"

////////////////////////////////////////////////////////////////////////////////////////

//#define STREAM_TIMEOUT      (0.600)
#define STREAM_TIMEOUT      (1.600)

// Maximum number of voice frames held in the pre-codec ring buffer while
// the transcoder stream is being opened. Sized to comfortably cover the
// 1050ms AMBEd handshake window at a 20ms frame cadence: 100 frames × 20ms
// = 2 seconds. Frames are preserved (not dropped) and replayed through
// the transcoder once it attaches so cross-mode listeners receive the full
// transmission including the first second.
#define PRE_CODEC_BUFFER_MAX        100

////////////////////////////////////////////////////////////////////////////////////////
// class

class CPacketStream : public CPacketQueue
{
public:
    // constructor
    CPacketStream();
    
    // destructor
    virtual ~CPacketStream() {};

    // open / close
    // Open() is the "phase 1" of a two-phase open. It reserves the stream
    // and records the owner client, but does NOT negotiate with the
    // transcoder (that happens asynchronously via AttachCodecStream after
    // the caller releases reflector locks). Voice frames arriving between
    // Open() and AttachCodecStream() are held in a pre-codec ring buffer
    // and replayed through the transcoder on attach, so no audio is lost.
    //
    // The DvHeader itself is ALSO deferred — not pushed to the base stream
    // queue at Open() time. Instead m_bHasPendingHeader is set and the
    // header is emitted at the top of AttachCodecStream(), immediately
    // before the pre-codec buffer drains. This keeps header → first-voice
    // timing tight on the wire (~200ms gap, matching native D-Star within
    // the AMBEd handshake window) instead of the ~1-1.3s "orphan header"
    // gap that the old immediate-push behaviour produced. Strict D-Star
    // gateways (e.g. older ircDDBGateway) treat the orphan-header gap as
    // stream-abort; deferring eliminates that failure mode.
    //
    // AttachCodecStream(codecStream, transcodeRequested=true):
    //   - codecStream may be NULL, meaning no transcoder is attached
    //   - transcodeRequested=false disables the "ambed unavailable" warning
    //     for paths that deliberately skip transcoding (e.g. late-entry
    //     promotion, which cannot afford the blocking AMBEd handshake)
    // Borrows both arguments. On success the slot owns a header copy.
    bool Open(const CDvHeaderPacket &, CClient *);
    // Under the slot lock. A distinct rejected obligation stays with the
    // caller for release after unlock. An installed alias owns nothing.
    void AttachCodecStream(CStreamReservation, CCodecStream *&, bool transcodeRequested = true,
                           bool stopping = false);
    void PublishCodec(CStreamReservation, CCodecStream *, std::unique_ptr<CPacket>);
    // Called after producer joins. Keep the sealed pointer as evidence.
    void Seal();
    void DisposeResidual();
    void BlockReuse() { m_bClosing.fetch_or(Blocked); }
    bool IsCodecPending(void) const                 { return m_bCodecPending; }
    bool Close(void);

    // Caller holds the slot lock. Capture once, before dropping that lock.
    CStreamReservation ReservationLocked()
    {
        return IsOpen() ? CStreamReservation(this, m_Generation)
                        : CStreamReservation();
    }

    // push & pop
    // Consumes the packet on every path, including existing overflow handling.
    void Push(std::unique_ptr<CPacket>);
    // Callers holding the slot lock may only admit work to this opening.
    bool AcceptsLocked(CStreamReservation r) const
    {
        return r.slot == this && r.generation != 0 && r.generation == m_Generation &&
               m_bOpen && !(m_bClosing & Closing);
    }
    bool ExhaustedLocked() const { return m_Generation == UINT64_MAX; }
    bool MatchInput(CStreamReservation, uint16, const CIp *, std::unique_ptr<CPacket> * = nullptr,
                    bool endpoint = false);
    void Tickle(CStreamReservation);
    bool ClaimClose(CStreamReservation, bool, std::unique_ptr<CPacket>);
    bool IsEmpty(void);
    // Only the close claimant may seal. Feedback callers hold the slot lock.
    enum class Drain { Pending, Delivered, Unpublished, Interrupted };
    Drain TrySealDrain(CStreamReservation);
    bool PublicationOpenLocked() const { return !m_DrainSealed; }
    size_t GetPipelineDepth(void);

    // close serialization — CReflector::CloseStream uses this to guarantee
    // only one thread runs the close path on a given stream, which in turn
    // lets IsEmpty() / the drain loop safely read m_CodecStream without
    // racing against Close() freeing it.
    // A failed stale return can bar future reuse without touching the
    // successor's current opening. EndClose clears only the winner bit.
    bool TryBeginClose(void) { return !(m_bClosing.fetch_or(Closing) & Closing); }
    void EndClose(void) { m_bClosing.fetch_and(~Closing); }

    // Only the successful closer can delegate timeout retirement. Keep
    // Closing set until the sole router has finished its last fan-out.
    void AwaitRouterLocked() { m_bClosing.fetch_or(Retiring); }
    bool AwaitingRouterLocked() const { return (m_bClosing & Retiring) != 0; }
    void FinishRetirementLocked() { m_bClosing.fetch_and(~(Closing | Retiring)); }

    // Hold the dedicated module continuously from admission through TX completion.
    // Caller holds the stream lock. Bound ingress even if the router is delayed.
    // The per-recording bounds live in the token, not in every module slot.
    void BeginEcho(int seconds, const std::shared_ptr<CEchoLink> &link)
    {
        m_EchoLink = link;
        link->limit = seconds * 50;
        link->deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    }
    void ReleaseEcho() { m_EchoLink.reset(); }
    bool IsEchoReserved() const { return bool(m_EchoLink); }
    // Caller holds the stream lock. Cancellation does not release the reservation.
    int GetEchoProtocol() const { return m_EchoLink ? m_EchoLink->protocol : PROTOCOL_NONE; }
    bool EchoExpired() const
    {
        return m_EchoLink && (!m_EchoLink->valid ||
            std::chrono::steady_clock::now() >= m_EchoLink->deadline);
    }
    // Settled: closed, and neither the closer nor the router retains the opening.
    bool EchoClosed() const { return !m_bOpen && !(m_bClosing & Closing); }
    // get
    CClient         *GetOwnerClient(void)           { return m_OwnerClient; }
    void            SetOwnerClient(CClient *c)     { m_OwnerClient = c; }
    const CIp       *GetOwnerIp(void);
    bool            IsExpired(void) const           { return (m_LastPacketTime.DurationSinceNow() > STREAM_TIMEOUT); }
    bool            IsOpen(void) const              { return m_bOpen; }
    uint16          GetStreamId(void) const         { return m_uiStreamId; }
    const CCallsign &GetUserCallsign(void) const    { return m_DvHeader.GetMyCallsign(); }
    // Read-only view of the header cached at Open(). CCodecStream needs this
    // to derive the source mode (SUFFIX) and callsigns when synthesising
    // D-Star slow-data for AMBE+ transcoded egress. Do not mutate through
    // this reference — the router is allowed to rewrite RPT2 on the stream's
    // in-flight header copies, but m_DvHeader here is the opening snapshot.
    const CDvHeaderPacket &GetDvHeader(void) const  { return m_DvHeader; }
    uint32          GetPacketCount(void) const      { return m_uiPacketCntr; }
    uint8           GetInputCodec(void) const       { return m_uiInputCodec; }

protected:
    // data
    // Never reset on close. Allocate the last nonzero value only once.
    std::uint64_t       m_Generation = 0;
    // Revocable borrow under Clients only, including during gatekeeper reporting.
    friend class CReflector;
    CClient             *m_DisconnectCandidate = nullptr;
    std::atomic<bool>   m_bOpen;
    friend class CTranscoder;
    enum : unsigned char { Closing = 1, Blocked = 2, Retiring = 4 };
    std::atomic<unsigned char> m_bClosing;
    std::atomic<bool>   m_bCodecPending; // true between Open() and AttachCodecStream()
    // m_bHasPendingHeader: set in Open() alongside m_DvHeader, cleared by
    // AttachCodecStream() after the deferred header push (or on early-close
    // cleanup). Close clears it under the same lock before codec release.
    std::atomic<bool>   m_bHasPendingHeader;
    std::atomic<uint16> m_uiStreamId;
    uint32              m_uiPacketCntr;
    uint8               m_uiInputCodec;
    // Slot mutex. The sole router retains custody across the entire fan-out.
    bool                m_RouterBusy = false;
    bool                m_DrainSealed = false;
    bool                m_UnpublishedClose = false;
    bool PipelineEmpty();
    Drain SealDrainLocked(CStreamReservation, bool upstreamEmpty, bool stopping, bool atLimit);

    // One record for this generation, including the interval after Close().
    // Only the registry writes input, jitter and codecTerminal, after join.
    // These disjoint fields are read only after release or global reconciliation.
    friend class CCodecStream;
    enum class Cause : uint8 { None, Budget, Transfer, Shutdown, Unpublished, Release };
    enum : uint8 { Duplicate = 1, Insert = 2, Header = 4, Reported = 8, ReleaseFailed = 16 };
    enum : uint16 { Pre = 1, Input = 2, Jitter = 4, Returned = 8, Fifo = 16, Partial = 32, Overflow = 64 };
    struct Interruption {
        std::uint64_t input, jitter, rejected;
        uint8 pre, firstMissing;
        Cause cause;
        uint8 flags;
        uint16 terminal, codecTerminal;
        void Note(Cause why) { if ( cause == Cause::None ) cause = why; }
        bool FailedTransfer() const { return flags & (Duplicate | Insert); }
    } m_Loss {};
    static_assert(sizeof(Interruption) == 32, "M4-S accounting budget");
    static_assert(PRE_CODEC_BUFFER_MAX <= UINT8_MAX && NB_OF_PROTOCOLS <= UINT8_MAX,
                  "interruption counters too small");
    // Stack snapshot only. No queue, packet or client reference escapes.
    struct Summary {
        Interruption loss {};
        std::uint64_t generation = 0, fifo = 0;
        void Print(char module, const char *state, int targets) const;
    };
    void DiscardPreCodec();
    void SnapshotLocked(Summary &, bool dispose);

    CClient             *m_OwnerClient;
    CIp                 m_CachedOwnerIp;
    std::atomic<bool>   m_bHasCachedOwnerIp;
    CTimePoint          m_LastPacketTime;
    CDvHeaderPacket     m_DvHeader;
    CCodecStream        *m_CodecStream;

    // pre-codec ring buffer — holds voice frames arriving between Open()
    // and AttachCodecStream(). Protected by the CPacketStream lock (the
    // same one acquired by Push() callers and by AttachCodecStream()).
    std::queue<CPacket *> m_PreCodecBuffer;
    uint32              m_uiPreCodecDropped;

    // Private Echo reservation, held under the slot lock from admission
    // until playback completes. Empty on every ordinary module.
    std::shared_ptr<CEchoLink> m_EchoLink;
};

////////////////////////////////////////////////////////////////////////////////////////
#endif /* cpacketstream_h */
