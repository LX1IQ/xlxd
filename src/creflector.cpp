//
//  creflector.cpp
//  xlxd
//
//  Created by Jean-Luc Deltombe (LX3JL) on 31/10/2015.
//  Copyright © 2015 Jean-Luc Deltombe (LX3JL). All rights reserved.
//  Copyright 2026 Andy Taylor (MW0MWZ)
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
#include "cconfig.h"
#include <string.h>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <stdexcept>
#include <algorithm>
#include <memory>
#include <random>
#include <cerrno>
#include <system_error>
#ifdef RUN_AS_DAEMON
#include "csyslog.h"
#endif
#include <fcntl.h>
#include <limits.h>
#include <linux/magic.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <sys/xattr.h>
#include <unistd.h>
#include "creflector.h"
#include "cxmlrecord.h"
#include "cgatekeeper.h"
#include "cdmriddirfile.h"
#include "cdmriddirhttp.h"
#include "ctranscoder.h"
#include "cysfnodedirfile.h"
#include "cysfnodedirhttp.h"
#include "cnxdniddirfile.h"
#include "cnxdniddirhttp.h"

////////////////////////////////////////////////////////////////////////////////////////
// constructor

CReflector::CReflector()
{
    m_XmlReportThread = NULL;
    m_JsonReportThread = NULL;
    m_bJsonRunning = false;
    for ( int i = 0; i < NB_OF_MODULES; i++ )
    {
        m_RouterThreads[i] = NULL;
    }
    ::memset(m_Mac, 0, sizeof(m_Mac));
#ifdef DEBUG_DUMPFILE
    m_DebugFile.open("/Users/jean-luc/Desktop/xlxdebug.txt");
#endif
}

CReflector::CReflector(const CCallsign &callsign)
{
#ifdef DEBUG_DUMPFILE
    m_DebugFile.close();
#endif
    m_XmlReportThread = NULL;
    m_JsonReportThread = NULL;
    m_bJsonRunning = false;
    for ( int i = 0; i < NB_OF_MODULES; i++ )
    {
        m_RouterThreads[i] = NULL;
    }
    m_Callsign = callsign;
    ::memset(m_Mac, 0, sizeof(m_Mac));
}

////////////////////////////////////////////////////////////////////////////////////////
// destructor

CReflector::~CReflector()
{
    if ( IsStopping() ) return;
    m_State = State::Stopping;
    WakeXmlForStop();
    if ( m_XmlReportThread != NULL )
    {
        m_XmlReportThread->join();
        delete m_XmlReportThread;
    }
    if ( m_JsonReportThread != NULL )
    {
        m_JsonReportThread->join();
        delete m_JsonReportThread;
    }
    for ( int i = 0; i < NB_OF_MODULES; i++ )
    {
        if ( m_RouterThreads[i] != NULL )
        {
             m_RouterThreads[i]->join();
             delete m_RouterThreads[i];
        }
    }
}


////////////////////////////////////////////////////////////////////////////////////////
// operation

bool CReflector::Start(void)
{
    if ( IsStopping() ) return false;
    try
    {
        if ( StartComponents() ) return true;
    }
    catch ( const std::exception &error )
    {
        std::fprintf(stderr, "Reflector startup failed: %s\n", error.what());
    }
    catch (...)
    {
        std::fputs("Reflector startup failed\n", stderr);
    }

    // Only the startup owner unwinds. Never turn a blocked join, a concurrent
    // request or an ordinary startup failure into exceptional termination.
    bool unsafeExit = false;
    if ( CoordinateStop(unsafeExit) == State::Incomplete && unsafeExit )
    {
        // Incomplete means live dependencies remain with no safe custodian
        // after Start returns. Normal exit would re-enter their destructors.
        std::_Exit(EXIT_FAILURE);
    }
    return false;
}

bool CReflector::StartComponents()
{
    bool ok = true;

    // init gate keeper
    ok &= g_GateKeeper.Init();
    
    // init dmrid directory
    g_DmridDir.Init();
    
    // init wiresx node directory
    g_YsfNodeDir.Init();

    // init nxdn id directory
    g_NxdnIdDir.Init();

    // init the transcoder
    g_Transcoder.Init();
    
    // create protocols
    ok &= m_Protocols.Init();
    
    // if ok, start threads
    if ( ok )
    {
        // start one thread per reflector module
        for ( int i = 0; i < NB_OF_MODULES; i++ )
        {
            m_RouterThreads[i] = new std::thread(CReflector::RouterThread, this, &(m_Streams[i]));
        }

        // start the reporting threads
        m_XmlReportThread = new std::thread(CReflector::XmlReportThread, this);
#ifdef JSON_MONITOR
        // the UDP JSON monitor feed is off unless it is enabled and a key is set,
        // so when it is off nothing listens on the port at all
        if ( g_Config.IsJsonEnabled() && !g_Config.GetJsonApiKey().empty() )
        {
            m_bJsonRunning = true;
            m_JsonReportThread = new std::thread(CReflector::JsonReportThread, this);
        }
        else
        {
            std::cout << "JSON monitor feed disabled (needs JSON ENABLE=1 and an APIKEY)" << std::endl;
        }
#endif
    }
    return ok;
}

void CReflector::WakeXmlForStop()
{
    // m_State already left Running. Taking the wait mutex orders this
    // notification after any predicate check made by the XML thread.
    {
        std::lock_guard<std::mutex> lock(m_XmlMutex);
    }
    m_XmlWake.notify_all();
}

CReflector::State CReflector::Stop()
{
    bool unsafeExit = false;
    const State result = CoordinateStop(unsafeExit);
    // Only the elected owner can report an unsafe returned outcome.
    // The coordinator has logged the failed dependency. Static teardown
    // would invalidate retained workers or repeat unresolved destruction.
    if ( result == State::Incomplete && unsafeExit )
        std::_Exit(EXIT_FAILURE);
    return result;
}

CReflector::State CReflector::CoordinateStop(bool &unsafeExit)
{
    if ( IsStopping() ) return m_State.load();
    GetClients();
    State expected = State::Running;
    const bool winner = m_State.compare_exchange_strong(expected, State::Stopping);
    ReleaseClients();
    if ( !winner ) return expected;

    std::cerr << "Reflector stopping" << std::endl;
    try
    {
        StopComponents(unsafeExit);
        m_State = State::Stopped;
        std::cerr << "Reflector internal cleanup complete" << std::endl;
    }
    catch ( const std::exception &error )
    {
        m_State = State::Incomplete;
        std::cerr << "Reflector cleanup incomplete: " << error.what() << std::endl;
    }
    catch (...)
    {
        m_State = State::Incomplete;
        std::cerr << "Reflector cleanup incomplete: producer exit unconfirmed" << std::endl;
    }
    return m_State.load();
}

void CReflector::StopComponents(bool &unsafeExit)
{
    // Interrupt long waits together. Keep the data alive through producer exit.
    WakeXmlForStop();
    g_GateKeeper.RequestStop();
    g_DmridDir.RequestStop();
    g_YsfNodeDir.RequestStop();
    g_NxdnIdDir.RequestStop();

    // A failed join leaves its handle and dependencies in place. Still
    // let independent producers finish their ordinary release obligations.
    const char *unconfirmed = nullptr;
    auto join = [&unconfirmed](std::thread *&thread, const char *phase) {
        if ( !thread ) return;
        try
        {
            thread->join();
            delete thread;
            thread = nullptr;
        }
        catch (...)
        {
            if ( !unconfirmed ) unconfirmed = phase;
        }
    };
    join(m_XmlReportThread, "XML worker still owned");
    m_bJsonRunning = false;
    join(m_JsonReportThread, "JSON worker still owned");
    for ( auto &router : m_RouterThreads )
        join(router, "router join unconfirmed, ordinary duties unresolved");

    // A router with unproved exit can still access protocol queues.
    // Do not tear down those consumers underneath it.
    for ( auto *router : m_RouterThreads )
        if ( router )
        {
            unsafeExit = true;
            throw std::runtime_error(unconfirmed);
        }
    try
    {
        m_Protocols.Close();
    }
    catch (...)
    {
        if ( !unconfirmed ) unconfirmed = "protocol join unconfirmed, ordinary duties unresolved";
    }
    if ( unconfirmed )
    {
        unsafeExit = true;
        throw std::runtime_error(unconfirmed);
    }

    // All ordinary producers are gone. No further peer or stream
    // mutation is possible. Workers can only publish until Seal.
    for ( auto &stream : m_Streams )
    {
        CClient *owner = stream.GetOwnerClient();
        if ( owner && m_Clients.IsClient(owner) && owner->IsAMaster() )
            owner->NotAMaster();
        stream.SetOwnerClient(nullptr);
        stream.Seal();
    }
    try
    {
        if ( !g_Transcoder.Close(m_Streams.data(), m_Streams.size()) )
            unconfirmed = "unresolved transcoder ownership or worker";
    }
    catch (...)
    {
        unconfirmed = "transcoder worker termination unconfirmed";
    }
    if ( !unconfirmed )
    {
        for ( auto &stream : m_Streams )
            stream.DisposeResidual();
        for ( auto &pending : m_PendingEntries )
            pending.Clear();
        // Routers and protocol TX have joined. Drop any unfinished recording.
        if ( g_Config.IsEchoEnabled() )
            ClearEcho();
        if ( !m_Peers.ReleaseClientAliases(m_Clients) )
            unconfirmed = "peer client ownership unresolved";
    }

    // Stop independent helpers even if one join fails. Retain their
    // storage and the first failure until the process owner decides.
    try { g_GateKeeper.Close(); }
    catch (...) { if ( !unconfirmed ) unconfirmed = "gatekeeper join unconfirmed"; }
    try { g_DmridDir.Close(); }
    catch (...) { if ( !unconfirmed ) unconfirmed = "DMR directory join unconfirmed"; }
    try { g_YsfNodeDir.Close(); }
    catch (...) { if ( !unconfirmed ) unconfirmed = "YSF directory join unconfirmed"; }
    try { g_NxdnIdDir.Close(); }
    catch (...) { if ( !unconfirmed ) unconfirmed = "NXDN directory join unconfirmed"; }
    if ( unconfirmed )
    {
        unsafeExit = true;
        throw std::runtime_error(unconfirmed);
    }

}

////////////////////////////////////////////////////////////////////////////////////////
// stream opening & closing

CStreamReservation CReflector::OpenStream(CDvHeaderPacket *&DvHeader, CClient *client)
{
    CStreamReservation reservation;

    // Caller MUST hold the Clients lock. This function may TEMPORARILY
    // release it during the transcoder handshake (see Phase 2 below). On
    // return the Clients lock is always re-acquired, but the `client`
    // pointer passed in may have been freed if the client's keepalive
    // expired mid-handshake — DO NOT dereference it after this returns.
    // Refusal retains the header. If admission was consumed but retired
    // during negotiation, both the returned reservation and header are empty.

    // check sid is not NULL
    if ( IsStopping() || DvHeader->GetStreamId() == 0 )
    {
        return {};
    }

    // check if client is valid candidate
    if ( !m_Clients.IsClient(client) || client->IsAMaster() )
    {
        return {};
    }

    if (g_Config.IsEchoEnabled() &&
        IsEchoPlayback(DvHeader->GetStreamId(), client->GetProtocol(), client->GetIp()))
        return {};

    // check if no stream with same streamid already open (prevent loops)
    if ( IsStreamOpen(DvHeader) )
    {
        std::cout << "Detected stream loop on module " << DvHeader->GetRpt2Module()
                  << " for client " << client->GetCallsign()
                  << " with sid " << DvHeader->GetStreamId() << std::endl;
        return {};
    }

    // get the module's queue
    char module = DvHeader->GetRpt2Module();
    CPacketStream *stream = GetStream(module);
    if ( stream == NULL )
    {
        return {};
    }

    const bool echo = IsEchoModule(module);
    if (echo)
    {
        int protocol = client->GetProtocol();
        if ((protocol != PROTOCOL_DCS && protocol != PROTOCOL_DEXTRA &&
             protocol != PROTOCOL_DPLUS) ||
            client->IsPeer() || !DvHeader->IsLocalOrigin() ||
            (protocol != PROTOCOL_DPLUS && client->GetReflectorModule() != module) ||
            !client->IsAlive())
            return {};
        // Ambiguous endpoint ownership cannot support a private reply.
        int index = -1;
        if (m_Clients.FindNextClient(client->GetIp(), protocol, &index) != client ||
            m_Clients.FindNextClient(client->GetIp(), protocol, &index))
            return {};
    }

    // ----- Phase 1: reserve the stream (stream lock + Clients lock held) -----
    uint8 inputCodec = CODEC_NONE;
    uint32 transcodeSourceCodecs = 0U;
    uint32 neededCodecs = 0U;
    bool opened = false;
    bool wakeXml = false;
    stream->Lock();
    if ( stream->Open(*DvHeader, client) )
    {
        // mark client as master so it can't be deleted
        if (!echo) client->CancelEcho();
        client->SetMasterOfModule(module);
        client->Heard();
        reservation = stream->ReservationLocked();

        // The header is deferred — it stays in m_DvHeader with
        // m_bHasPendingHeader set, and AttachCodecStream() below emits
        // a fresh copy to the base queue just before draining the
        // pre-codec buffer. Keeps header → first-voice timing tight on
        // the wire (~<50ms gap) instead of the ~1-1.3s gap the old
        // immediate-push produced while AMBEd negotiated a channel.

        if (echo)
        {
            m_Echo.reset(new CEchoRecording(*client, *DvHeader));
            stream->BeginEcho(g_Config.GetEchoMaxSeconds(), m_Echo->link);
            wakeXml = MarkEchoChange();
            // Private Echo: deliberate null codec, no AMBEd request or release.
            CCodecStream *none = NULL;
            stream->AttachCodecStream(reservation, none, false);
        }
        inputCodec = stream->GetInputCodec();
        // Capture the source's full codec set (single-codec for native
        // protocols, multi-codec for XLX interlink peers) and what
        // clients on this module need. Both reads need the Clients lock,
        // which the caller holds across this whole Phase 1 block, so we
        // do them here before releasing for Phase 2.
        if (!echo)
        {
            transcodeSourceCodecs = client->GetAvailableCodecs();
            neededCodecs          = GetNeededCodecsOnModule(module);
        }
        opened = true;

        if ( client->IsPeer() )
        {
            std::cout << "Opening stream on module " << module << " for "
                      << DvHeader->GetMyCallsign() << " via " << client->GetCallsign()
                      << " with sid " << DvHeader->GetStreamId() << std::endl;
        }
        else
        {
            std::cout << "Opening stream on module " << module << " for "
                      << DvHeader->GetMyCallsign() << " on " << client->GetCallsign()
                      << " with sid " << DvHeader->GetStreamId() << std::endl;
        }
        OnStreamOpen(stream->GetUserCallsign());
    }
    stream->Unlock();
    if (wakeXml) m_XmlWake.notify_one();

    if ( !opened )
    {
        return {};
    }

    // Header ownership: on success Open() copied the header into m_DvHeader
    // by value. The caller's pointer is no longer needed here — previously
    // stream->Push(DvHeader) transferred it into the queue and the queue
    // would delete it on drain. Since we no longer push at Phase 1, we
    // must delete it ourselves to keep the caller-visible contract
    // unchanged ("on success, OpenStream consumes the pointer").
    delete DvHeader;
    DvHeader = NULL;

    if (echo)
        return reservation; // no AMBEd request, including the native-codec fallback

    // ----- Phase 2: negotiate transcoder WITHOUT holding reflector locks -----
    // g_Transcoder.GetStream() blocks up to ~1050ms waiting for AMBEd. With
    // Clients released, other protocol threads can continue processing voice
    // frames, keepalives, and new connects in parallel.
    //
    // Voice frames arriving for THIS stream during the negotiation are
    // buffered in the stream's pre-codec ring buffer (by CPacketStream::Push
    // under the stream lock) and replayed through the transcoder in Phase 3.
    ReleaseClients();

    // Decide whether a transcode is required. We engage AMBEd iff a
    // codec needed by some client on the module is NOT already
    // provided by the source's wire frame. Single-codec sources
    // (D-Star/DMR/YSF/NXDN/M17/P25 native) almost always trigger the
    // transcode because the always-on AMBE+/AMBE+2 baseline can't
    // both be satisfied by a single native codec. XLX peers may or
    // may not trigger depending on which codecs the rev carries vs
    // which clients are connected to the module:
    //   - rev 3 + only D-Star/DMR/YSF/NXDN: no transcode (AMBE+ and
    //     AMBE+2 both in wire frame; no M17/P25 demand)
    //   - rev 3 + M17 client: no transcode (Codec2 in wire frame)
    //   - rev 3 + P25 client: transcode (IMBE missing — this is the
    //     P25-over-XLX bug this design fixes)
    //   - rev 1/2 + M17 or P25 client: transcode (whichever optional
    //     codec is missing)
    //
    // Source-codec preference when multiple are available:
    //   AMBE+2 > AMBE+ > Codec2 > IMBE
    // (most-common cross-mode pairing first; IMBE only as input if
    // it's literally the only thing available, which would only
    // happen for native P25 sources).
    uint8 transcodeInputCodec = CODEC_NONE;
    if ( transcodeSourceCodecs != 0U )
    {
        const uint32 missing = neededCodecs & ~transcodeSourceCodecs;
        if ( missing != 0U )
        {
            // Pick the preferred source codec from what's available.
            if      ( transcodeSourceCodecs & (1U << CODEC_AMBE2PLUS) ) transcodeInputCodec = CODEC_AMBE2PLUS;
            else if ( transcodeSourceCodecs & (1U << CODEC_AMBEPLUS)  ) transcodeInputCodec = CODEC_AMBEPLUS;
            else if ( transcodeSourceCodecs & (1U << CODEC_CODEC2)    ) transcodeInputCodec = CODEC_CODEC2;
            else if ( transcodeSourceCodecs & (1U << CODEC_IMBE)      ) transcodeInputCodec = CODEC_IMBE;
        }
    }
    // Backward-compat fallback: if the inputCodec from the stream is
    // non-NONE (native single-codec source) but our new logic didn't
    // request a transcode (shouldn't happen given the always-on
    // AMBE+/AMBE+2 baseline, but defence-in-depth), keep the prior
    // behaviour of engaging the transcoder with the native codec.
    // Avoids any chance of regression for paths that worked before.
    if ( transcodeInputCodec == CODEC_NONE && inputCodec != CODEC_NONE )
    {
        transcodeInputCodec = inputCodec;
    }

    CCodecStream *codecStream = NULL;
    if ( transcodeInputCodec != CODEC_NONE )
    {
        codecStream = g_Transcoder.GetStream(reservation, transcodeInputCodec);
    }

    // Serialize the final authorization with Stop. Retain the slot across
    // the decision and replay, but drop Clients before touching any queue.
    GetClients();
    stream->Lock();
    const bool stopping = IsStopping();
    ReleaseClients();
    const bool silent = stopping && stream->AcceptsLocked(reservation) && stream->IsCodecPending();
    stream->AttachCodecStream(reservation, codecStream, true, stopping);
    stream->Unlock();
    if ( codecStream )
    {
        if ( !g_Transcoder.ReleaseStream(codecStream, reservation, !silent) )
            stream->BlockReuse();
    }

    // Re-acquire Clients for the caller. The `client` parameter may now be
    // stale (see contract comment at top); the caller must not dereference
    // it. The reflector's ReleaseStreamOwner path handles stale owner
    // pointers on the stream itself.
    GetClients();
    stream->Lock();
    const bool current = !IsStopping() && stream->AcceptsLocked(reservation);
    stream->Unlock();
    return current ? reservation : CStreamReservation();
}

bool CReflector::CloseStream(CStreamReservation reservation, bool expiredOnly,
                             std::unique_ptr<CPacket> last)
{
    const int idx = BeginDrain(reservation, expiredOnly, std::move(last));
    if ( idx < 0 ) return false;
    int waitedMs = 0;
    const auto progress = AdvanceDrain(reservation, idx, waitedMs, false);
    return progress == CloseProgress::Finished || progress == CloseProgress::RetirementPending;
}

int CReflector::BeginDrain(CStreamReservation reservation, bool expiredOnly,
                           std::unique_ptr<CPacket> last)
{
    CPacketStream *stream = reservation.slot;
    //
    if ( stream == NULL )
    {
        return -1;
    }

    int moduleIdx = -1;
    for ( int i = 0; i < (int)m_Streams.size(); i++ )
    {
        if ( &m_Streams[i] == stream )
        {
            moduleIdx = i;
            break;
        }
    }
    // Validate membership before dereferencing a borrowed slot. The winner
    // alone may drain, release the master and promote a waiter.
    if ( moduleIdx < 0 || !stream->ClaimClose(reservation, expiredOnly, std::move(last)) )
        return -1;

    ClearPromoted(reservation, moduleIdx);
    return moduleIdx;
}

void CReflector::ClearPromoted(CStreamReservation reservation, int moduleIdx)
{
    // Retire only this promoted reservation, while its ID is still valid.
    // Never hold the slot or pending lock across drain or codec teardown.
    {
        std::lock_guard<std::mutex> lock(m_PendingMutex[moduleIdx]);
        CPendingEntry &pending = m_PendingEntries[moduleIdx];
        if ( pending.IsPromoted() && pending.GetPromotedStream() == reservation )
        {
            pending.Clear();
        }
    }
}

// A protocol claimant waits here. The router yields to its own fan-out
// after each idle wait, retaining the same claim and requested-sleep budget.
CReflector::CloseProgress CReflector::AdvanceDrain(CStreamReservation reservation,
    int moduleIdx, int &waitedMs, bool yieldToRouter)
{
    static const int MAX_DRAIN_WAIT_MS = 2000;
    static const int DRAIN_POLL_MS = 10;
    CPacketStream *stream = reservation.slot;
    CPacketStream::Drain outcome;
    for (;;)
    {
        const bool upstreamEmpty = stream->PipelineEmpty();
        {
            std::lock_guard<std::mutex> lock(stream->m_Mutex);
            outcome = stream->SealDrainLocked(reservation, upstreamEmpty, IsStopping(),
                                              waitedMs >= MAX_DRAIN_WAIT_MS);
        }
        if ( outcome != CPacketStream::Drain::Pending ) break;
        CTimePoint::TaskSleepFor(DRAIN_POLL_MS);
        waitedMs += DRAIN_POLL_MS;
        if ( yieldToRouter && waitedMs < MAX_DRAIN_WAIT_MS )
            return CloseProgress::Waiting;
    }

    // Unpublished opening aborts have no header delivery to certify.
    const bool bEmpty = outcome != CPacketStream::Drain::Interrupted;
    CPacketStream::Summary summary;

    // Snapshot what we need under the stream + clients locks, then
    // release both before calling into the GateKeeper. This keeps the
    // GateKeeper LoopMutex completely outside the Clients lock scope
    // (eliminates a Clients → LoopMutex ordering that other paths must
    // avoid forever) without sacrificing correctness: the snapshot holds
    // everything ReportStreamClose needs, and the client pointer is
    // nulled under the stream lock so no one can dereference it after.
    GetClients();
    stream->Lock();

    CClient *client = stream->GetOwnerClient();
    // A disconnected echo owner can already be gone. The reservation and
    // opening header remain valid until EndClose, including for accounting.
    const bool echo = stream->IsEchoReserved() && stream->IsOpen();
    const bool reportClose = client != NULL || echo;
    std::shared_ptr<CEchoLink> closingLink;
    char        module = ' ';
    CCallsign   userCallsign;
    uint32_t    packetCount = 0;
    bool        clientIsPeer = false;
    if (reportClose)
    {
        module = GetStreamModule(stream);
        userCallsign = stream->GetUserCallsign();
        packetCount = stream->GetPacketCount();
    }
    if (client)
    {
        if (echo) closingLink = client->EchoLink();
        clientIsPeer = client->IsPeer();

        // client no longer a master
        client->NotAMaster();

        // Removal can revoke this borrow while the gatekeeper runs.
        if ( !clientIsPeer )
            stream->m_DisconnectCandidate = client;
        stream->SetOwnerClient(NULL);
    }

    // release clients
    ReleaseClients();

    // unlock before closing
    // to avoid double lock in associated
    // codecstream close/thread-join
    stream->Unlock();

    // Call GateKeeper and post notifications without any reflector
    // locks held. ReportStreamClose takes the GateKeeper LoopMutex;
    // keeping that outside the Clients lock means any future path that
    // needs Clients while holding LoopMutex will not deadlock here.
    bool shouldDisconnect = false;
    if (reportClose)
    {
        shouldDisconnect = g_GateKeeper.ReportStreamClose(
            module,
            userCallsign,
            packetCount,
            clientIsPeer
        );

        g_Reflector.OnStreamClose(userCallsign);

        std::cout << "Closing stream of module " << module << std::endl;
    }

    // close stream — resets state and releases transcoder stream
    const bool released = stream->Close();

    // Clients protects both revocation and use. Never retain this pointer
    // locally across unlock, even if a replacement uses the same address.
    GetClients();
    CClient *candidate = stream->m_DisconnectCandidate;
    stream->m_DisconnectCandidate = nullptr;
    if ( !released )
    {
        ReleaseClients();
        stream->Lock();
        if ( !stream->m_RouterBusy && (stream->empty() || stream->m_Loss.FailedTransfer()) )
            stream->SnapshotLocked(summary, false);
        stream->Unlock();
        summary.Print(GetModuleLetter(moduleIdx), "retained", m_Protocols.Size());
        return CloseProgress::Failed;
    }
    // A private recording disconnects only the owner of the same, still valid token.
    if ( shouldDisconnect && candidate && m_Clients.IsClient(candidate) && !candidate->IsAMaster() &&
         (!echo || (closingLink && closingLink->valid && candidate->EchoLink() == closingLink)) )
    {
        std::cout << "Loop detection: removing client " << candidate->GetCallsign() << std::endl;
        m_Clients.RemoveClient(candidate);
    }
    {
        std::lock_guard<std::mutex> lock(m_PendingMutex[moduleIdx]);
        stream->Lock();
        // Even an empty FIFO can have a final packet in router custody.
        // Never wait for the router here: it can itself be the closer.
        if ( bEmpty )
        {
            stream->SnapshotLocked(summary, false);
            stream->EndClose();
        }
        else
            stream->AwaitRouterLocked();
        stream->Unlock();
        if ( bEmpty ) PromotePendingEntry(moduleIdx);
    }
    ReleaseClients();
    if ( reservation.generation == UINT64_MAX )
        std::cout << "Stream generations exhausted on module " << GetModuleLetter(moduleIdx) << std::endl;

    summary.Print(GetModuleLetter(moduleIdx), "settled", m_Protocols.Size());
    return bEmpty ? CloseProgress::Finished : CloseProgress::RetirementPending;
}

////////////////////////////////////////////////////////////////////////////////////////
// late entry support

bool CReflector::TryLateEntry(CDvHeaderPacket *&DvHeader, CClient *client)
{
    // Clients held. Only a retained header can enter the waiting state.
    if ( IsStopping() || !DvHeader || !m_Clients.IsClient(client) )
        return false;
    char module = DvHeader->GetRpt2Module();
    if (IsEchoModule(module) || (g_Config.IsEchoEnabled() &&
        IsEchoPlayback(DvHeader->GetStreamId(), client->GetProtocol(), client->GetIp())))
        return false;
    int idx = GetModuleIndex(module);
    if ( idx < 0 )
        return false;

    // A second copy of an open transmission must not wait and be played after
    // the first one ends. Another callsign means another station that uses the
    // same stream ID by chance. It may wait. Clients guards the open headers.
    for ( CPacketStream &open : m_Streams )
    {
        if ( open.IsOpen() && open.GetStreamId() == DvHeader->GetStreamId() &&
             open.GetUserCallsign().HasSameCallsign(DvHeader->GetMyCallsign()) )
            return false;
    }

    std::lock_guard<std::mutex> lock(m_PendingMutex[idx]);

    // No future reservation exists once the last identity is allocated.
    m_Streams[idx].Lock();
    const bool exhausted = m_Streams[idx].ExhaustedLocked();
    m_Streams[idx].Unlock();
    if ( exhausted )
        return false;

    // only one pending entry per module
    if ( m_PendingEntries[idx].IsActive() )
    {
        return false;
    }

    // stash it
    m_PendingEntries[idx].Set(DvHeader, client);
    DvHeader = NULL;

    std::cout << "Late entry: stashed pending on module " << module
              << " for " << client->GetCallsign()
              << " with sid " << m_PendingEntries[idx].GetStreamId() << std::endl;

    return true;
}

bool CReflector::BufferPendingFrame(uint16 streamId, std::unique_ptr<CPacket> &frame, int protocol, const CIp *ip)
{
    for ( int i = 0; i < NB_OF_MODULES; i++ )
    {
        std::lock_guard<std::mutex> lock(m_PendingMutex[i]);
        CPendingEntry &pending = m_PendingEntries[i];

        if ( !pending.IsActive() || pending.GetStreamId() != streamId || !pending.MatchesSource(protocol, ip) )
            continue;

        // check expiry
        if ( pending.IsExpired() )
        {
            std::cout << "Late entry: pending expired on module " << GetModuleLetter(i) << std::endl;
            pending.Clear();
            return false;
        }

        // if promoted, forward directly to stream
        if ( pending.IsPromoted() )
        {
            CStreamReservation stream = pending.GetPromotedStream();
            stream->Lock();
            const bool current = stream->AcceptsLocked(stream);
            if ( current )
                stream->Push(std::move(frame));
            stream->Unlock();
            return current;
        }

        // if buffering, try to buffer
        if ( pending.IsBuffering() )
        {
            if ( pending.BufferFrame(frame) )
            {
                return true;
            }
            // buffer full — BufferFrame already transitioned to HEADER_ONLY
            std::cout << "Late entry: buffer full on module " << GetModuleLetter(i) << ", switching to pure late entry" << std::endl;
            return false;
        }

        // HEADER_ONLY state — just drop the frame
        return false;
    }

    return false;
}

CStreamReservation CReflector::GetPromotedStream(uint16 streamId, bool cancelWaiting, int protocol, const CIp *ip)
{
    for ( int i = 0; i < NB_OF_MODULES; i++ )
    {
        std::lock_guard<std::mutex> lock(m_PendingMutex[i]);
        CPendingEntry &pending = m_PendingEntries[i];

        if ( pending.IsPromoted() && pending.GetStreamId() == streamId && pending.MatchesSource(protocol, ip) )
        {
            return pending.GetPromotedStream();
        }
    }
    if ( !cancelWaiting )
        return {};

    // Preserve promoted-first SID selection. Promotion can win between
    // passes, so decide cancellation or forwarding under the same mutex.
    for ( int i = 0; i < NB_OF_MODULES; ++i )
    {
        std::lock_guard<std::mutex> lock(m_PendingMutex[i]);
        CPendingEntry &pending = m_PendingEntries[i];
        if ( pending.IsActive() && pending.GetStreamId() == streamId && pending.MatchesSource(protocol, ip) )
        {
            if ( pending.IsPromoted() )
                return pending.GetPromotedStream();
            std::cout << "Late entry: cancelled pending on module " << GetModuleLetter(i) << std::endl;
            pending.Clear();
            break;
        }
    }
    return {};
}

// True while this source waits for late entry or its promoted stream is open.
bool CReflector::HasPendingEntry(uint16 streamId, int protocol, const CIp *ip)
{
    for ( int i = 0; i < NB_OF_MODULES; i++ )
    {
        std::lock_guard<std::mutex> lock(m_PendingMutex[i]);
        const CPendingEntry &pending = m_PendingEntries[i];
        if ( pending.IsActive() && !pending.IsExpired() &&
             pending.GetStreamId() == streamId && pending.MatchesSource(protocol, ip) )
        {
            return true;
        }
    }
    return false;
}

// Called only for an actual removal under Clients, never during destruction.
void CReflector::ForgetClient(CClient *client)
{
    for ( int i = 0; i < NB_OF_MODULES; ++i )
    {
        if ( m_Streams[i].m_DisconnectCandidate == client )
            m_Streams[i].m_DisconnectCandidate = nullptr;

        std::lock_guard<std::mutex> lock(m_PendingMutex[i]);
        CPendingEntry &pending = m_PendingEntries[i];
        if ( pending.GetClient() == client && !pending.IsPromoted() )
            pending.Clear();
    }
}

void CReflector::PromotePendingEntry(int moduleIdx)
{
    // Caller holds Clients then the module pending mutex through replay.
    CPendingEntry &pending = m_PendingEntries[moduleIdx];

    if ( !pending.IsBuffering() && pending.GetState() != CPendingEntry::HEADER_ONLY )
    {
        return;
    }

    if ( IsStopping() )
    {
        pending.Clear();
        return;
    }

    if ( pending.IsExpired() )
    {
        std::cout << "Late entry: pending expired on module " << GetModuleLetter(moduleIdx) << std::endl;
        pending.Clear();
        return;
    }

    // re-validate client
    CClient *client = pending.GetClient();

    if ( !m_Clients.IsClient(client) || client->IsAMaster() )
    {
        std::cout << "Late entry: client no longer valid on module " << GetModuleLetter(moduleIdx) << std::endl;
        pending.Clear();
        return;
    }

    // D10-B: the wire SID may have become active while this header waited.
    // Clients still serializes admission and the previous slot has retired.
    if ( IsStreamOpen(pending.GetHeader()) )
    {
        pending.Clear();
        return;
    }

    // try to open the stream
    CPacketStream *stream = &m_Streams[moduleIdx];
    stream->Lock();
    if ( stream->Open(*(pending.GetHeader()), client) )
    {
        // mark client as master
        client->CancelEcho();
        client->SetMasterOfModule(GetModuleLetter(moduleIdx));
        client->Heard();

        // The header is emitted by AttachCodecStream() below via the new
        // m_bHasPendingHeader mechanism (set inside Open()). We previously
        // did an explicit stream->Push(new CDvHeaderPacket(...)) here, but
        // that produces a duplicate header on the base queue now that
        // AttachCodecStream also emits one — double-open on D-Star receivers,
        // wasted bandwidth on others. Rely on AttachCodecStream for the
        // single authoritative emission.

        // Complete the two-phase open. Late-entry promotion runs under the
        // Clients lock and cannot afford a blocking AMBEd handshake here, so
        // we attach a NULL codec stream with transcodeRequested=false to
        // suppress the spurious "ambed unavailable" warning. AttachCodecStream
        // emits the deferred header, clears m_bCodecPending, and routes any
        // buffered pre-codec frames straight to the stream queue. Cross-mode
        // transcoding is unavailable for late-entry streams — acceptable
        // because the promotion itself already implies we lost the start of
        // the transmission.
        const auto reservation = stream->ReservationLocked();
        CCodecStream *codecStream = NULL;
        stream->AttachCodecStream(reservation, codecStream, /*transcodeRequested=*/false);

        stream->Unlock();

        std::cout << "Late entry: promoted on module " << GetModuleLetter(moduleIdx)
                  << " for " << client->GetCallsign() << std::endl;

        // notify
        OnStreamOpen(stream->GetUserCallsign());

        // replay buffered frames
        pending.ReplayInto(reservation);

        // transition to promoted state for ongoing frame forwarding
        stream->Lock();
        if ( stream->AcceptsLocked(reservation) )
            pending.Promote(reservation);
        else
            pending.Clear();
        stream->Unlock();
    }
    else
    {
        // shouldn't happen — we just closed the stream
        stream->Unlock();
        std::cout << "Late entry: failed to open stream on module " << GetModuleLetter(moduleIdx) << std::endl;
        pending.Clear();
    }
}

////////////////////////////////////////////////////////////////////////////////////////
// router threads

bool CReflector::IsEchoModule(char module) const
{
    return g_Config.IsEchoEnabled() && module == g_Config.GetEchoModule();
}

bool CReflector::IsEchoStream(CPacketStream *stream)
{
    return g_Config.IsEchoEnabled() && stream == GetStream(g_Config.GetEchoModule());
}

bool CReflector::IsEchoPlayback(uint16 sid, int protocol, const CIp &ip) const
{
    std::lock_guard<std::mutex> lock(m_EchoGuardMutex);
    const auto now = std::chrono::steady_clock::now();
    for (const auto &guard : m_EchoGuards)
        if (guard.id == sid && guard.protocol == protocol && guard.ip == ip && now < guard.until)
            return true;
    return false;
}

// Only one module can hold the reservation, so expiry order is FIFO.
void CReflector::PruneEchoGuards()
{
    std::lock_guard<std::mutex> lock(m_EchoGuardMutex);
    const auto now = std::chrono::steady_clock::now();
    while (!m_EchoGuards.empty() && m_EchoGuards.front().until <= now)
        m_EchoGuards.pop_front();
}

// Called with the Echo stream locked. Signal only after releasing the stream.
bool CReflector::MarkEchoChange()
{
    std::lock_guard<std::mutex> lock(m_XmlMutex);
    if (IsStopping()) return false;
    ++m_XmlGeneration;
    return m_XmlWaitingForChange;
}

bool CReflector::ReleaseEchoReservation(CPacketStream *stream)
{
    const bool reserved = stream->IsEchoReserved();
    stream->ReleaseEcho();
    return reserved && !stream->IsOpen() && MarkEchoChange();
}

void CReflector::FinishEcho()
{
    {
        std::lock_guard<std::mutex> lock(m_EchoGuardMutex);
        m_EchoGuards.back().until = std::chrono::steady_clock::now() +
            std::chrono::milliseconds(int(STREAM_TIMEOUT * 1000));
    }
    CPacketStream *stream = GetStream(g_Config.GetEchoModule());
    stream->Lock();
    const bool wakeXml = ReleaseEchoReservation(stream);
    stream->Unlock();
    if (wakeXml) m_XmlWake.notify_one();
}

// All protocol and router threads have joined, and the core shutdown has
// sealed and disposed of the slot residue. No codec is attached to this module.
void CReflector::ClearEcho()
{
    auto *stream = GetStream(g_Config.GetEchoModule());
    if (!stream) return;
    stream->Lock();
    m_Echo.reset();
    stream->ReleaseEcho();
    stream->Unlock();
}

// Echo module router only, in place of the ordinary fan-out. The packet
// never reaches a protocol queue, a peer or AMBEd. Freed after unlock.
void CReflector::RecordEcho(CPacketStream *stream, std::unique_ptr<CPacket> packet)
{
    stream->Lock();
    // The admission snapshot already holds the header. Only this
    // private consumer ever sees packets from the dedicated module.
    if (m_Echo && !packet->IsDvHeader() && m_Echo->link->valid)
    {
        auto *frame = dynamic_cast<CDvFramePacket *>(packet.get());
        if (!frame || !frame->HasAmbeData() ||
            (!m_Echo->frames.empty() && m_Echo->frames.back()->IsLastPacket()))
            m_Echo->link->valid = false;
        else
        {
            try
            {
                m_Echo->frames.emplace_back(frame);
                packet.release();
            }
            catch (const std::bad_alloc &)
            {
                // The packet stays with this scope. Never play a partial recording.
                m_Echo->link->valid = false;
            }
        }
    }
    stream->Unlock();
}

namespace
{
// Out of line: the random source is used only by the Echo router.
__attribute__((noinline)) uint16 RandomEchoStreamId()
{
    std::random_device rd;
    return static_cast<uint16>(std::uniform_int_distribution<unsigned>(1, 65535)(rd));
}
}

// Echo module router only, on its idle path. The core closer or this
// router has settled the slot. Hand a complete recording to the TX task
// of the originating protocol, otherwise release the reservation.
void CReflector::CompleteEcho(CPacketStream *stream)
{
    std::unique_ptr<CEchoRecording> ready;
    bool wakeXml = false;
    stream->Lock();
    if (m_Echo && stream->EchoClosed() && stream->empty() && !stream->m_RouterBusy)
    {
        if (m_Echo->link->valid && m_Echo->frames.size() > 1 &&
            m_Echo->frames.back()->IsLastPacket())
            ready = std::move(m_Echo);
        else
        {
            m_Echo.reset();
            wakeXml = ReleaseEchoReservation(stream);
        }
    }
    stream->Unlock();
    if (wakeXml) m_XmlWake.notify_one();
    if (!ready) return;

    CProtocol *protocol = m_Protocols.GetProtocol(ready->protocol - 1);
    uint16 source = ready->header.GetStreamId();
    uint16 sid = RandomEchoStreamId();
    // Serialize ID selection with OpenStream and pending promotion.
    // Avoid IDs held by pending entries as well as open streams.
    GetClients();
    PruneEchoGuards();
    for (;;)
    {
        ready->header.SetStreamId(sid);
        bool busy = sid == source || IsStreamOpen(&ready->header) ||
            IsEchoPlayback(sid, ready->protocol, ready->ip);
        for (int i = 0; !busy && i < NB_OF_MODULES; ++i)
        {
            std::lock_guard<std::mutex> lock(m_PendingMutex[i]);
            busy = m_PendingEntries[i].IsActive() && m_PendingEntries[i].GetStreamId() == sid;
        }
        if (!busy) break;
        if (++sid == 0) sid = 1;
    }
    {
        std::lock_guard<std::mutex> lock(m_EchoGuardMutex);
        if (m_EchoGuards.size() >= NB_OF_MODULES) m_EchoGuards.pop_front();
        m_EchoGuards.push_back({sid, ready->protocol, ready->ip,
            std::chrono::steady_clock::time_point::max()});
    }
    ReleaseClients();
    CCallsign rpt = protocol->GetReflectorCallsign();
    rpt.SetModule(g_Config.GetEchoModule());
    ready->header.SetRpt2Callsign(rpt);
    protocol->QueueEcho(std::move(ready));
}

void CReflector::RouterThread(CReflector *This, CPacketStream *streamIn)
{
    // get our module
    uint8 uiModuleId = This->GetStreamModule(streamIn);

    // get on input queue
    CPacket *packet;
    CStreamReservation draining;
    int moduleIdx = -1;
    int waitedMs = 0;
    // The private Echo module keeps this slot lifecycle but never fans out.
    const bool echo = This->IsEchoModule(uiModuleId);

    for (;;)
    {
        // The stopping observation authorizes this pop under slot protection.
        streamIn->Lock();
        if ( This->IsStopping() )
        {
            streamIn->Unlock();
            break;
        }
        // Reaching the next pop proves the previous original has left
        // scope after all notifications. An exception never acknowledges it.
        streamIn->m_RouterBusy = !streamIn->empty();
        if ( streamIn->m_RouterBusy )
        {
            // get the packet
            packet = streamIn->front();
            streamIn->pop();
        }
        else
        {
            packet = NULL;
        }
        streamIn->Unlock();

        bool failed;
        if ( packet != NULL )
        {
            std::unique_ptr<CPacket> original(packet);
            original->SetModuleId(uiModuleId);
            if ( echo )
            {
                This->RecordEcho(streamIn, std::move(original));
                continue;
            }
            int i = 0;
            uint8 failure;
            for ( ; i < This->m_Protocols.Size(); ++i )
            {
                CPacket *copy;
                try { copy = original->Duplicate(); }
                catch ( const std::bad_alloc & )
                {
                    failure = CPacketStream::Duplicate;
                    goto interrupted;
                }
                std::unique_ptr<CPacket> packetClone(copy);

                CProtocol *protocol = This->m_Protocols.GetProtocol(i);
                if ( packetClone->IsDvHeader() )
                {
                    CCallsign csRPT = protocol->GetReflectorCallsign();
                    csRPT.SetModule(This->GetStreamModule(streamIn));
                    static_cast<CDvHeaderPacket *>(packetClone.get())->SetRpt2Callsign(csRPT);
                }

                CPacketQueue *queue = protocol->GetQueue();
                try
                {
                    queue->PushOwned(std::move(packetClone));
                }
                catch ( const std::bad_alloc & )
                {
                    // deque end insertion of a pointer has no effect on failure.
                    protocol->ReleaseQueue();
                    failure = CPacketStream::Insert;
                    goto interrupted;
                }
                catch (...)
                {
                    protocol->ReleaseQueue();
                    throw;
                }
                protocol->ReleaseQueue();
            }
            continue;

        interrupted:
            // Only a failed allocation reaches this path. No per-frame
            // result check or retry. The unsent clone is out of scope.
            // Busy pins the generation even after ordinary codec release.
            // Claim a still-active opening before unlocking. A competing
            // claimant retains every ordinary duty, including pending cleanup.
            const bool terminal = original->IsLastPacket();
            original.reset();
            streamIn->Lock();
            auto &loss = streamIn->m_Loss;
            loss.Note(CPacketStream::Cause::Transfer);
            loss.flags |= failure;
            loss.firstMissing = static_cast<uint8>(i);
            if ( terminal ) loss.terminal |= CPacketStream::Partial;
            streamIn->m_DrainSealed = true;
            streamIn->m_RouterBusy = false;
            const auto opening = streamIn->ReservationLocked();
            const bool won = opening && streamIn->TryBeginClose();
            if ( won ) streamIn->m_UnpublishedClose = streamIn->m_bHasPendingHeader;
            streamIn->Unlock();
            if ( won )
            {
                moduleIdx = This->GetModuleIndex(uiModuleId);
                This->ClearPromoted(opening, moduleIdx);
                draining = opening;
                waitedMs = 0;
            }
            failed = true;
        }
        else
            failed = false;

        // A failed handoff stays on the existing idle path until delegation.
        // Never pop its sealed tail, or make the claimant wait for this router.
        do
        {
            // Expired promoted streams may have no protocol-side claimant.
            streamIn->Lock();
            const auto reservation = streamIn->ReservationLocked();
            bool orphaned = streamIn->IsOpen() && streamIn->IsExpired();
            const bool retiring = streamIn->AwaitingRouterLocked();
            const auto flags = streamIn->m_Loss.flags;
            if ( (flags & CPacketStream::ReleaseFailed) && !(flags & CPacketStream::Reported) )
            {
                CPacketStream::Summary retained;
                streamIn->SnapshotLocked(retained, false);
                streamIn->Unlock();
                retained.Print(uiModuleId, "retained", This->m_Protocols.Size());
            }
            else if ( retiring )
            {
                CPacketStream::Summary summary;
                const auto generation = streamIn->m_Generation;
                // With publication sealed and the worker released, only this
                // router owns a failed tail. Never delete it under Clients.
                if ( !This->IsStopping() && streamIn->m_Loss.FailedTransfer() )
                    streamIn->SnapshotLocked(summary, true);
                streamIn->Unlock();
                bool ready = false;
                // Only this module router consumes the FIFO. Its previous
                // original and every unsent clone are out of scope here.
                // Recheck because publication could race the first empty pop
                // before the closer delegated retirement.
                const int idx = This->GetModuleIndex(uiModuleId);
                This->GetClients();
                try
                {
                    std::lock_guard<std::mutex> pending(This->m_PendingMutex[idx]);
                    streamIn->Lock();
                    ready = !This->IsStopping() && !streamIn->IsOpen() &&
                            streamIn->AwaitingRouterLocked() && !streamIn->m_RouterBusy &&
                            streamIn->m_Generation == generation && streamIn->empty();
                    if ( ready )
                    {
                        streamIn->SnapshotLocked(summary, false);
                        streamIn->FinishRetirementLocked();
                        failed = false;
                    }
                    streamIn->Unlock();
                    if ( ready ) This->PromotePendingEntry(idx);
                }
                catch (...)
                {
                    This->ReleaseClients();
                    throw;
                }
                This->ReleaseClients();
                summary.Print(uiModuleId, ready ? "retired" : "shutdown-pending", This->m_Protocols.Size());
            }
            else
            {
                streamIn->Unlock();
                if ( !draining && orphaned )
                {
                    moduleIdx = This->BeginDrain(reservation, true, nullptr);
                    if ( moduleIdx >= 0 )
                    {
                        draining = reservation;
                        waitedMs = 0;
                    }
                }
                if ( draining )
                {
                    const auto result = This->AdvanceDrain(draining, moduleIdx, waitedMs, true);
                    if ( result == CloseProgress::Waiting ) continue;
                    draining = CStreamReservation();
                    if ( failed && result == CloseProgress::RetirementPending ) continue;
                    if ( result == CloseProgress::Finished )
                        std::cout << "Router: closed expired stream on module " << (char)uiModuleId << std::endl;
                }
            }
            if ( !This->IsStopping() ) CTimePoint::TaskSleepFor(10);
        } while ( failed && !This->IsStopping() );

        // Only after the slot has settled. Playback runs in the protocol TX task.
        if ( echo && !This->IsStopping() )
            This->CompleteEcho(streamIn);
    }

    // No new pop on shutdown. Settle the last successful fan-out and
    // finish any ordinary claim exactly as the synchronous closer would.
    streamIn->Lock();
    streamIn->m_RouterBusy = false;
    streamIn->Unlock();
    if ( draining )
        This->AdvanceDrain(draining, moduleIdx, waitedMs, false);
}

////////////////////////////////////////////////////////////////////////////////////////
// report threads

namespace
{
// One publisher in a stable, administrator-controlled hierarchy. The C++11
// serializer needs a pathname, so never reopen a sibling in a shared directory.
bool SameXmlFile(const struct stat &a, const struct stat &b)
{
    return a.st_dev == b.st_dev && a.st_ino == b.st_ino;
}

// Keep only static labels and scalar evidence until a transition needs logging.
struct XmlFailure
{
    const char *phase = "resolve";
    const char *operation = nullptr;
    const char *reason = nullptr;
    int error = 0;
    unsigned long value = 0;

    bool Reject(const char *op, const char *why)
    {
        operation = op;
        reason = why;
        return false;
    }

    bool System(const char *op, int saved)
    {
        error = saved;
        return Reject(op, "filesystem");
    }

    bool Attributes(const char *op, ssize_t count)
    {
        if (count < 0) return System(op, errno);
        return count == 0 || Reject(op, "unsupported-metadata");
    }

    bool Mode(const char *op, mode_t mode)
    {
        value = mode & 07777;
        return Reject(op, "permission-policy");
    }
};

#ifndef DEBUG_NO_ERROR_ON_XML_OPEN_FAIL
template<size_t N>
void EscapeXmlLog(char (&out)[N], const std::string &text)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t n = 0;
    for (unsigned char c : text)
    {
        if (n + 4 + sizeof("[truncated]") > N)
        {
            memcpy(out + n, "[truncated]", sizeof("[truncated]"));
            return;
        }
        if (c < 32 || c >= 127 || c == '"' || c == '\\')
        {
            out[n++] = '\\';
            out[n++] = 'x';
            out[n++] = hex[c >> 4];
            out[n++] = hex[c & 15];
        }
        else out[n++] = c;
    }
    out[n] = 0;
}

void XmlDetail(char (&out)[256], const char *label, const XmlFailure &failure)
{
    if (!failure.operation) return;
    char extra[160] = {};
    if (failure.error)
    {
        char description[112] = {};
        try
        {
            EscapeXmlLog(description, std::error_code(failure.error, std::generic_category()).message());
        }
        catch (...) {} // The numeric error remains available.
        std::snprintf(extra, sizeof(extra), " errno=%d error=\"%s\"", failure.error, description);
    }
    else if (!strcmp(failure.reason, "permission-policy"))
        std::snprintf(extra, sizeof(extra), " mode=%04lo", failure.value);
    else if (!strcmp(failure.reason, "unsupported-filesystem"))
        std::snprintf(extra, sizeof(extra), " type=0x%lx", failure.value);

    std::snprintf(out, sizeof(out), " %s=%s phase=%s reason=%s%s",
                  label, failure.operation, failure.phase, failure.reason, extra);
}

void LogXmlTransition(const std::string &path, const XmlFailure &failure, const XmlFailure &cleanup)
{
    const bool failed = failure.operation || cleanup.operation;
    char primary[256] = {}, secondary[256] = {}, escaped[440], message[1024];
    XmlDetail(primary, "op", failure);
    XmlDetail(secondary, "cleanup", cleanup);
    EscapeXmlLog(escaped, path);
    std::snprintf(message, sizeof(message), "XML publication %s%s%s path=\"%s\"",
                  failed ? "failed" : "recovered", primary, secondary, escaped);
#ifdef RUN_AS_DAEMON
    csyslog::syslog(failed ? LOG_ERR : LOG_INFO, "%s", message);
#else
    (failed ? std::cerr : std::cout) << message << std::endl;
#endif
}
#endif

bool XmlDirectory(const std::string &path, struct stat &info, XmlFailure &failure)
{
    struct statfs fs;
    if (::stat(path.c_str(), &info)) return failure.System("stat-parent", errno);
    if (!S_ISDIR(info.st_mode)) return failure.Reject("parent", "not-directory");
    if (info.st_uid != 0 && info.st_uid != ::geteuid())
        return failure.Reject("parent", "untrusted-owner");
    if (info.st_mode & 0022) return failure.Mode("parent", info.st_mode);
    if (!failure.Attributes("listxattr-parent", ::listxattr(path.c_str(), NULL, 0))) return false;
    if (::statfs(path.c_str(), &fs)) return failure.System("statfs-parent", errno);

    // Limit automatic replacement to known local filesystem types.
    if (fs.f_type == EXT4_SUPER_MAGIC || fs.f_type == TMPFS_MAGIC ||
           fs.f_type == XFS_SUPER_MAGIC || fs.f_type == BTRFS_SUPER_MAGIC ||
           fs.f_type == F2FS_SUPER_MAGIC) return true;
    failure.value = fs.f_type;
    return failure.Reject("parent", "unsupported-filesystem");
}

struct XmlTarget
{
    std::string path, directory;
    struct stat parent{}, file{};
    bool exists = false;

    mode_t ReplacementMode(const std::string &name) const
    {
        if (!exists) return name == XML_PATH ? 0644 : 0600;

        // Migrate only the standard daemon's legacy modes on the new inode.
        // Keep the original mode intact for the pre-rename identity check.
        const mode_t mode = file.st_mode & 07777;
        if ((mode == 0666 || mode == 0664) && name == XML_PATH) return 0644;
        return mode;
    }

    bool Resolve(const std::string &name, XmlFailure &failure)
    {
        if (name.empty() || name[0] != '/' || name.back() == '/')
            return failure.Reject("path", "invalid-path");
        const std::string::size_type slash = name.rfind('/');
        const std::string leaf = name.substr(slash + 1);
        if (leaf == "." || leaf == "..") return failure.Reject("path", "invalid-path");

        // A missing leaf is different from a dangling link. Resolve the
        // latter only if its target exists, never rename over the link.
        struct stat entry;
        exists = ::lstat(name.c_str(), &entry) == 0;
        if (!exists)
        {
            const int saved = errno;
            if (saved != ENOENT) return failure.System("lstat-path", saved);
        }
        if (exists && S_ISLNK(entry.st_mode) &&
            entry.st_uid != 0 && entry.st_uid != ::geteuid())
            return failure.Reject("symlink", "untrusted-owner");
        const std::string dir = name.substr(0, slash + 1);
        if (!XmlDirectory(dir, parent, failure)) return false;
        char resolved[PATH_MAX];
        if (!::realpath(exists ? name.c_str() : dir.c_str(), resolved))
            return failure.System("realpath", errno);
        path = resolved;
        if (!exists) path += (path == "/" ? "" : "/") + leaf;
        directory = path.substr(0, path.rfind('/') + 1);
        if (directory != dir && !XmlDirectory(directory, parent, failure)) return false;
        if (!exists) return true;

        // A rename must not bypass file write restrictions or discard ACLs,
        // labels, hard links or other nonstandard access policy.
        if (::lstat(path.c_str(), &file)) return failure.System("lstat-target", errno);
        if (!S_ISREG(file.st_mode)) return failure.Reject("target", "not-regular");
        if (file.st_nlink != 1) return failure.Reject("target", "link-count");
        if ((ReplacementMode(name) & (07000 | 0111 | 0022)) || (file.st_mode & 0600) != 0600)
            return failure.Mode("target", file.st_mode);
        if (::access(path.c_str(), W_OK)) return failure.System("access-target-W_OK", errno);
        return failure.Attributes("llistxattr-target", ::llistxattr(path.c_str(), NULL, 0));
    }

    bool Unchanged(const std::string &name, XmlFailure &failure) const
    {
        XmlTarget now;
        if (!now.Resolve(name, failure)) return false;
        if (path != now.path || exists != now.exists || (exists && !SameXmlFile(file, now.file)))
            return failure.Reject("target", "identity-mismatch");
        if (!SameXmlFile(parent, now.parent)) return failure.Reject("parent", "identity-mismatch");
        if (exists && (file.st_uid != now.file.st_uid || file.st_gid != now.file.st_gid ||
                       file.st_mode != now.file.st_mode))
            return failure.Reject("target", "metadata-mismatch");
        return true;
    }
};

class XmlPublication
{
public:
    explicit XmlPublication(const std::string &name) : m_Name(name) {}
    XmlPublication(const XmlPublication &) = delete;
    XmlPublication &operator=(const XmlPublication &) = delete;

    ~XmlPublication() { Cleanup(); }

    bool Open()
    {
        if (!m_Target.Resolve(m_Name, failure)) return false;
        failure.phase = "stage";
        m_Temp = m_Target.directory + ".xlxd-status-XXXXXX";
        m_Fd = ::mkostemp(&m_Temp[0], O_CLOEXEC);
        if (m_Fd < 0) return failure.System("mkostemp", errno);
        m_Owned = true;
        if (::fstat(m_Fd, &m_Identity)) return failure.System("fstat-initial", errno);
        m_Identified = true;
        if (!S_ISREG(m_Identity.st_mode) || (m_Identity.st_mode & 077) || m_Identity.st_size)
            return failure.Reject("temporary", "invalid-private-file");
        if (!Matches(failure) ||
            !failure.Attributes("flistxattr-initial", ::flistxattr(m_Fd, NULL, 0))) return false;
        // A restrictive umask may even remove owner write access.
        if ((m_Identity.st_mode & 0600) != 0600 && ::fchmod(m_Fd, 0600))
            return failure.System("fchmod-private", errno);

        output.open(m_Temp.c_str(), std::ios::out | std::ios::app);
        if (!output.is_open()) return failure.Reject("open", "stream-failure");
        if (!Matches(failure)) return false;
        const std::streamoff start = output.tellp();
        if (start < 0) return failure.Reject("tellp-initial", "stream-failure");
        return start == 0 || failure.Reject("temporary", "nonempty-file");
    }

    bool Finish()
    {
        if (!output.good()) return failure.Reject("serialize", "stream-failure");
        output.flush();
        if (!output.good()) return failure.Reject("flush", "stream-failure");
        const std::streamoff length = output.tellp();
        if (length < 0) return failure.Reject("tellp", "stream-failure");
        if (!length) return failure.Reject("tellp", "empty-report");
        output.close();
        if (output.fail()) return failure.Reject("close-stream", "stream-failure");

        const struct stat &owner = m_Target.exists ? m_Target.file : m_Identity;
        const mode_t mode = m_Target.ReplacementMode(m_Name);
        if ((owner.st_uid != m_Identity.st_uid || owner.st_gid != m_Identity.st_gid) &&
            ::fchown(m_Fd, owner.st_uid, owner.st_gid)) return failure.System("fchown", errno);
        if (mode != 0600 && ::fchmod(m_Fd, mode)) return failure.System("fchmod-final", errno);
        struct stat finalInfo;
        if (::fstat(m_Fd, &finalInfo)) return failure.System("fstat-final", errno);
        if (finalInfo.st_size != length || finalInfo.st_uid != owner.st_uid ||
            finalInfo.st_gid != owner.st_gid || (finalInfo.st_mode & 07777) != mode)
            return failure.Reject("temporary", "metadata-mismatch");
        if (!failure.Attributes("flistxattr-final", ::flistxattr(m_Fd, NULL, 0))) return false;

        if (!CloseDescriptor(failure)) return false;
        failure.phase = "revalidate";
        return m_Target.Unchanged(m_Name, failure) && Matches(failure);
    }

    bool Commit()
    {
        failure.phase = "commit";
        if (::rename(m_Temp.c_str(), m_Target.path.c_str())) return failure.System("rename", errno);
        m_Owned = false;
        return true;
    }

    void Cleanup()
    {
        if (!m_Owned) return;
        m_Owned = false;
        cleanup.phase = "cleanup";
        bool streamFailed = false;
        if (output.is_open())
        {
            output.clear(); // Separate close failure from the saved stream error.
            output.close();
            streamFailed = output.fail();
        }
        // Give a possible orphan priority over secondary close errors.
        if (!m_Identified && ::fstat(m_Fd, &m_Identity))
            cleanup.System("fstat-retry", errno);
        else if (Matches(cleanup) && ::unlink(m_Temp.c_str()))
            cleanup.System("unlink", errno);
        if (!cleanup.operation && streamFailed) cleanup.Reject("close-stream", "stream-failure");
        if (m_Fd >= 0) CloseDescriptor(cleanup);
    }

    std::ofstream output;
    XmlFailure failure, cleanup;

private:
    bool CloseDescriptor(XmlFailure &problem)
    {
        const int fd = m_Fd;
        m_Fd = -1; // Never retry a failed close on a potentially reused number.
        if (::close(fd))
        {
            const int saved = errno;
            if (!problem.operation) problem.System("close-descriptor", saved);
            return false;
        }
        return true;
    }

    bool Matches(XmlFailure &problem) const
    {
        struct stat info;
        if (::lstat(m_Temp.c_str(), &info)) return problem.System("lstat-temporary", errno);
        return (info.st_nlink == 1 && SameXmlFile(info, m_Identity)) ||
               problem.Reject("temporary", "identity-mismatch");
    }

    const std::string &m_Name;
    XmlTarget m_Target;
    std::string m_Temp;
    struct stat m_Identity{};
    int m_Fd = -1;
    bool m_Owned = false, m_Identified = false;
};
}

void CReflector::XmlReportThread(CReflector *This)
{
    using Clock = std::chrono::steady_clock;
    const std::chrono::seconds period(XML_UPDATE_PERIOD), gap(1);
    const std::string path = g_Config.GetPath("XML_PATH");
    const bool events = g_Config.IsEchoEnabled() && This->GetStream(g_Config.GetEchoModule());
    std::uint64_t acknowledged = 0;
    bool healthy = true;
    auto deadline = Clock::now();
    auto earliest = deadline;
#ifndef DEBUG_NO_ERROR_ON_XML_OPEN_FAIL
    bool failed = false, cleanupFailed = false;
#endif
    while (!This->IsStopping())
    {
        Clock::time_point start;
        {
            std::unique_lock<std::mutex> lock(This->m_XmlMutex);
            for (;;)
            {
                if (This->IsStopping()) return;
                start = Clock::now();
                const bool pending = events && healthy && This->m_XmlGeneration != acknowledged;
                auto wake = std::max(deadline, earliest);
                // Fold changes near a regular tick into that report.
                if (pending && std::max(start, earliest) + gap <= deadline)
                    wake = earliest;
                if (start >= wake) break;

                // Edges still advance the generation during cooldown, failure
                // and I/O, but only signal a wait they can shorten.
                This->m_XmlWaitingForChange = events && healthy && !pending;
                This->m_XmlWake.wait_until(lock, wake, [&] {
                    return This->IsStopping() || (This->m_XmlWaitingForChange &&
                           This->m_XmlGeneration != acknowledged);
                });
                This->m_XmlWaitingForChange = false;
            }
        }
        if (This->IsStopping()) return;
        std::uint64_t sampled = acknowledged;
        {
            XmlPublication report(path);
            bool committed = false;
            if (report.Open())
            {
                This->WriteXmlFile(report.output, &sampled);
                if (report.Finish() && !This->IsStopping()) committed = report.Commit();
            }
            report.Cleanup();
#ifndef DEBUG_NO_ERROR_ON_XML_OPEN_FAIL
            const bool problem = report.failure.operation || report.cleanup.operation;
            if ((!failed && problem) || (!cleanupFailed && report.cleanup.operation) ||
                (failed && committed && !problem && !This->IsStopping()))
                LogXmlTransition(path, report.failure, report.cleanup);
            failed = problem;
            cleanupFailed = report.cleanup.operation != nullptr;
#endif
            // Leave changes after the snapshot pending, even during rename.
            healthy = committed && !report.cleanup.operation;
            if (healthy) acknowledged = sampled;
        }
        earliest = start + gap;
        // Keep the original grid and cover all ticks elapsed during this attempt.
        const auto finish = Clock::now();
        if (finish >= deadline)
            deadline += period * ((finish - deadline) / period + 1);
    }
}

// constant-time equality of two byte strings: the loop always scans the whole
// configured key, so a wrong guess leaks nothing about how much of it matched
static bool JsonKeyMatches(const uint8 *cand, size_t clen, const std::string &key)
{
    size_t n = key.size();
    uint8 diff = (uint8)((clen == n) ? 0 : 1);
    for ( size_t i = 0; i < n; i++ )
    {
        uint8 c = (i < clen) ? cand[i] : (uint8)0;
        diff |= (uint8)(c ^ (uint8)key[i]);
    }
    return diff == 0;
}

// true if what follows the verb (at offset off) is the key. Trailing whitespace
// and control bytes are ignored; anything longer than the longest allowed key is
// rejected before the compare, which itself never reads past the datagram.
static bool JsonAuthed(const CBuffer &Buffer, size_t off, const std::string &key)
{
    if ( Buffer.size() < off )
    {
        return false;
    }
    const uint8 *cand = Buffer.data() + off;
    size_t clen = Buffer.size() - off;
    while ( (clen > 0) && (cand[clen - 1] <= ' ') )
    {
        clen--;
    }
    return (clen <= (size_t)JSON_APIKEY_MAX) && JsonKeyMatches(cand, clen, key);
}

// seconds on a clock that never steps, so a change of system time can neither
// drop a session early nor keep one alive
static long long JsonNow(void)
{
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

// at most one "rejected" log line per this many seconds, however many arrive
#define JSON_REJECT_LOG_PERIOD  60

void CReflector::JsonReportThread(CReflector *This)
{
    CUdpSocket  Socket;
    CBuffer     Buffer;
    CIp         Ip;             // source of the datagram just received
    CIp         ClientIp;       // the authenticated subscriber; updates go only here
    bool        bOn;
    long long   LastSeen = 0;   // when the subscriber was last heard from
    long long   LastRejectLog = JsonNow() - JSON_REJECT_LOG_PERIOD;
    unsigned long nRejectsUnlogged = 0;

    // init variable
    bOn = false;

    // the key a monitor must present; fixed for the life of the thread, and
    // never empty here because Start() only launches this thread when it is set
    const std::string apikey = g_Config.GetJsonApiKey();

    // create listening socket, bound to the configured IP (loopback by default)
    CIp BindIp(g_Config.GetJsonBindIp());
    if ( Socket.Open(g_Config.GetPort("JSON_PORT"), BindIp) )
    {
        // and loop
        while ( !This->IsStopping() )
        {
            // any command ?
            if ( Socket.Receive(&Buffer, &Ip, 50) != -1 )
            {
                // Verbs, all authenticated: "hello <key>" subscribes and dumps
                // the tables, "ping <key>" is the keepalive that refreshes the
                // session without re-dumping, "bye <key>" ends it. A wrong or missing
                // key gets no reply at all, so the feed cannot be fuzzed for it.
                if ( (Buffer.size() >= 6) && (Buffer.Compare((uint8 *)"hello ", 6) == 0) )
                {
                    if ( JsonAuthed(Buffer, 6, apikey) )
                    {
                        std::cout << "Monitor socket connected with " << Ip << std::endl;

                        // bind the session to this client; updates go only here
                        ClientIp = Ip;
                        bOn = true;
                        LastSeen = JsonNow();

                        // announce ourselves
                        This->SendJsonReflectorObject(Socket, ClientIp);

                        // dump tables
                        This->SendJsonNodesObject(Socket, ClientIp);
                        This->SendJsonStationsObject(Socket, ClientIp);
                    }
                    else
                    {
                        // silent on the wire; logged locally without the attempt,
                        // and rate limited so a flood cannot fill the log
                        if ( (JsonNow() - LastRejectLog) >= JSON_REJECT_LOG_PERIOD )
                        {
                            std::cout << "Monitor socket rejected (bad key) from " << Ip;
                            if ( nRejectsUnlogged > 0 )
                            {
                                std::cout << ", and " << nRejectsUnlogged << " more since the last report";
                            }
                            std::cout << std::endl;
                            LastRejectLog = JsonNow();
                            nRejectsUnlogged = 0;
                        }
                        else
                        {
                            nRejectsUnlogged++;
                        }
                    }
                }
                else if ( (Buffer.size() >= 5) && (Buffer.Compare((uint8 *)"ping ", 5) == 0) )
                {
                    // keepalive: only the active subscriber, from the same
                    // address, with the right key, may refresh its session
                    if ( bOn && (Ip == ClientIp) && JsonAuthed(Buffer, 5, apikey) )
                    {
                        LastSeen = JsonNow();
                    }
                }
                else if ( (Buffer.size() >= 4) && (Buffer.Compare((uint8 *)"bye ", 4) == 0) )
                {
                    // only the active subscriber, from the same address,
                    // with the right key, can end its session
                    if ( bOn && (Ip == ClientIp) && JsonAuthed(Buffer, 4, apikey) )
                    {
                        std::cout << "Monitor socket disconnected" << std::endl;
                        bOn = false;
                    }
                }
            }

            // drop a subscriber that has gone quiet; it must re-send "hello"
            if ( bOn && ((JsonNow() - LastSeen) >= JSON_SESSION_TIMEOUT) )
            {
                std::cout << "Monitor socket timed out" << std::endl;
                bOn = false;
            }

            // any notifications ?
            CNotification notification;
            This->m_Notifications.Lock();
            if ( !This->m_Notifications.empty() )
            {
                // get the packet
                notification = This->m_Notifications.front();
                This->m_Notifications.pop();
            }
            This->m_Notifications.Unlock();

            // handle it
            if ( bOn )
            {
                switch ( notification.GetId() )
                {
                    case NOTIFICATION_CLIENTS:
                    case NOTIFICATION_PEERS:
                        //std::cout << "Monitor updating nodes table" << std::endl;
                        This->SendJsonNodesObject(Socket, ClientIp);
                        break;
                    case NOTIFICATION_USERS:
                        //std::cout << "Monitor updating stations table" << std::endl;
                        This->SendJsonStationsObject(Socket, ClientIp);
                        break;
                    case NOTIFICATION_STREAM_OPEN:
                        //std::cout << "Monitor notify station " << notification.GetCallsign() << "going ON air" << std::endl;
                        This->SendJsonStationsObject(Socket, ClientIp);
                        This->SendJsonOnairObject(Socket, ClientIp, notification.GetCallsign());
                        break;
                    case NOTIFICATION_STREAM_CLOSE:
                        //std::cout << "Monitor notify station " << notification.GetCallsign() << "going OFF air" << std::endl;
                        This->SendJsonOffairObject(Socket, ClientIp, notification.GetCallsign());
                        break;
                   case NOTIFICATION_NONE:
                    default:
                        // nothing to do: the receive above already waits when
                        // idle, and not sleeping here keeps a burst of junk
                        // from delaying the subscriber's keepalive
                        break;
                }
            }
        }
    }
    else
    {
        std::cout << "Error creating monitor socket on " << g_Config.GetJsonBindIp()
                  << ":" << g_Config.GetPort("JSON_PORT") << std::endl;
    }

    // the feed is not being served any more, so stop queueing notifications
    // for it; this also covers the socket failing to open
    This->m_bJsonRunning = false;
}

////////////////////////////////////////////////////////////////////////////////////////
// notifications

// Queued only while the JSON thread is there to drain them, and never past
// JSON_NOTIFY_QUEUE_MAX: a monitor that misses one catches up on the next.
#define JSON_NOTIFY_QUEUE_MAX   1000

void CReflector::PushNotification(const CNotification &notification)
{
    if ( !m_bJsonRunning )
    {
        return;
    }
    m_Notifications.Lock();
    if ( m_Notifications.size() < JSON_NOTIFY_QUEUE_MAX )
    {
        m_Notifications.push(notification);
    }
    m_Notifications.Unlock();
}

void CReflector::OnPeersChanged(void)
{
    CNotification notification(NOTIFICATION_PEERS);
    
    PushNotification(notification);
}

void CReflector::OnClientsChanged(void)
{
    CNotification notification(NOTIFICATION_CLIENTS);

    PushNotification(notification);
}

void CReflector::OnUsersChanged(void)
{
    CNotification notification(NOTIFICATION_USERS);

    PushNotification(notification);
}

void CReflector::OnStreamOpen(const CCallsign &callsign)
{
    CNotification notification(NOTIFICATION_STREAM_OPEN, callsign);

    PushNotification(notification);
}

void CReflector::OnStreamClose(const CCallsign &callsign)
{
    CNotification notification(NOTIFICATION_STREAM_CLOSE, callsign);

    PushNotification(notification);
}

////////////////////////////////////////////////////////////////////////////////////////
// modules & queues

int CReflector::GetModuleIndex(char module) const
{
    int i = (int)module - (int)'A';
    if ( (i < 0) || (i >= NB_OF_MODULES) )
    {
        i = -1;
    }
    return i;
}

CPacketStream *CReflector::GetStream(char module)
{
    CPacketStream *stream = NULL;
    int i = GetModuleIndex(module);
    if ( i >= 0 )
    {
        stream = &(m_Streams[i]);
    }
    return stream;
}

// Walk the (already-locked) Clients list and assemble the set of
// codecs that any client on this module would consume. AMBE+ and
// AMBE+2 are unconditionally included — they are operator-mandated
// "core" codecs (D-Star and DMR/YSF/NXDN families respectively),
// and OpenStream's gap-fill logic relies on them always being
// present in the needed set so any source that doesn't provide
// them triggers a local transcode. Codec2 and IMBE are added
// on demand based on which client protocols are actually present.
// Mid-stream client joins are explicitly out of scope per the
// operator's policy — a client joining after stream-open hears
// silence on a needed-but-not-decided codec until the next TX.
uint32 CReflector::GetNeededCodecsOnModule(char module) const
{
    uint32 needed = (1U << CODEC_AMBEPLUS) | (1U << CODEC_AMBE2PLUS);

    for ( int i = 0; i < m_Clients.GetSize(); i++ )
    {
        // const_cast is the lesser evil here: CClients::GetClient is
        // not const-qualified (pre-existing API limitation), but we
        // only read from the returned client and we already hold the
        // Clients lock (caller contract). If GetClient gains a const
        // overload later, drop this cast.
        const CClient *cl = const_cast<CClients &>(m_Clients).GetClient(i);
        if ( cl == NULL )
            continue;
        if ( cl->GetReflectorModule() != module )
            continue;
        switch ( cl->GetProtocol() )
        {
            case PROTOCOL_M17:
                needed |= (1U << CODEC_CODEC2);
                break;
            case PROTOCOL_P25:
                needed |= (1U << CODEC_IMBE);
                break;
            default:
                // D-Star (DEXTRA/DPLUS/DCS/G3), DMR (MMDVM/PLUS),
                // YSF, NXDN, XLX, IMRS — covered by the always-on
                // AMBE+/AMBE+2 baseline.
                break;
        }
    }
    return needed;
}

void CReflector::ReleaseStreamOwner(CClient *client)
{
    // Null out the owner pointer on any stream owned by this client.
    // Must be called BEFORE deleting the client object to prevent
    // dangling pointer dereference in CloseStream/RouterThread.
    // Caller must hold the Clients lock.
    for ( int i = 0; i < m_Streams.size(); i++ )
    {
        m_Streams[i].Lock();
        if ( m_Streams[i].GetOwnerClient() == client )
        {
            client->NotAMaster();
            m_Streams[i].SetOwnerClient(NULL);
        }
        m_Streams[i].Unlock();
    }
}

bool CReflector::IsStreamOpen(const CDvHeaderPacket *DvHeader)
{
    bool open = false;
    for ( int i = 0; (i < m_Streams.size()) && !open; i++  )
    {
        open =  ( (m_Streams[i].GetStreamId() == DvHeader->GetStreamId()) &&
                  (m_Streams[i].IsOpen()));
    }
    return open;
}

char CReflector::GetStreamModule(CPacketStream *stream)
{
    char module = ' ';
    for ( int i = 0; (i < m_Streams.size()) && (module == ' '); i++ )
    {
        if ( &(m_Streams[i]) == stream )
        {
            module = GetModuleLetter(i);
        }
    }
    return module;
}

////////////////////////////////////////////////////////////////////////////////////////
// xml helpers

namespace
{
template<typename Collection>
class XmlCollectionLock
{
public:
    explicit XmlCollectionLock(Collection &list) : m_List(list) { m_List.Lock(); }
    ~XmlCollectionLock() { m_List.Unlock(); }
    XmlCollectionLock(const XmlCollectionLock &) = delete;
    XmlCollectionLock &operator=(const XmlCollectionLock &) = delete;

private:
    Collection &m_List;
};

// Allocate one section outside the lock. A growing list can force a fresh
// sizing pass, but must never cause allocation under lock or a partial report.
template<typename Row, typename Collection, typename Select>
bool WriteXmlRows(std::ofstream &out, Collection &list, Select select)
{
    for (int attempt = 0; attempt < 3 && out.good(); ++attempt)
    {
        int capacity;
        {
            XmlCollectionLock<Collection> lock(list);
            capacity = list.GetSize();
        }
        if (capacity == 0) return true;
        std::vector<Row> rows;
        if (capacity < 0 || static_cast<size_t>(capacity) > rows.max_size()) break;
        try
        {
            rows.resize(capacity);
        }
        catch (const std::bad_alloc &)
        {
            break;
        }

        int used = 0;
        bool valid = true;
        {
            XmlCollectionLock<Collection> lock(list);
            const int count = list.GetSize();
            if (count < 0) break;
            if (count > capacity) continue;
            for (int i = 0; i < count; ++i)
            {
                auto *item = select(i);
                if (item && !item->CaptureXml(rows[used++]))
                {
                    valid = false;
                    break;
                }
            }
        }
        if (!valid) break;
        for (int i = 0; i < used && out.good(); ++i)
            rows[i].WriteXml(out);
        return out.good();
    }
    out.setstate(std::ios::failbit);
    return false;
}
}

void CReflector::WriteXmlFile(std::ofstream &xmlFile, std::uint64_t *sampled)
{
    // write header
    xmlFile << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>" << std::endl;
    
    // Legacy readers and CallingHome use the numeric version.
    xmlFile << "<Version>" XLXD_VERSION_TEXT "</Version>\n"
               "<ReleaseVersion>" XLXD_RELEASE_VERSION "</ReleaseVersion>" << std::endl;
    
    const CCallsignText callsign = m_Callsign.GetText();
    const char *name = callsign.c_str();

    xmlFile << "<" << name << "linked peers>\n";
    if (!WriteXmlRows<CXmlPeer>(xmlFile, m_Peers,
            [this](int i) { return m_Peers.GetPeer(i); })) return;
    xmlFile << "</" << name << "linked peers>\n";

    xmlFile << "<" << name << "linked nodes>\n";
    if (!WriteXmlRows<CXmlNode>(xmlFile, m_Clients, [this](int i) {
        CClient *client = m_Clients.GetClient(i);
        return client->IsNode() ? client : nullptr;
    })) return;
    xmlFile << "</" << name << "linked nodes>\n";

    xmlFile << "<" << name << "heard users>\n";
    if (!WriteXmlRows<CXmlStation>(xmlFile, m_Users,
            [this](int i) { return m_Users.GetUser(i); })) return;
    xmlFile << "</" << name << "heard users>\n";

    if (!g_Config.IsEchoEnabled()) return;
    const char module = g_Config.GetEchoModule();
    CPacketStream *stream = GetStream(module);
    if (!stream) return;

    // Mirror Open() under the stream lock, including the reservation held after RX closes.
    stream->Lock();
    const bool available = !stream->IsEchoReserved() && !stream->IsOpen();
    const int protocol = stream->GetEchoProtocol();
    if (sampled)
    {
        std::lock_guard<std::mutex> lock(m_XmlMutex);
        *sampled = m_XmlGeneration;
    }
    stream->Unlock();

    if (IsStopping()) return;
    xmlFile << "<Echo>\n\t<Module>" << module << "</Module>\n"
            << "\t<Status>" << (available ? "AVAILABLE" : "BUSY") << "</Status>\n";
    switch (protocol)
    {
    case PROTOCOL_DCS:    xmlFile << "\t<Protocol>DCS</Protocol>\n"; break;
    case PROTOCOL_DEXTRA: xmlFile << "\t<Protocol>DExtra</Protocol>\n"; break;
    case PROTOCOL_DPLUS:  xmlFile << "\t<Protocol>DPlus</Protocol>\n"; break;
    }
    xmlFile << "</Echo>" << std::endl;
}

////////////////////////////////////////////////////////////////////////////////////////
// json helpers

// JSON is built into fixed buffers: an entry that would not fit, with room left for the closing "]}", is left
// out rather than written past the end, and the commas follow what was actually written
#define JSON_NBMAX_NODES	250
#define JSON_ENTRY_MAX		256

static bool JsonAppend(char *Buffer, size_t size, size_t &len, const char *s)
{
    size_t n = ::strlen(s);
    if ( len + n + 3 > size )
    {
        return false;
    }
    ::memcpy(Buffer + len, s, n + 1);
    len += n;
    return true;
}

static void JsonClose(char *Buffer, size_t len)
{
    ::memcpy(Buffer + len, "]}", 3);
}

void CReflector::SendJsonReflectorObject(CUdpSocket &Socket, CIp &Ip)
{
	char Buffer[1024];
 	char cs[CALLSIGN_LEN+1];
 	char mod[8] = "\"A\"";
    size_t len;

 	// get reflector callsign
    m_Callsign.GetCallsign((uint8 *)cs);
    cs[CALLSIGN_LEN] = 0;
    CCallsign::JsonSafe(cs);

	// build string
	::snprintf(Buffer, sizeof(Buffer), "{\"reflector\":\"%s\",\"modules\":[", cs);
    len = ::strlen(Buffer);
    for ( int i = 0; i < NB_OF_MODULES; i++ )
    {
        if ( ((i > 0) && !JsonAppend(Buffer, sizeof(Buffer), len, ",")) ||
             !JsonAppend(Buffer, sizeof(Buffer), len, mod) )
        {
            break;
        }
    	mod[1]++;
    }
    JsonClose(Buffer, len);

    // and send
    Socket.Send(Buffer, Ip);
}

// one table's entries, as many as fit
template <class LIST, class ITEM>
static void JsonAppendEntries(char *Buffer, size_t size, size_t &len, LIST *list, ITEM *(LIST::*get)(int), int max)
{
    char entry[JSON_ENTRY_MAX];
    int written = 0;

    for ( int i = 0; (i < list->GetSize()) && (written < max); i++ )
    {
        (list->*get)(i)->GetJsonObject(entry, sizeof(entry));
        if ( entry[0] == 0 )
        {
            continue;
        }
        size_t mark = len;
        if ( ((written > 0) && !JsonAppend(Buffer, size, len, ",")) || !JsonAppend(Buffer, size, len, entry) )
        {
            len = mark;
            Buffer[len] = 0;
            break;
        }
        written++;
    }
}

void CReflector::SendJsonNodesObject(CUdpSocket &Socket, CIp &Ip)
{
	char Buffer[12+(JSON_NBMAX_NODES*96)];
    size_t len;

    // nodes object table
    ::snprintf(Buffer, sizeof(Buffer), "{\"nodes\":[");
    len = ::strlen(Buffer);
    // lock
    CClients *clients = GetClients();
    // iterate on clients
    JsonAppendEntries(Buffer, sizeof(Buffer), len, clients, &CClients::GetClient, JSON_NBMAX_NODES);
    // unlock
    ReleaseClients();
    JsonClose(Buffer, len);

    // and send
    //std::cout << Buffer << std::endl;
    Socket.Send(Buffer, Ip);
}

void CReflector::SendJsonStationsObject(CUdpSocket &Socket, CIp &Ip)
{
	char Buffer[15+(LASTHEARD_USERS_MAX_SIZE*100)];
    size_t len;

    // stations object table
    ::snprintf(Buffer, sizeof(Buffer), "{\"stations\":[");
    len = ::strlen(Buffer);

    // lock
    CUsers *users = GetUsers();
    // iterate on users
    JsonAppendEntries(Buffer, sizeof(Buffer), len, users, &CUsers::GetUser, LASTHEARD_USERS_MAX_SIZE);
    // unlock
    ReleaseUsers();

    JsonClose(Buffer, len);

    // and send
    //std::cout << Buffer << std::endl;
    Socket.Send(Buffer, Ip);
}

void CReflector::SendJsonOnairObject(CUdpSocket &Socket, CIp &Ip, const CCallsign &Callsign)
{
    char Buffer[128];
    char sz[CALLSIGN_LEN+1];

    // onair object
    Callsign.GetCallsignString(sz);
    CCallsign::JsonSafe(sz);
    ::snprintf(Buffer, sizeof(Buffer), "{\"onair\":\"%s\"}", sz);

    // and send
    //std::cout << Buffer << std::endl;
    Socket.Send(Buffer, Ip);
}

void CReflector::SendJsonOffairObject(CUdpSocket &Socket, CIp &Ip, const CCallsign &Callsign)
{
    char Buffer[128];
    char sz[CALLSIGN_LEN+1];

    // offair object
    Callsign.GetCallsignString(sz);
    CCallsign::JsonSafe(sz);
    ::snprintf(Buffer, sizeof(Buffer), "{\"offair\":\"%s\"}", sz);

    // and send
    //std::cout << Buffer << std::endl;
    Socket.Send(Buffer, Ip);
}

////////////////////////////////////////////////////////////////////////////////////////
// MAC address helpers

#ifdef __linux__
#include <netpacket/packet.h>
bool CReflector::UpdateListenMac(void)
{
    struct ifaddrs *ifap, *ifaptr;
    char host[NI_MAXHOST];
    const char *ifname = NULL;
    bool found = false;
    
    // read the interface list once, both searches use the same list
    if ( getifaddrs(&ifap) == 0 )
    {
        // iterate through all our AF_INET interface to find the one
        // of our listening ip
        for ( ifaptr = ifap; (ifaptr != NULL) && (ifname == NULL); ifaptr = (ifaptr)->ifa_next )
        {
            // is it an AF_INET?
            if ( ifaptr->ifa_addr && ifaptr->ifa_addr->sa_family == AF_INET )
            {
                // get the IP
                if ( getnameinfo(ifaptr->ifa_addr,
                        sizeof(struct sockaddr_in),
                        host, NI_MAXHOST,
                        NULL, 0, NI_NUMERICHOST) == 0 )
                {
                    if ( CIp(host) == m_Ip )
                    {
                        // yes, found it. The name belongs to the list
                        ifname = ifaptr->ifa_name;
                    }
                }
            }
           
        }
        
        // if listening interface name found, iterate again
        // to find the corresponding AF_PACKET interface
        for ( ifaptr = ifap; (ifaptr != NULL) && (ifname != NULL) && !found; ifaptr = (ifaptr)->ifa_next )
        {
            // an entry can have no address, for example without a hardware address
            if ( ifaptr->ifa_addr && (ifaptr->ifa_addr->sa_family == AF_PACKET) && !strcmp((ifaptr)->ifa_name, ifname) )
            {
                found = true;
                struct sockaddr_ll *s = (struct sockaddr_ll *)(ifaptr->ifa_addr);
                for ( int i = 0; i < 6; i++ )
                {
                    m_Mac[i] = s->sll_addr[i];
                }
            }
        }
        freeifaddrs(ifap);
    }
    
    // done
    return found;
}
#endif

#if defined(__APPLE__)  && defined(__MACH__)
#include <net/if_dl.h>
bool CReflector::UpdateListenMac(void)
{
    struct ifaddrs *ifaddr;
    int  s;
    char host[NI_MAXHOST];
    char *ifname = NULL;
    bool found = false;
    bool ok = false;

    if ( getifaddrs(&ifaddr) != -1)
    {
        // Walk through linked list, maintaining head pointer so we can free list later.
        // until finding our listening AF_INET interface
        for (struct ifaddrs *ifa = ifaddr; (ifa != NULL) && !found; ifa = ifa->ifa_next)
        {
            if (ifa->ifa_addr == NULL)
                continue;

            // is it an AF_INET?
            if (ifa->ifa_addr->sa_family == AF_INET)
            {
                // get IP
                s = getnameinfo(ifa->ifa_addr,
                        sizeof(struct sockaddr_in),
                        host, NI_MAXHOST,
                        NULL, 0, NI_NUMERICHOST);
                if (s != 0)
                {
                   // the next interface can still be ours, and the list must be freed
                   continue;
                }
                // is it our listening ip ?
                if ( CIp(host) == m_Ip )
                {
                    // yes, found it
                    found = true;
                    ifname = new char[strlen(ifa->ifa_name)+1];
                    strcpy(ifname, ifa->ifa_name);
                }
            }
        }
        freeifaddrs(ifaddr);

        // found our interface ?
        if ( found )
        {
            // yes
            //std::cout << ifname << " : " << host << std::endl;
            
            // Walk again through linked list
            // until finding our listening AF_LINK interface
            if ( getifaddrs(&ifaddr) != -1 )
            {
                found = false;
                for (struct ifaddrs *ifa = ifaddr; (ifa != NULL) && !found; ifa = ifa->ifa_next)
                {
                    if (ifa->ifa_addr == NULL)
                        continue;
                    
                    if ( !strcmp(ifa->ifa_name, ifname) && (ifa->ifa_addr->sa_family == AF_LINK))
                    {
                        ::memcpy((void *)m_Mac, (void *)LLADDR((struct sockaddr_dl *)(ifa)->ifa_addr), sizeof(m_Mac));
                        ok = true;
                        found = true;
                    }
                }
                freeifaddrs(ifaddr);
            }
        }

        delete [] ifname;
    }
    return ok;
}
#endif
