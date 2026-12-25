//
//  cpacketstream.cpp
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

#include "main.h"
#include <cstdio>
#include "cpacketstream.h"

////////////////////////////////////////////////////////////////////////////////////////
// constructor

CPacketStream::CPacketStream()
{
    m_bOpen = false;
    m_bClosing = false;
    m_bCodecPending = false;
    m_bHasPendingHeader = false;
    m_uiStreamId = 0;
    m_uiPacketCntr = 0;
    m_uiInputCodec = CODEC_NONE;
    m_OwnerClient = NULL;
    m_bHasCachedOwnerIp = false;
    m_CodecStream = NULL;
    m_uiPreCodecDropped = 0;
}

////////////////////////////////////////////////////////////////////////////////////////
// open / close

bool CPacketStream::Open(const CDvHeaderPacket &DvHeader, CClient *client)
{
    bool ok = false;

    // Close publishes !m_bOpen before teardown finishes. A private Echo
    // reservation outlives the opening until its playback has finished.
    if ( !m_bOpen && !m_bClosing && !ExhaustedLocked() && !IsEchoReserved() )
    {
        // Phase 1 of a two-phase open: reserve the stream and record the
        // owner, but do NOT negotiate with the transcoder yet. The caller
        // (CReflector::OpenStream) finishes the handshake asynchronously
        // via AttachCodecStream(), releasing reflector locks during the
        // potentially slow AMBEd negotiation.
        m_bCodecPending = true;
        m_Loss = {};
        m_DrainSealed = false;
        m_UnpublishedClose = false;
        m_uiStreamId = DvHeader.GetStreamId();
        m_uiPacketCntr = 0;
        m_DvHeader = DvHeader;
        // Mark the header as pending emission. AttachCodecStream() pushes a
        // fresh copy of m_DvHeader onto the base queue at the start of
        // Phase 3, just before draining the pre-codec buffer — so on the
        // wire the header arrives ~one transcoder-roundtrip before the
        // first voice frame instead of the ~1-1.3s ahead that the old
        // Phase-1 push produced. See header comment on Open() for the
        // rationale.
        m_bHasPendingHeader = true;
        m_OwnerClient = client;
        m_CachedOwnerIp = client->GetIp();
        m_bHasCachedOwnerIp = true;
        m_LastPacketTime.Now();
        m_uiInputCodec = client->GetCodec();
        m_CodecStream = NULL;
        m_uiPreCodecDropped = 0;
        ++m_Generation;
        // Stamp the private copy once under the slot lock, before attachment.
        auto &origin = m_DvHeader.m_Origin;
        origin.generation = m_Generation;
        origin.endpoint = *m_CachedOwnerIp.GetSockAddr();
        origin.streamId = DvHeader.GetStreamId();
        origin.module = DvHeader.GetRpt2Module();
        origin.protocol = (uint8)client->GetProtocol();
        origin.local = DvHeader.IsLocalOrigin();
        origin.hasOwner = true;
        m_bOpen = true;
        ok = true;
    }
    return ok;
}

// A live lookup and its optional transfer share one critical section.
// Historical endpoint matching deliberately ignores source port changes.
// Enabled native Echo protocols compare the full endpoint on every stream.
bool CPacketStream::MatchInput(CStreamReservation r, uint16 sid, const CIp *ip,
                               std::unique_ptr<CPacket> *frame, bool endpoint)
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    if ( !AcceptsLocked(r) || GetStreamId() != sid )
        return false;
    const CIp *owner = GetOwnerIp();
    if ( endpoint && (!ip || !owner || !(*owner == *ip)) )
        return false;
    if ( ip && (!owner || ip->GetAddr() != owner->GetAddr()) )
        return false;
    if ( frame )
        Push(std::move(*frame));
    return true;
}

void CPacketStream::Tickle(CStreamReservation r)
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    if ( AcceptsLocked(r) )
        m_LastPacketTime.Now();
}

bool CPacketStream::ClaimClose(CStreamReservation r, bool expiredOnly, std::unique_ptr<CPacket> last)
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    // A private Echo recording also expires at its admission bound.
    if ( !AcceptsLocked(r) || (expiredOnly && !IsExpired() && !EchoExpired()) )
        return false;
    if ( last )
    {
        if ( last->GetStreamId() != GetStreamId() || !last->IsLastPacket() )
            return false;
        Push(std::move(last));
    }
    if ( !TryBeginClose() ) return false;
    // A returning negotiation can clear the pending flag during the drain.
    m_UnpublishedClose = m_bHasPendingHeader;
    return true;
}

void CPacketStream::AttachCodecStream(CStreamReservation opening, CCodecStream *&codecStream,
                                      bool transcodeRequested, bool stopping)
{
    // Caller holds the CPacketStream lock.
    // Phase 3 of the two-phase open: attach the negotiated CCodecStream
    // (or NULL if the transcoder was unavailable) and replay any voice
    // frames that were buffered during Phase 2.

    if ( m_bOpen && codecStream && codecStream == m_CodecStream )
    {
        codecStream = NULL;
        return;
    }
    if ( !opening || !(ReservationLocked() == opening) || !m_bCodecPending )
        return;

    // Only the original closing opening can surrender its unpublished FIFO.
    if ( (m_bClosing & Closing) || stopping )
    {
        if ( stopping ) m_Loss.Note(Cause::Shutdown);
        if ( m_bHasPendingHeader ) m_Loss.flags |= Header;
        DiscardPreCodec();
        m_bHasPendingHeader = false;
        m_bCodecPending = false;
        return;
    }

    m_CodecStream = codecStream;
    codecStream = NULL;
    // Only warn when the caller actually asked for transcoding and didn't
    // get any (e.g. ambed unavailable). Paths that intentionally skip the
    // transcoder (late-entry promotion) pass transcodeRequested=false.
    if ( m_CodecStream == NULL && transcodeRequested && m_uiInputCodec != CODEC_NONE )
    {
        std::cout << "Warning: stream opened without transcoding (ambed unavailable) — same-mode only" << std::endl;
    }

    // Emit the deferred header to the base stream queue BEFORE draining
    // the voice frames. The router thread will pick it up and fan it out
    // to egress protocols one tick later — then the voice frames follow
    // in FIFO order. This pairs the header with the first voice frame on
    // the wire within a couple of router ticks (< 50ms), matching native
    // D-Star header → first-voice timing.
    //
    // We emit even when the transcoder failed (codecStream == NULL): the
    // bypass drain below will ship raw source-codec bytes (which will be
    // silent on D-Star receivers unless the source was also D-Star), but
    // listeners still see who attempted to transmit. This matches the
    // old behaviour's semantics for the ambed-unavailable scenario.
    if ( m_bHasPendingHeader )
    {
        PushOwned(std::unique_ptr<CPacket>(new CDvHeaderPacket(m_DvHeader)));
        m_bHasPendingHeader = false;
    }

    // Drain the buffered frames in FIFO order through whichever path is
    // now live (transcoder if attached and connected, otherwise bypass).
    while ( !m_PreCodecBuffer.empty() )
    {
        std::unique_ptr<CPacket> pkt(m_PreCodecBuffer.front());
        m_PreCodecBuffer.pop();
        if ( m_CodecStream != NULL && m_CodecStream->IsConnected() && pkt->HaveTranscodableAmbe() )
        {
            m_CodecStream->Lock();
            m_CodecStream->PushOwned(std::move(pkt));
            m_CodecStream->Unlock();
        }
        else
        {
            PushOwned(std::move(pkt));
        }
    }

    if ( m_uiPreCodecDropped > 0 )
    {
        std::cout << "Warning: pre-codec buffer overflowed during transcoder open — "
                  << m_uiPreCodecDropped << " voice frame(s) dropped" << std::endl;
    }

    // After this point, Push() routes new arrivals through the normal path.
    m_bCodecPending = false;
}

void CPacketStream::PublishCodec(CStreamReservation opening, CCodecStream *codec,
                                  std::unique_ptr<CPacket> packet)
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    // Closing still drains until detachment. Never run ingress processing twice.
    if ( PublicationOpenLocked() && opening && ReservationLocked() == opening && codec && m_CodecStream == codec )
        PushOwned(std::move(packet));
    else if ( opening && opening.slot == this && opening.generation == m_Generation && codec &&
              (!m_CodecStream || m_CodecStream == codec) && !(m_Loss.flags & Reported) &&
              (m_DrainSealed || !m_bOpen) )
    {
        ++m_Loss.rejected;
        if ( packet->IsLastPacket() ) m_Loss.terminal |= Returned;
    }
}

// Global seal, after producers exit. Workers can still hold private
// batches, so revoke publication but leave queues and the header intact.
void CPacketStream::Seal()
{
    Summary retained;
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        if ( m_bOpen || AwaitingRouterLocked() ) m_Loss.Note(Cause::Shutdown);
        if ( m_bHasPendingHeader ) m_Loss.flags |= Header;
        m_bOpen = false;
        // The coordinator joined the router and producers. Blocked survives.
        if ( AwaitingRouterLocked() ) FinishRetirementLocked();
        if ( m_Loss.flags & ReleaseFailed ) SnapshotLocked(retained, false);
    }
    retained.Print(m_DvHeader.GetRpt2Module(), "retained", NB_OF_PROTOCOLS);
}

// Only after the last worker and router have joined. Protocol copies
// transferred by the router remain exclusively protocol-owned.
void CPacketStream::DisposeResidual()
{
    Summary summary;
    if ( !empty() || !m_PreCodecBuffer.empty() ) m_Loss.Note(Cause::Shutdown);
    SnapshotLocked(summary, true);
    summary.Print(m_DvHeader.GetRpt2Module(), "shutdown-settled", NB_OF_PROTOCOLS);
    m_bCodecPending = false;
    m_bHasPendingHeader = false;
    m_uiStreamId = 0;
    m_bHasCachedOwnerIp = false;
}

void CPacketStream::DiscardPreCodec()
{
    while ( !m_PreCodecBuffer.empty() )
    {
        auto *packet = m_PreCodecBuffer.front();
        m_PreCodecBuffer.pop();
        ++m_Loss.pre;
        if ( packet->IsLastPacket() ) m_Loss.terminal |= Pre;
        delete packet;
    }
}

// Exclusive after producer/worker exit, or under the slot lock at settlement.
// Never dispose the FIFO for a budget timeout. Ordinary retirement requires
// successful handoff unless a proven transfer failure sealed that generation.
void CPacketStream::SnapshotLocked(Summary &out, bool dispose)
{
    if ( m_Loss.cause == Cause::None || (m_Loss.flags & Reported) ) return;
    if ( dispose )
    {
        DiscardPreCodec();
        while ( !empty() )
        {
            auto *packet = front();
            pop();
            ++out.fifo;
            if ( packet->IsLastPacket() ) m_Loss.terminal |= Fifo;
            delete packet;
        }
    }
    out.generation = m_Generation;
    out.loss = m_Loss;
    m_Loss.flags |= Reported;
}

void CPacketStream::Summary::Print(char module, const char *state, int targets) const
{
    if ( !generation ) return;
    const char *reason = "none";
    switch ( loss.cause )
    {
        case Cause::Budget: reason = "budget"; break;
        case Cause::Transfer: reason = "transfer"; break;
        case Cause::Shutdown: reason = "shutdown"; break;
        case Cause::Unpublished: reason = "unpublished"; break;
        case Cause::Release: reason = "release"; break;
        case Cause::None: break;
    }
    const unsigned missing = loss.FailedTransfer() ? targets - loss.firstMissing : 0;
    const unsigned terminal = loss.terminal | loss.codecTerminal;
    char line[512];
    std::snprintf(line, sizeof(line),
        "Drain module=%c generation=%llu cause=%s settlement=%s failure=%s "
        "prefix=%u poppedUnserved=%u/%d popped=%u fifo=%llu pre=%u input=%llu jitter=%llu "
        "rejected=%llu unpublished=%u terminalMask=%u partialTerminalUnserved=%u",
        module, (unsigned long long)generation, reason, state,
        loss.flags & Duplicate ? "duplicate" : loss.flags & Insert ? "insert" : "none",
        unsigned(loss.firstMissing), missing, targets, unsigned(loss.FailedTransfer()),
        (unsigned long long)fifo, unsigned(loss.pre), (unsigned long long)loss.input,
        (unsigned long long)loss.jitter, (unsigned long long)loss.rejected,
        unsigned(bool(loss.flags & Header)), terminal, terminal & Partial ? missing : 0U);
    std::cout << line << std::endl;
}

bool CPacketStream::Close()
{
    CStreamReservation opening;
    CCodecStream *codec;
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        if ( !m_bOpen ) return false;
        opening = ReservationLocked();
        codec = m_CodecStream;
        m_CodecStream = nullptr;
        m_bOpen = false;
        m_bCodecPending = false;
        m_bHasPendingHeader = false;
        m_uiStreamId = 0;
        m_OwnerClient = nullptr;
        m_bHasCachedOwnerIp = false;
        DiscardPreCodec();
    }
    if ( !codec || g_Transcoder.ReleaseStream(codec, opening) )
        return true;

    // Inaccessible while closed. Keep the opaque claim, even on a
    // membership mismatch. Neither EndClose nor a second release is safe.
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_Loss.Note(Cause::Release);
    m_Loss.flags |= ReleaseFailed;
    BlockReuse();
    m_CodecStream = codec;
    return false;
}

void CPacketStream::Push(std::unique_ptr<CPacket> Packet)
{
    // Private Echo ingress is bounded and local only. Any violation
    // invalidates the recording. The packet is consumed on return.
    if (IsEchoReserved() && (!m_bOpen || (m_bClosing & Closing) || EchoExpired() ||
        !Packet->IsDvFrame() || !Packet->IsLocalOrigin() ||
        Packet->GetStreamId() != m_uiStreamId ||
        m_uiPacketCntr >= m_EchoLink->limit + (Packet->IsLastPacket() ? 1U : 0U)))
    {
        m_EchoLink->valid = false;
        return;
    }
    // update stream dependent packet data
    m_LastPacketTime.Now();
    Packet->UpdatePids(m_uiPacketCntr);
    if (Packet->IsDvFrame()) { m_uiPacketCntr++; }

    // Transcodable packets include last frames. Keep the existing capacity.
    if ( m_bCodecPending && Packet->HaveTranscodableAmbe() )
    {
        if ( m_PreCodecBuffer.size() < PRE_CODEC_BUFFER_MAX )
        {
            m_PreCodecBuffer.push(Packet.get());
            Packet.release();
        }
        else
        {
            // Buffer full — this should be rare (100 frames = 2s of voice,
            // longer than any AMBEd handshake). Count the drop so
            // AttachCodecStream() can log it. We drop the NEW frame to
            // preserve the continuous run of already-buffered audio.
            m_uiPreCodecDropped++;
            if ( Packet->IsLastPacket() ) m_Loss.terminal |= Overflow;
            // The input owner disposes of the rejected packet on return.
        }
        return;
    }

    // Use transcoder for cross-codec conversion (D-Star, DMR, M17)
    // Each input codec transcodes to both other codecs in a combined response
    if ( m_CodecStream != NULL )
    {
        m_CodecStream->Lock();
        {
            // transcoder ready & frame need transcoding ?
            if ( m_CodecStream->IsConnected() && Packet->HaveTranscodableAmbe() )
            {
                // yes, push packet to trancoder queue
                // trancoder will push it after transcoding
                // is completed
                m_CodecStream->PushOwned(std::move(Packet));
            }
            else
            {
                // no, just bypass transcoder
                PushOwned(std::move(Packet));
            }
        }
        m_CodecStream->Unlock();
    }
    else
    {
        // No transcoder, push directly
        PushOwned(std::move(Packet));
    }
}

// Only the winning close pins the installed codec across this sample.
// No codec input can be replenished after ClaimClose. Never nest these locks.
bool CPacketStream::PipelineEmpty()
{
    CCodecStream *codec;
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        if ( !m_PreCodecBuffer.empty() ) return false;
        codec = m_bOpen ? m_CodecStream : nullptr;
    }
    return !codec || codec->IsEmpty();
}

bool CPacketStream::IsEmpty()
{
    if ( !PipelineEmpty() ) return false;
    std::lock_guard<std::mutex> lock(m_Mutex);
    return empty() && !m_RouterBusy;
}

CPacketStream::Drain CPacketStream::TrySealDrain(CStreamReservation r)
{
    const bool upstreamEmpty = PipelineEmpty();
    std::lock_guard<std::mutex> lock(m_Mutex);
    return SealDrainLocked(r, upstreamEmpty, false, false);
}

CPacketStream::Drain CPacketStream::SealDrainLocked(CStreamReservation r, bool upstreamEmpty,
                                                     bool stopping, bool atLimit)
{
    if ( !(ReservationLocked() == r) || !(m_bClosing & Closing) ) return Drain::Pending;
    if ( m_UnpublishedClose ) m_Loss.flags |= Header;
    if ( stopping || m_Loss.FailedTransfer() )
    {
        m_Loss.Note(stopping ? Cause::Shutdown : Cause::Transfer);
        m_DrainSealed = true;
        return Drain::Interrupted;
    }
    if ( !upstreamEmpty || m_RouterBusy || !empty() || !m_PreCodecBuffer.empty() )
    {
        if ( !atLimit ) return Drain::Pending;
        m_Loss.Note(Cause::Budget);
        return Drain::Interrupted;
    }
    if ( m_UnpublishedClose ) m_Loss.Note(Cause::Unpublished);

    // Linearize the last observation with M17 feedback and worker publication.
    m_DrainSealed = true;
    return m_UnpublishedClose ? Drain::Unpublished : Drain::Delivered;
}

// Sum of packets everywhere in this stream's delivery pipeline: base
// queue, pre-codec ring buffer, and the codec's internal queues + in-
// flight count. Same field set IsEmpty() inspects, returning a count
// rather than a boolean. Used by CReflector::CloseStream for drain
// stall detection — see the rationale in CloseStream.
//
// Lock discipline mirrors IsEmpty(): take the stream lock briefly to
// snapshot the base queue size, the pre-codec buffer size, and the
// codec pointer, then read the codec's depth under its own internal
// lock. Safe against concurrent Close() because CReflector::CloseStream
// holds TryBeginClose and calls Close() only AFTER the drain loop
// finishes, so m_CodecStream is not freed while a drain is in progress.
size_t CPacketStream::GetPipelineDepth(void)
{
    size_t depth;
    CCodecStream *codec;
    Lock();
    depth = size() + m_PreCodecBuffer.size();
    codec = m_bOpen ? m_CodecStream : nullptr;
    Unlock();

    if ( codec != NULL )
    {
        depth += codec->GetDepth();
    }
    return depth;
}

////////////////////////////////////////////////////////////////////////////////////////
// get

const CIp *CPacketStream::GetOwnerIp(void)
{
    if ( m_bHasCachedOwnerIp )
    {
        return &m_CachedOwnerIp;
    }
    return NULL;
}

