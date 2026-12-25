//
//  cm17protocol.cpp
//  xlxd
//
//  Created by Jean-Luc Deltombe (LX3JL) on 28/11/2025.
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
#include "cconfig.h"
#include <algorithm>
#include <string.h>
#include "cm17client.h"
#include "cm17protocol.h"
#include "creflector.h"
#include "cgatekeeper.h"
#include "ccrc.h"

// Codec2 3200bps silence (encoded from 160 zero PCM samples)
static const uint8 M17_CODEC2_SILENCE[8] = { 0xC0, 0x00, 0x6A, 0x43, 0x9C, 0xE4, 0x21, 0x08 };

// The M17 broadcast address 0xFFFFFFFFFFFF (valid only as a destination) is
// decoded as "ALL" carrying this suffix. Base-40 decoding never sets a suffix,
// so an ordinary base-40 "ALL" stays distinct and is re-encoded as text.
// The suffix is not part of the 8-byte D-Star UR field, so other protocols
// and native XLX interlinks keep seeing plain "ALL".
static const char M17_BROADCAST_MARK = '@';

static bool IsM17Broadcast(const CCallsign &Callsign)
{
    uint8 suffix[CALLSUFFIX_LEN];
    char cs[CALLSIGN_LEN + 1] = { 0 };
    Callsign.GetSuffix(suffix);
    Callsign.GetCallsignString(cs);
    return (suffix[0] == M17_BROADCAST_MARK) && (::strcmp(cs, "ALL") == 0);
}

// Note: Software transcoding removed - M17 <-> AMBE transcoding will be
// handled by ambed when Codec2 support is added there

////////////////////////////////////////////////////////////////////////////////////////
// operation

bool CM17Protocol::Init(void)
{
    bool ok;

    // base class
    ok = CProtocol::Init();

    // create our socket
    ok &= m_Socket.Open(g_Config.GetPort("M17_PORT"));

    // update time
    m_LastKeepaliveTime.Now();

    // done
    return ok;
}

void CM17Protocol::Close(void)
{
    // notify all connected M17 clients that the reflector is shutting down
    // so they disconnect immediately rather than waiting for keepalive timeout
    CClients *clients = g_Reflector.GetClients();
    try
    {
        int index = -1;
        CClient *client = NULL;
        while ( (client = clients->FindNextClient(PROTOCOL_M17, &index)) != NULL )
        {
            CBuffer disconnect;
            EncodeDisconnectPacket(&disconnect, client->GetReflectorModule());
            m_Socket.Send(disconnect, client->GetIp());
        }
    }
    catch (...)
    {
        // Notification failure alone cannot justify failed-start process
        // loss. Always settle the worker before returning from Close.
        g_Reflector.ReleaseClients();
        std::cerr << "M17 disconnect notification incomplete" << std::endl;
        CProtocol::Close();
        return;
    }
    g_Reflector.ReleaseClients();

    // base class stops the thread
    CProtocol::Close();
}

////////////////////////////////////////////////////////////////////////////////////////
// task

void CM17Protocol::RxTask(void)
{
    CBuffer             Buffer;
    CIp                 Ip;
    CCallsign           Callsign;
    char                Module;
    bool                ListenOnly;
    CDvHeaderPacket     *Header;
    CDvFramePacket      *Frame;
    CDvLastFramePacket  *LastFrame;

    // handle incoming packets
    if ( m_Socket.Receive(&Buffer, &Ip, 20) != -1 )
    {
        // crack the packet
        // Check order: last frame (EOT) first, then header (seq 0), then regular frame (seq > 0)
        if ( IsValidDvLastFramePacket(Buffer, &LastFrame) )
        {
            // check if this is from a listen-only client
            CClients *clients = g_Reflector.GetClients();
            CClient *client = clients->FindClient(Ip, PROTOCOL_M17);
            if ( client != NULL )
            {
                CM17Client *m17client = dynamic_cast<CM17Client *>(client);
                if ( m17client != NULL && m17client->IsListenOnly() )
                {
                    // listen-only clients cannot transmit
                    g_Reflector.ReleaseClients();
                    delete LastFrame;
                    return;
                }
            }
            g_Reflector.ReleaseClients();

            // M17 last frame also contains TWO codec2 frames
            // Process first codec2 frame as regular frame, then second as last frame
            uint8 codec2_frame1[8];
            uint8 codec2_frame2[8];
            ::memcpy(codec2_frame1, Buffer.data() + 36, 8);
            ::memcpy(codec2_frame2, Buffer.data() + 36 + 8, 8);

            uint16 streamId = LastFrame->GetStreamId();

            // Some M17 clients send the EOT with a byte-swapped stream ID.
            // If the stream ID doesn't match an active stream, try swapped.
            if ( !GetStream(streamId, &Ip) )
            {
                uint16 swappedId = (uint16)(((streamId >> 8) & 0xFF) | ((streamId & 0xFF) << 8));
                if ( GetStream(swappedId, &Ip) )
                {
                    streamId = swappedId;
                }
            }

            // Signed stream: the final frame carries signature bytes, not
            // voice. Send silence instead (the signature frames before it
            // were dropped).
            if ( IsSignatureFrame(Buffer) )
            {
                ::memcpy(codec2_frame1, M17_CODEC2_SILENCE, 8);
                ::memcpy(codec2_frame2, M17_CODEC2_SILENCE, 8);

                CCallsign csSource;
                DecodeCallsign(Buffer.data() + 12, &csSource);
                char sid[8];
                ::snprintf(sid, sizeof(sid), "0x%04X", streamId);
                std::cout << "M17 stream " << sid << " from " << csSource
                          << ": signature stripped" << std::endl;
            }

            // Create regular frame for first codec2 frame. Packet IDs are
            // left undefined (0xFF): the packet stream numbers every frame
            // from its own counter, so D-Star frame numbering (mod 21)
            // stays continuous whatever the M17 frame number does.
            CDvFramePacket *Frame1 = new CDvFramePacket(codec2_frame1, streamId, 0xFF);

            // Update last frame with second codec2 frame
            delete LastFrame;
            LastFrame = new CDvLastFramePacket(codec2_frame2, streamId, 0xFF);

            // Process first frame as regular, then last frame closes stream
            OnDvFramePacketIn(Frame1, &Ip);
            OnDvLastFramePacketIn(LastFrame, &Ip);
        }
        else if ( IsValidDvHeaderPacket(Buffer, &Header) )
        {
            // check if this is from a listen-only client
            CClients *clients = g_Reflector.GetClients();
            CClient *client = clients->FindClient(Ip, PROTOCOL_M17);
            if ( client != NULL )
            {
                CM17Client *m17client = dynamic_cast<CM17Client *>(client);
                if ( m17client != NULL && m17client->IsListenOnly() )
                {
                    // listen-only clients cannot transmit
                    g_Reflector.ReleaseClients();
                    delete Header;
                    return;
                }
            }
            g_Reflector.ReleaseClients();

            // callsign muted?
            if ( g_GateKeeper.MayTransmit(Header->GetMyCallsign(), Ip, PROTOCOL_M17) )
            {
                // This packet also carries the first two codec2 frames.
                // Pass them on once, when it opened the stream or was
                // accepted for late entry. Other copies carry no new voice.
                const uint16 streamId = Header->GetStreamId();
                if ( OnDvHeaderPacketIn(Header, Ip) &&
                     !IsRepeatedFirstPair(streamId, Ip, Buffer.data() + 36) )
                {
                    OnDvFramePacketIn(new CDvFramePacket(Buffer.data() + 36, streamId, 0xFF), &Ip);
                    OnDvFramePacketIn(new CDvFramePacket(Buffer.data() + 36 + 8, streamId, 0xFF), &Ip);
                }
            }
            else
            {
                delete Header;
            }
        }
        else if ( IsSignatureFrame(Buffer) )
        {
            // signed stream: drop the frames carrying the signature, xlxd
            // re-encodes the stream so the signature can't be passed on
        }
        else if ( IsValidDvFramePacket(Buffer, &Frame) )
        {
            // check if this is from a listen-only client
            CClients *clients = g_Reflector.GetClients();
            CClient *client = clients->FindClient(Ip, PROTOCOL_M17);
            if ( client != NULL )
            {
                CM17Client *m17client = dynamic_cast<CM17Client *>(client);
                if ( m17client != NULL && m17client->IsListenOnly() )
                {
                    // listen-only clients cannot transmit
                    g_Reflector.ReleaseClients();
                    delete Frame;
                    return;
                }
            }
            g_Reflector.ReleaseClients();

            // M17 packets contain TWO codec2 frames (40ms total, 16 bytes)
            // We need to create a second frame packet for the second codec2 frame
            // The first 8 bytes are already in Frame, extract second 8 bytes
            uint8 codec2_frame2[8];
            ::memcpy(codec2_frame2, Buffer.data() + 36 + 8, 8);  // second codec2 frame

            // Rebuild both frames with packet IDs left undefined (0xFF):
            // the packet stream numbers every frame from its own counter,
            // so D-Star frame numbering (mod 21) stays continuous whatever
            // the M17 frame number does.
            uint16 streamId = Frame->GetStreamId();
            CDvFramePacket *Frame2 = new CDvFramePacket(codec2_frame2, streamId, 0xFF);

            uint8 codec2_frame1[8];
            ::memcpy(codec2_frame1, Buffer.data() + 36, 8);  // first codec2 frame
            delete Frame;
            Frame = new CDvFramePacket(codec2_frame1, streamId, 0xFF);

            // Process both frames
            OnDvFramePacketIn(Frame, &Ip);
            OnDvFramePacketIn(Frame2, &Ip);
        }
        else if ( IsValidConnectPacket(Buffer, &Callsign, &Module, &ListenOnly) )
        {
            std::cout << "M17 connect packet from " << Callsign << " at " << Ip << " for module " << Module
                      << (ListenOnly ? " (listen-only)" : "") << std::endl;

            // callsign authorized?
            if ( g_GateKeeper.MayLink(Callsign, Ip, PROTOCOL_M17) )
            {
                // add client if needed
                CClients *clients = g_Reflector.GetClients();
                CClient *client = clients->FindClient(Callsign, Ip, PROTOCOL_M17);
                char leftModule = ' ';
                uint32_t sendEpoch = 0;

                // client already connected?
                if ( client == NULL )
                {
                    std::cout << "M17 login from " << Callsign << " at " << Ip
                              << (ListenOnly ? " as listen-only" : "") << std::endl;

                    // create the client and link to module
                    CM17Client *newclient = new CM17Client(Callsign, Ip, Module, ListenOnly);

                    // append
                    clients->AddClient(newclient);
                    OnMembershipChanged();
                }
                else
                {
                    // update module and listen-only status
                    if ( client->GetReflectorModule() != Module )
                    {
                        leftModule = client->GetReflectorModule();
                        client->SetReflectorModule(Module);
                        OnMembershipChanged();
                        sendEpoch = ModuleSendEpoch(leftModule);    // Clients still held
                    }
                    CM17Client *m17client = dynamic_cast<CM17Client *>(client);
                    if ( m17client != NULL )
                    {
                        m17client->SetListenOnly(ListenOnly);
                    }
                    client->Alive();
                }

                g_Reflector.ReleaseClients();

                // let a send already in progress on the module just left
                // finish, so that none follows the acknowledgement
                WaitForModuleSend(leftModule, sendEpoch);

                // acknowledge
                EncodeConnectAckPacket(&Buffer);
                m_Socket.Send(Buffer, Ip);
            }
            else
            {
                // deny
                EncodeConnectNackPacket(&Buffer);
                m_Socket.Send(Buffer, Ip);
            }
        }
        else if ( IsValidDisconnectPacket(Buffer, &Callsign) )
        {
            std::cout << "M17 disconnect packet from " << Callsign << " at " << Ip << std::endl;

            // find client & remove it
            CClients *clients = g_Reflector.GetClients();
            CClient *client = clients->FindClient(Ip, PROTOCOL_M17);
            if ( client != NULL )
            {
                clients->RemoveClient(client);
                OnMembershipChanged();
                g_Reflector.ReleaseClients();

                // acknowledge disconnection only for known clients
                EncodeDisconnectedPacket(&Buffer);
                m_Socket.Send(Buffer, Ip);
            }
            else
            {
                g_Reflector.ReleaseClients();
                // don't ACK disconnects from unknown IPs — avoids revealing server to probers
            }
        }
        else if ( IsValidKeepAlivePacket(Buffer, &Callsign) )
        {
            // find all clients with that callsign & ip and keep them alive
            CClients *clients = g_Reflector.GetClients();
            int index = -1;
            CClient *client = NULL;
            while ( (client = clients->FindNextClient(Callsign, Ip, PROTOCOL_M17, &index)) != NULL )
            {
                client->Alive();
            }
            g_Reflector.ReleaseClients();
        }
        else if ( IsStreamPacket(Buffer) && !IsSupportedVoiceType(GetStreamType(Buffer)) )
        {
            LogUnsupportedStream(Buffer, Ip);
        }
    }

    // handle end of streaming timeout
    CheckStreamsTimeout();

}

////////////////////////////////////////////////////////////////////////////////////////
// TX task — runs on separate thread, never blocked by CloseStream

void CM17Protocol::TxTask(void)
{
    // wait for queue notification or 20ms timeout
    {
        std::unique_lock<std::mutex> lk(m_QueueCondMutex);
        m_QueueCondVar.wait_for(lk, std::chrono::milliseconds(20));
    }

    // IMPORTANT: HandleQueue MUST run before CheckForMissedEOT.
    // HandleQueue processes the real last frame and clears m_bStreamActive.
    // If the order were reversed, CheckForMissedEOT would see a stale
    // m_bStreamActive flag and fire a spurious synthetic EOT on every
    // normal stream close.
    HandleQueue();
    CheckForMissedEOT();

    // keep client alive
    if ( m_LastKeepaliveTime.DurationSinceNow() > M17_KEEPALIVE_PERIOD )
    {
        HandleKeepalives();

        // update time
        m_LastKeepaliveTime.Now();
    }
}

////////////////////////////////////////////////////////////////////////////////////////
// streams helpers

// Returns true only if this packet was newly admitted: it opened a stream or
// was accepted for late entry.
bool CM17Protocol::OnDvHeaderPacketIn(CDvHeaderPacket *Header, const CIp &Ip)
{
    bool newstream = false;
    bool pending = false;

    // set default suffix if not already set
    if ( !Header->HasMySuffix() )
    {
        Header->SetMySuffix("M17");
    }

    // find the stream (match on both StreamId and IP to avoid false matches)
    CStreamReservation stream = GetStream(Header->GetStreamId(), &Ip);
    if ( !stream )
    {
        // no stream open yet, open a new one
        // first find this client
        CClient *client = g_Reflector.GetClients()->FindClient(Ip, PROTOCOL_M17);
        if ( client != NULL )
        {
            // check module is valid
            if ( client->HasReflectorModule() && g_Reflector.IsValidModule(client->GetReflectorModule()) )
            {
                // update header module
                Header->SetRpt2Module(client->GetReflectorModule());

                // save callsigns before OpenStream transfers Header ownership
                CCallsign myCs = Header->GetMyCallsign();
                CCallsign rpt1Cs = Header->GetRpt1Callsign();
                CCallsign rpt2Cs = Header->GetRpt2Callsign();
                char savedModule = client->GetReflectorModule();

                // try to open the stream
                stream = g_Reflector.OpenStream(Header, client);
                if ( stream )
                {
                    m_Streams.push_back(stream);
                    newstream = true;
                    Header = NULL;
                    std::cout << "M17 stream opened for " << myCs
                              << " on module " << savedModule << std::endl;

                    // The cached header is left alone here: the previous
                    // transmission may still be queued. HandleQueue stores
                    // ours when its header is consumed.

                    g_Reflector.GetUsers()->Hearing(myCs, rpt1Cs, rpt2Cs);
                    g_Reflector.ReleaseUsers();
                }
                else if ( Header != NULL && g_Reflector.TryLateEntry(Header, client) )
                {
                    Header = NULL;
                    pending = true;
                }
            }
        }

        // release
        g_Reflector.ReleaseClients();

        // delete header if needed
        if ( !newstream && Header != NULL )
        {
            delete Header;
        }
    }
    else
    {
        // stream already open
        // skip packet, but tickle the stream
        stream->Tickle(stream);
        // and delete packet
        delete Header;
    }

    // done
    return newstream || pending;
}

// Remember the first voice pair of a newly admitted stream. Returns true if
// the same endpoint, stream ID and voice were already admitted less than
// M17_RX_STREAM_LIFETIME ago: a late copy, received after the stream closed.
bool CM17Protocol::IsRepeatedFirstPair(uint16 streamId, const CIp &Ip, const uint8 *pair)
{
    CM17RxStreamItem *rx = FindRxStream(streamId, Ip, false);
    if ( rx == NULL )
    {
        // full: the voice is still passed on, only the repeat check is lost
        if ( m_RxStreams.size() >= M17_RX_STREAMS_MAX )
            return false;
        rx = FindRxStream(streamId, Ip, true);
    }

    // The age counts from the first admission. A repeat does not extend it.
    if ( rx->m_bHasFirstPair && rx->m_FirstPairTime.DurationSinceNow() <= M17_RX_STREAM_LIFETIME &&
         ::memcmp(rx->m_FirstPair, pair, sizeof(rx->m_FirstPair)) == 0 )
    {
        return true;
    }

    ::memcpy(rx->m_FirstPair, pair, sizeof(rx->m_FirstPair));
    rx->m_bHasFirstPair = true;
    rx->m_FirstPairTime.Now();
    return false;
}

////////////////////////////////////////////////////////////////////////////////////////
// client cache helpers

void CM17Protocol::RefreshClientCache(int iModId)
{
    // bounds check
    if ( iModId < 0 || iModId >= NB_OF_MODULES )
        return;

    // Check freshness under cache lock, release before acquiring Clients lock
    {
        std::lock_guard<std::mutex> lock(m_ClientCache[iModId].m_Mutex);
        if ( m_ClientCache[iModId].m_bInitialized &&
             m_ClientCache[iModId].m_uiRevision == m_uiMembershipRevision.load() &&
             m_ClientCache[iModId].m_LastRefresh.DurationSinceNow() < M17_CLIENT_CACHE_REFRESH_INTERVAL )
        {
            return;
        }
    }

    // Scan clients WITHOUT holding cache lock
    std::vector<CIp> freshIps;
    const uint32_t revision = ListModuleClients(iModId, &freshIps);

    // Write results under cache lock
    std::lock_guard<std::mutex> lock(m_ClientCache[iModId].m_Mutex);
    m_ClientCache[iModId].m_ClientIps.swap(freshIps);
    m_ClientCache[iModId].m_LastRefresh.Now();
    m_ClientCache[iModId].m_uiRevision = revision;
    m_ClientCache[iModId].m_bInitialized = true;
}

// Append the M17 clients linked to a module
uint32_t CM17Protocol::ListModuleClients(int iModId, std::vector<CIp> *ips)
{
    char moduleId = (char)('A' + iModId);

    CClients *clients = g_Reflector.GetClients();
    const uint32_t revision = m_uiMembershipRevision.load();    // stable while Clients is held
    int index = -1;
    CClient *client = NULL;
    while ( (client = clients->FindNextClient(PROTOCOL_M17, &index)) != NULL )
    {
        // The active talker stays listed: the send loops exclude the sender of
        // each packet, and the talker must hear a reply right after it stops.
        if ( client->GetReflectorModule() == moduleId )
        {
            ips->push_back(client->GetIp());
        }
    }

    // The list is current: release a module change that is waiting for this
    // send. Clients is still held, so a later change cannot be released by it.
    m_ClientCache[iModId].m_uiSendEpoch.fetch_add(2);
    g_Reflector.ReleaseClients();
    return revision;
}

uint32_t CM17Protocol::ModuleSendEpoch(char module) const
{
    if ( module < 'A' || module >= 'A' + NB_OF_MODULES )
        return 0;
    return m_ClientCache[module - 'A'].m_uiSendEpoch.load();
}

// Called by the RX thread after a membership change, without any lock. The
// change is already published, so only a send that began before it can still
// use the old list. Wait until that send has ended or has noticed the change,
// at most one listener later. Later sends can never prolong this wait.
void CM17Protocol::WaitForModuleSend(char module, uint32_t current) const
{
    if ( module < 'A' || module >= 'A' + NB_OF_MODULES )
        return;

    const std::atomic<uint32_t> &epoch = m_ClientCache[module - 'A'].m_uiSendEpoch;
    if ( current & 1 )
    {
        while ( epoch.load() == current )
            std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
}

void CM17Protocol::SendToModuleClients(int iModId, const CBuffer &buffer, uint16 streamId, bool hasOwner, const CIp &ownerIp, const CIp *sender)
{
    // bounds check
    if ( iModId < 0 || iModId >= NB_OF_MODULES )
        return;

    // Mark the send before the membership revision is read: a module change
    // either sees the mark and waits, or is seen by the refresh below.
    // The destructor clears the mark on every exit.
    struct SendMark
    {
        std::atomic<uint32_t> &epoch;
        explicit SendMark(std::atomic<uint32_t> &e) : epoch(e) { epoch.fetch_add(1); }
        ~SendMark() { epoch.fetch_add(1); }
    } mark(m_ClientCache[iModId].m_uiSendEpoch);

    // refresh the cache if stale
    RefreshClientCache(iModId);

    // send to cached clients (cache mutex is TX-thread-only, safe to hold during sends)
    CM17ClientCacheItem &cache = m_ClientCache[iModId];
    std::lock_guard<std::mutex> lock(cache.m_Mutex);
    uint32_t revision = cache.m_uiRevision;
    bool changed = false;
    std::vector<CIp> current;
    for ( const auto &ip : cache.m_ClientIps )
    {
        if ( (hasOwner && ownerIp == ip) || (sender && *sender == ip) )
        {
            continue;
        }

        // Membership changed during this send: from here on, skip listeners
        // that left the module, and let a waiting module change proceed.
        // New listeners start with the next packet.
        if ( m_uiMembershipRevision.load() != revision )
        {
            current.clear();
            revision = ListModuleClients(iModId, &current);
            changed = true;
        }
        if ( changed && std::find(current.begin(), current.end(), ip) == current.end() )
        {
            continue;
        }

        m_Socket.SendVoice(buffer, ip);
    }
}

////////////////////////////////////////////////////////////////////////////////////////
// M17 EOT synthesis — detect streams that ended without a proper last frame

void CM17Protocol::CheckForMissedEOT(void)
{
    // Timer-based abandoned-stream detection: no cross-thread stream state access.
    //
    // Trigger condition: m_bStreamActive is still true AND no upstream DV
    // frame (or last frame) has been observed on this module's output queue
    // for MISSED_EOT_TIMEOUT seconds (see m_LastUpstreamActivityTime in
    // cm17protocol.h for why wire output is not used as the liveness proxy).
    //
    // Sizing: the reflector stream itself expires STREAM_TIMEOUT (1.6 s)
    // after its last input. This timer starts later, when that input leaves
    // the pipeline (up to ~300 ms: jitter buffer + ambed RTT). 1.2 s lets
    // shorter pauses and late last frames pass normally, and normally still
    // finds the stream open, so the synthetic last frame reaches the other
    // protocols too.
    //
    // A pause of 1.2 to 1.6 s can still end in a second last frame, or in
    // more voice, for the other protocols. M17 output has one EOT per ID.
    static const double MISSED_EOT_TIMEOUT = 1.2;

    // A queued last frame normally returns within one router cycle. Past this
    // delay the EOT is sent directly, so the output can never stay active.
    static const double QUEUED_EOT_TIMEOUT = 0.2;

    // skip all mutex acquisitions when no streams are active
    if ( m_nActiveStreams.load(std::memory_order_relaxed) <= 0 )
        return;

    for ( int i = 0; i < NB_OF_MODULES; i++ )
    {
        bool shouldSend = false;
        bool queued = false;
        {
            std::lock_guard<std::mutex> lock(m_StreamsCache[i].m_Mutex);
            queued = m_StreamsCache[i].m_Ending == CM17StreamCacheItem::Queued;
            shouldSend = m_StreamsCache[i].m_bStreamActive &&
                         m_StreamsCache[i].m_LastUpstreamActivityTime.DurationSinceNow() > MISSED_EOT_TIMEOUT &&
                         (!queued || m_StreamsCache[i].m_EndingQueuedTime.DurationSinceNow() > QUEUED_EOT_TIMEOUT);
        }
        if ( shouldSend )
        {
            SendSyntheticEOT(i, queued);
        }
    }
}

// End the M17 output of a module whose last frame is missing. While the
// reflector stream is still open, the ending goes through it and returns to
// HandleQueue like any other last frame. Otherwise, or if direct is set, the
// EOT is sent to the M17 listeners only.
void CM17Protocol::SendSyntheticEOT(int iModId, bool direct)
{
    if ( iModId < 0 || iModId >= NB_OF_MODULES )
        return;

    CBuffer buffer;
    uint16 endedSid;
    bool hasOwner;
    CIp ownerIp;
    CIp senderIp;
    const CIp *sender = NULL;   // set only on a same-SID collision
    {
        CM17StreamCacheItem &cache = m_StreamsCache[iModId];
        std::lock_guard<std::mutex> lock(cache.m_Mutex);

        if ( !cache.m_bStreamActive || cache.m_uiOutboundStreamId == 0 )
            return;

        if ( !direct && QueueSyntheticEOT(iModId) )
        {
            cache.m_Ending = CM17StreamCacheItem::Queued;
            cache.m_EndingQueuedTime.Now();
            std::cout << "M17 synthetic EOT queued for module " << (char)('A' + iModId)
                      << " sid " << cache.m_uiOutboundStreamId << std::endl;
            return;
        }

        // same exclusion as the voice frames of the transmission being ended
        endedSid = cache.m_uiInternalStreamId;
        hasOwner = cache.m_Owner != CM17StreamCacheItem::None;
        ownerIp = cache.m_OwnerIp;
        if ( cache.m_Owner == CM17StreamCacheItem::Collision )
        {
            *senderIp.GetSockAddr() = cache.m_dvHeader.GetOrigin().endpoint;
            sender = &senderIp;
        }

        // carries the frame still waiting for its pair, if any
        CDvLastFramePacket last(M17_CODEC2_SILENCE, endedSid, 0);
        last.SetModuleId((char)('A' + iModId));
        EncodeDvLastFramePacket(last, cache.m_uiOutboundStreamId, &buffer);

        std::cout << "M17 synthetic EOT sent for module " << (char)('A' + iModId)
                  << " sid " << cache.m_uiOutboundStreamId << std::endl;

        cache.m_Ending = CM17StreamCacheItem::Ended;
        cache.m_bStreamActive = false;
        m_nActiveStreams.fetch_sub(1, std::memory_order_relaxed);
    } // slot lock released before network I/O

    // send to every client that received this transmission
    // (each listener needs the EOT to close its stream state machine)
    SendToModuleClients(iModId, buffer, endedSid, hasOwner, ownerIp, sender);
}

// Insert a last frame in the reflector stream, so that the router distributes
// it to all protocols, M17 included. Fails if the opening that sent the cached
// header has closed: a successor can reuse the stream ID, but never the
// generation. Caller holds the slot mutex (lock order: slot mutex, stream lock).
bool CM17Protocol::QueueSyntheticEOT(int iModId)
{
    CPacketStream *stream = g_Reflector.GetStream((char)('A' + iModId));
    if ( stream == NULL )
        return false;

    const CM17StreamCacheItem &cache = m_StreamsCache[iModId];
    const auto &origin = cache.m_dvHeader.GetOrigin();
    std::unique_ptr<CPacket> last(new CDvLastFramePacket(M17_CODEC2_SILENCE, cache.m_uiInternalStreamId, 0));

    // A stream from a native XLX peer must not be relayed to other peers
    if ( !origin.local )
        last->SetRemotePeerOrigin();

    stream->Lock();
    const bool open = !g_Reflector.IsStopping() && stream->IsOpen() && stream->PublicationOpenLocked() &&
                      stream->GetStreamId() == cache.m_uiInternalStreamId &&
                      stream->ReservationLocked().generation == origin.generation;
    if ( open )
        stream->PushOwned(std::move(last));  // directly to the stream queue (bypass codec)
    stream->Unlock();
    return open;
}

////////////////////////////////////////////////////////////////////////////////////////
// queue helper

void CM17Protocol::HandleQueue(void)
{
    // drain all packets into a local vector under queue lock
    std::vector<CPacket *> packets;
    m_Queue.Lock();
    while ( !m_Queue.empty() )
    {
        packets.push_back(m_Queue.front());
        m_Queue.pop();
    }
    m_Queue.Unlock();

    // process drained packets without holding the queue lock
    for ( auto *packet : packets )
    {
        // get our sender's id
        int iModId = g_Reflector.GetModuleIndex(packet->GetModuleId());

        // Bounds check for module index
        if ( iModId < 0 || iModId >= NB_OF_MODULES )
        {
            delete packet;
            continue;
        }

        // check for orphaned stream before acquiring slot lock (SendSyntheticEOT does I/O)
        if ( packet->IsDvHeader() )
        {
            bool needsSyntheticEOT = false;
            {
                std::lock_guard<std::mutex> lock(m_StreamsCache[iModId].m_Mutex);
                needsSyntheticEOT = m_StreamsCache[iModId].m_bStreamActive;
            }
            if ( needsSyntheticEOT )
            {
                // its reflector stream is gone: end the M17 output directly
                SendSyntheticEOT(iModId, true);
            }
        }

        // encode under slot lock, send without it
        CBuffer buffer;
        bool hasOwner;
        CIp ownerIp;
        CIp senderIp;
        const CIp *sender = NULL;   // set only on a same-SID collision
        {
            std::lock_guard<std::mutex> lock(m_StreamsCache[iModId].m_Mutex);
            // snapshot owner exclusion fields for send loop
            // (headers send nothing here, so the cached transmission's apply)
            hasOwner = m_StreamsCache[iModId].m_Owner != CM17StreamCacheItem::None;
            ownerIp = m_StreamsCache[iModId].m_OwnerIp;
            if ( m_StreamsCache[iModId].m_Owner == CM17StreamCacheItem::Collision )
            {
                *senderIp.GetSockAddr() = m_StreamsCache[iModId].m_dvHeader.GetOrigin().endpoint;
                sender = &senderIp;
            }

            // check if it's header
            if ( packet->IsDvHeader() )
            {

                // update local stream cache
                m_StreamsCache[iModId].m_dvHeader = CDvHeaderPacket((const CDvHeaderPacket &)*packet);
                m_StreamsCache[iModId].m_uiInternalStreamId = packet->GetStreamId();
                m_StreamsCache[iModId].NewOutboundStream();
                m_StreamsCache[iModId].m_bHasPendingCodec2 = false;
                m_StreamsCache[iModId].ResetStats();

                // capture owner IP — lock order: slot mutex → stream lock
                auto &cache = m_StreamsCache[iModId];
                const auto &origin = cache.m_dvHeader.GetOrigin();
                const bool stamped = origin.hasOwner && origin.generation &&
                    origin.module == packet->GetModuleId() && origin.streamId == packet->GetStreamId();
                cache.m_Owner = CM17StreamCacheItem::None;
                char moduleChar = (char)('A' + iModId);
                CPacketStream *stream = g_Reflector.GetStream(moduleChar);
                if ( stream != NULL )
                {
                    stream->Lock();
                    if ( stream->IsOpen() && stream->GetStreamId() == packet->GetStreamId() )
                    {
                        const CIp *ownerIp = stream->GetOwnerIp();
                        if ( ownerIp != NULL )
                        {
                            cache.m_OwnerIp = *ownerIp;
                            cache.m_Owner = CM17StreamCacheItem::Live;
                            // A successor reused this SID before our header was
                            // consumed. Exclude both it and the stamped sender.
                            if ( stamped && stream->ReservationLocked().generation != origin.generation &&
                                 !(*ownerIp == CIp(&origin.endpoint)) )
                                cache.m_Owner = CM17StreamCacheItem::Collision;
                        }
                    }
                    stream->Unlock();
                }
                if ( stamped && cache.m_Owner == CM17StreamCacheItem::None )
                {
                    // The opening has retired. Still never send it to its sender.
                    *cache.m_OwnerIp.GetSockAddr() = origin.endpoint;
                    cache.m_Owner = CM17StreamCacheItem::SenderOnly;
                }
            }
            // check if it's a last frame
            else if ( packet->IsLastPacket() )
            {
                if ( m_StreamsCache[iModId].m_Ending == CM17StreamCacheItem::Ended )
                {
                    // this wire stream ID already had its EOT
                    m_StreamsCache[iModId].m_bHasPendingCodec2 = false;
                }
                else
                {
                    EncodeDvLastFramePacket((const CDvLastFramePacket &)*packet,
                                             m_StreamsCache[iModId].m_uiOutboundStreamId,
                                             &buffer);
                    m_StreamsCache[iModId].m_Ending = CM17StreamCacheItem::Ended;
                }
            }
            // otherwise, just a regular DV frame
            else if ( packet->IsDvFrame() )
            {
                CDvFramePacket *dvPacket = (CDvFramePacket *)packet;
                m_StreamsCache[iModId].m_uiPacketsIn++;

                if ( dvPacket->HasCodec2Data() )
                {
                    // Voice resumed after the EOT and completes a pair:
                    // continue under a new wire stream ID. The reflector
                    // stream and its generation are unchanged.
                    if ( m_StreamsCache[iModId].m_Ending == CM17StreamCacheItem::Ended &&
                         m_StreamsCache[iModId].m_bHasPendingCodec2 )
                    {
                        m_StreamsCache[iModId].NewOutboundStream();
                    }
                    EncodeDvFramePacket(*dvPacket,
                                        m_StreamsCache[iModId].m_uiOutboundStreamId,
                                        &buffer);
                }
            }

            // clear active flag on last frame
            if ( packet->IsLastPacket() )
            {
                if ( m_StreamsCache[iModId].m_bStreamActive )
                {
                    m_StreamsCache[iModId].m_bStreamActive = false;
                    m_nActiveStreams.fetch_sub(1, std::memory_order_relaxed);
                }
            }

            // Upstream activity timestamp — refresh on every DV-frame (and
            // last-frame, which is a CDvFramePacket subclass so IsDvFrame()
            // is true) regardless of whether ambed's Codec2 response arrived
            // in time to produce wire bytes. The previous version gated this
            // update on `buffer.size() > 0`, which conflated "M17 emitted
            // wire bytes" with "upstream is still alive" — they diverge
            // whenever the ambed pipeline starves, and the divergence
            // caused premature synthetic-EOT firing mid-transmission. See
            // the m_LastUpstreamActivityTime header comment for the full
            // rationale. Headers are intentionally excluded: m_bStreamActive
            // is still false at that point (set on first wire-emitted frame
            // below) so CheckForMissedEOT can't fire on a header-only stream
            // regardless of this timestamp.
            if ( packet->IsDvFrame() )
            {
                m_StreamsCache[iModId].m_LastUpstreamActivityTime.Now();
            }

            // Stream-active flag — kept gated on wire-emission so the flag
            // means "we told M17 listeners about this stream." Synthetic-EOT
            // cleanup is only meaningful for streams listeners are following;
            // a Codec2-empty stream that never emitted wire bytes doesn't
            // need an EOT (listeners have no state machine to tear down).
            if ( buffer.size() > 0 )
            {
                if ( packet->IsDvFrame() && !packet->IsLastPacket() )
                {
                    if ( !m_StreamsCache[iModId].m_bStreamActive )
                    {
                        m_StreamsCache[iModId].m_bStreamActive = true;
                        m_nActiveStreams.fetch_add(1, std::memory_order_relaxed);
                    }
                }
            }
        } // slot lock released before network I/O

        // send it (no slot lock held)
        if ( buffer.size() > 0 )
        {
            SendToModuleClients(iModId, buffer, packet->GetStreamId(), hasOwner, ownerIp, sender);
        }

        // done
        delete packet;
    }
}

////////////////////////////////////////////////////////////////////////////////////////
// keepalive helpers

void CM17Protocol::HandleKeepalives(void)
{
    // M17 protocol keepalive is client task
    // here, send ping packets and check that all clients are still alive

    // iterate on clients
    CClients *clients = g_Reflector.GetClients();
    int index = -1;
    CClient *client = NULL;
    std::vector<CClient *> toRemove;
    while ( (client = clients->FindNextClient(PROTOCOL_M17, &index)) != NULL )
    {
        // is this client busy?
        if ( client->IsAMaster() )
        {
            // yes, just tickle it
            client->Alive();
        }
        // check it's still with us
        else if ( !client->IsAlive() )
        {
            // no, disconnect - send disconnect packet first (like mrefd does)
            CBuffer disconnect;
            EncodeDisconnectPacket(&disconnect, client->GetReflectorModule());
            m_Socket.Send(disconnect, client->GetIp());

            std::cout << "M17 client " << client->GetCallsign() << " keepalive timeout" << std::endl;
            toRemove.push_back(client);
        }
        else
        {
            // send keepalive (PING with encoded callsign, like mrefd)
            CBuffer keepalive;
            EncodePingPacket(&keepalive);
            m_Socket.Send(keepalive, client->GetIp());
        }
    }
    for ( size_t i = 0; i < toRemove.size(); i++ )
    {
        clients->RemoveClient(toRemove[i]);
        OnMembershipChanged();
    }
    g_Reflector.ReleaseClients();
}

////////////////////////////////////////////////////////////////////////////////////////
// packet decoding helpers

bool CM17Protocol::IsValidConnectPacket(const CBuffer &Buffer, CCallsign *callsign, char *module, bool *listenOnly)
{
    bool valid = false;
    *listenOnly = false;

    if ( Buffer.size() == 11 )
    {
        // check for CONN (normal client) or LSTN (listen-only client)
        if ( Buffer.Compare((uint8 *)"CONN", 4) == 0 )
        {
            // normal connect
            *listenOnly = false;
        }
        else if ( Buffer.Compare((uint8 *)"LSTN", 4) == 0 )
        {
            // listen-only connect
            *listenOnly = true;
        }
        else
        {
            return false;
        }

        // decode callsign
        valid = DecodeCallsign(Buffer.data() + 4, callsign);
        if ( valid )
        {
            // get module
            *module = (char)Buffer.data()[10];

            // validate module - reject if not A-Z (like mrefd does)
            if ( *module < 'A' || *module > 'Z' )
            {
                valid = false;
            }
        }
    }
    return valid;
}

bool CM17Protocol::IsValidDisconnectPacket(const CBuffer &Buffer, CCallsign *callsign)
{
    bool valid = false;

    if ( (Buffer.size() == 10) && (Buffer.Compare((uint8 *)"DISC", 4) == 0) )
    {
        // decode callsign
        valid = DecodeCallsign(Buffer.data() + 4, callsign);
    }
    return valid;
}

bool CM17Protocol::IsValidKeepAlivePacket(const CBuffer &Buffer, CCallsign *callsign)
{
    bool valid = false;

    // accept both PING and PONG as keepalive (like mrefd does)
    if ( Buffer.size() == 10 )
    {
        const uint8 *data = Buffer.data();
        if ( (data[0] == 'P') &&
             (data[1] == 'I' || data[1] == 'O') &&
             (data[2] == 'N') &&
             (data[3] == 'G') )
        {
            // decode callsign
            valid = DecodeCallsign(Buffer.data() + 4, callsign);
        }
    }
    return valid;
}

bool CM17Protocol::IsValidDvHeaderPacket(const CBuffer &Buffer, CDvHeaderPacket **header)
{
    bool valid = false;
    *header = NULL;

    if ( (Buffer.size() == 54) && (Buffer.Compare((uint8 *)"M17 ", 4) == 0) )
    {
        // stream, voice 3200, no encryption (any META, CAN or signed bit)
        if ( IsSupportedVoiceType(GetStreamType(Buffer)) )
        {
            // get sequence number with EOT flag
            uint16 sequenceWithEOT = MAKEWORD(Buffer.data()[35], Buffer.data()[34]);

            // Header is detected on sequence 0 (first frame of stream) without EOT flag
            if ( (sequenceWithEOT & 0x7FFF) == 0 && !(sequenceWithEOT & 0x8000) )
            {
                // get stream ID
                uint16 streamId = MAKEWORD(Buffer.data()[5], Buffer.data()[4]);

                // decode callsigns
                CCallsign csSource, csDest;
                bool srcOk = DecodeCallsign(Buffer.data() + 12, &csSource);
                bool dstOk = DecodeCallsign(Buffer.data() + 6, &csDest);

                // Destination can be reflector (M17-XXX) or broadcast (ALL)
                bool dstValid = dstOk || IsValidM17Destination(csDest);

                // Broadcast is valid only as a destination: reject it as a
                // source here, independently of callsign validation and of
                // the gatekeeper
                if ( srcOk && !IsM17Broadcast(csSource) && dstValid )
                {
                    // build header
                    // RPT1 uses caller's callsign + 'B' — D-Star hotspot convention.
                    // See cnxdnprotocol.cpp for the rationale.
                    CCallsign rpt1 = csSource;
                    rpt1.SetModule('B');
                    CCallsign rpt2 = m_ReflectorCallsign;
                    rpt2.SetModule(' ');

                    *header = new CDvHeaderPacket(csSource, csDest, rpt1, rpt2, streamId, 0);
                    // Check source callsign validity
                    valid = csSource.IsValid();

                    if ( !valid )
                    {
                        delete *header;
                        *header = NULL;
                    }
                }
            }
        }
    }
    return valid;
}

bool CM17Protocol::IsValidDvFramePacket(const CBuffer &Buffer, CDvFramePacket **frame)
{
    bool valid = false;
    *frame = NULL;

    if ( (Buffer.size() == 54) && (Buffer.Compare((uint8 *)"M17 ", 4) == 0) )
    {
        // stream, voice 3200, no encryption (any META, CAN or signed bit)
        if ( IsSupportedVoiceType(GetStreamType(Buffer)) )
        {
            // get sequence number with EOT flag
            uint16 sequenceWithEOT = MAKEWORD(Buffer.data()[35], Buffer.data()[34]);
            uint16 sequence = sequenceWithEOT & 0x7FFF;

            // Only match frames with sequence > 0 and no EOT flag
            // (sequence 0 is handled as header, EOT is handled as last frame)
            if ( sequence > 0 && !(sequenceWithEOT & 0x8000) )
            {
                // get stream ID
                uint16 streamId = MAKEWORD(Buffer.data()[5], Buffer.data()[4]);

                // get codec2 payload (16 bytes)
                uint8 codec2[16];
                ::memcpy(codec2, Buffer.data() + 36, 16);

                // create frame packet (cast sequence to uint8 for D-Star packet ID)
                *frame = new CDvFramePacket(codec2, streamId, (uint8)(sequence & 0xFF));
                valid = true;
            }
        }
    }
    return valid;
}

bool CM17Protocol::IsValidDvLastFramePacket(const CBuffer &Buffer, CDvLastFramePacket **frame)
{
    bool valid = false;
    *frame = NULL;

    if ( (Buffer.size() == 54) && (Buffer.Compare((uint8 *)"M17 ", 4) == 0) )
    {
        // stream, voice 3200, no encryption (any META, CAN or signed bit)
        if ( IsSupportedVoiceType(GetStreamType(Buffer)) )
        {
            // get stream ID
            uint16 streamId = MAKEWORD(Buffer.data()[5], Buffer.data()[4]);

            // get sequence number with EOT flag
            uint16 sequenceWithEOT = MAKEWORD(Buffer.data()[35], Buffer.data()[34]);

            // check EOT flag (bit 15)
            if ( sequenceWithEOT & 0x8000 )
            {
                uint16 sequence = sequenceWithEOT & 0x7FFF;

                // get codec2 payload
                uint8 codec2[16];
                ::memcpy(codec2, Buffer.data() + 36, 16);

                // create last frame packet (cast sequence to uint8 for D-Star packet ID)
                *frame = new CDvLastFramePacket(codec2, streamId, (uint8)(sequence & 0xFF));
                valid = true;
            }
        }
    }
    return valid;
}

////////////////////////////////////////////////////////////////////////////////////////
// stream packet TYPE helpers

bool CM17Protocol::IsStreamPacket(const CBuffer &Buffer) const
{
    return (Buffer.size() == 54) && (Buffer.Compare((uint8 *)"M17 ", 4) == 0);
}

uint16 CM17Protocol::GetStreamType(const CBuffer &Buffer) const
{
    return MAKEWORD(Buffer.data()[19], Buffer.data()[18]);
}

uint16 CM17Protocol::GetFrameNumber(const CBuffer &Buffer) const
{
    return MAKEWORD(Buffer.data()[35], Buffer.data()[34]);
}

// Stream mode, voice only (Codec2 3200), no encryption. The META content
// (text, GNSS, extended callsign), CAN and signed bit don't affect the voice.
bool CM17Protocol::IsSupportedVoiceType(uint16 type) const
{
    return (type & M17_TYPE_STREAM) &&
           ((type & M17_TYPE_DATA_MASK) == M17_TYPE_DATA_VOICE) &&
           ((type & M17_TYPE_ENCR_MASK) == 0);
}

// One of the last four frames of a signed stream, which carry the
// signature instead of voice
bool CM17Protocol::IsSignatureFrame(const CBuffer &Buffer) const
{
    if ( !IsStreamPacket(Buffer) )
        return false;

    uint16 type = GetStreamType(Buffer);
    return IsSupportedVoiceType(type) && (type & M17_TYPE_SIGNED) &&
           ((GetFrameNumber(Buffer) & 0x7FFF) >= M17_FN_SIGNATURE_FIRST);
}

// Log a dropped stream with an unsupported TYPE, once per stream
void CM17Protocol::LogUnsupportedStream(const CBuffer &Buffer, const CIp &Ip)
{
    uint16 streamId = MAKEWORD(Buffer.data()[5], Buffer.data()[4]);
    CM17RxStreamItem *rx = FindRxStream(streamId, Ip, true);
    if ( rx->m_bRejectLogged )
        return;
    rx->m_bRejectLogged = true;

    uint16 type = GetStreamType(Buffer);
    const char *reason;
    if ( !(type & M17_TYPE_STREAM) )
        reason = "packet mode";
    else if ( type & M17_TYPE_ENCR_MASK )
        reason = "encrypted";
    else if ( (type & M17_TYPE_DATA_MASK) == M17_TYPE_DATA_VOICEDATA )
        reason = "voice+data, Codec2 1600";
    else if ( (type & M17_TYPE_DATA_MASK) == M17_TYPE_DATA_DATA )
        reason = "data only";
    else
        reason = "reserved data type";

    CCallsign csSource;
    DecodeCallsign(Buffer.data() + 12, &csSource);
    char ids[32];
    ::snprintf(ids, sizeof(ids), "0x%04X", streamId);
    char types[8];
    ::snprintf(types, sizeof(types), "0x%04X", type);
    std::cout << "M17 stream " << ids << " from " << csSource << " at " << Ip
              << " dropped: TYPE " << types << " (" << reason << ") not supported" << std::endl;
}

// Find the inbound state for a stream, optionally creating it. Entries
// idle for more than M17_RX_STREAM_LIFETIME are discarded first.
CM17RxStreamItem *CM17Protocol::FindRxStream(uint16 streamId, const CIp &Ip, bool create)
{
    for ( auto it = m_RxStreams.begin(); it != m_RxStreams.end(); )
    {
        if ( it->m_LastSeen.DurationSinceNow() > M17_RX_STREAM_LIFETIME )
            it = m_RxStreams.erase(it);
        else
            ++it;
    }

    for ( auto &rx : m_RxStreams )
    {
        if ( (rx.m_uiStreamId == streamId) && (rx.m_Ip == Ip) )
        {
            rx.m_LastSeen.Now();
            return &rx;
        }
    }

    if ( !create )
        return NULL;

    CM17RxStreamItem rx;
    rx.m_uiStreamId = streamId;
    rx.m_Ip = Ip;
    rx.m_LastSeen.Now();
    m_RxStreams.push_back(rx);
    return &m_RxStreams.back();
}

////////////////////////////////////////////////////////////////////////////////////////
// packet encoding helpers

void CM17Protocol::EncodeConnectAckPacket(CBuffer *Buffer)
{
    uint8 tag[] = { 'A','C','K','N' };
    Buffer->Set(tag, sizeof(tag));
}

void CM17Protocol::EncodeConnectNackPacket(CBuffer *Buffer)
{
    uint8 tag[] = { 'N','A','C','K' };
    Buffer->Set(tag, sizeof(tag));
}

void CM17Protocol::EncodeDisconnectPacket(CBuffer *Buffer, char module)
{
    // DISC + encoded callsign (10 bytes total, like mrefd)
    uint8 tag[] = { 'D','I','S','C' };
    Buffer->Set(tag, sizeof(tag));

    // encode reflector callsign with module
    CCallsign cs = m_ReflectorCallsign;
    if ( module != ' ' && module != 0 )
    {
        cs.SetModule(module);
    }
    uint8 encoded[6];
    EncodeCallsign(cs, encoded);
    Buffer->Append(encoded, 6);
}

void CM17Protocol::EncodeDisconnectedPacket(CBuffer *Buffer)
{
    // simple 4-byte DISC acknowledgment (like mrefd)
    uint8 tag[] = { 'D','I','S','C' };
    Buffer->Set(tag, sizeof(tag));
}

void CM17Protocol::EncodePingPacket(CBuffer *Buffer)
{
    // PING + encoded callsign (10 bytes total, like mrefd)
    uint8 tag[] = { 'P','I','N','G' };
    Buffer->Set(tag, sizeof(tag));

    // encode reflector callsign
    uint8 encoded[6];
    EncodeCallsign(m_ReflectorCallsign, encoded);
    Buffer->Append(encoded, 6);
}


bool CM17Protocol::EncodeDvFramePacket(const CDvFramePacket &Packet, uint16 streamId, CBuffer *Buffer)
{
    // Get module ID to access cached data
    int iModId = g_Reflector.GetModuleIndex(Packet.GetModuleId());

    // Bounds check for module index
    if ( iModId < 0 || iModId >= NB_OF_MODULES )
    {
        return false;
    }

    // M17 uses 40ms packets with 2 x 8-byte Codec2 frames
    // XLXd internally uses 20ms frames, so we buffer every other frame
    // and only send when we have two frames

    // Check if we have a pending frame
    if ( !m_StreamsCache[iModId].m_bHasPendingCodec2 )
    {
        // No pending frame - buffer this one and don't send yet
        if ( Packet.HasCodec2Data() )
        {
            ::memcpy(m_StreamsCache[iModId].m_uiPendingCodec2, Packet.GetCodec2(), 8);
        }
        else
        {
            static const uint8 CODEC2_SILENCE[8] = { 0xC0, 0x00, 0x6A, 0x43, 0x9C, 0xE4, 0x21, 0x08 };
            ::memcpy(m_StreamsCache[iModId].m_uiPendingCodec2, CODEC2_SILENCE, 8);
        }
        m_StreamsCache[iModId].m_bHasPendingCodec2 = true;
        return true;  // buffered, nothing to send yet
    }

    // We have a pending frame - combine with this one and send
    uint8 tag[] = { 'M','1','7',' ' };

    // set magic
    Buffer->Set(tag, sizeof(tag));

    // stream ID (big-endian per M17 spec)
    Buffer->Append((uint8)HIBYTE(streamId));
    Buffer->Append((uint8)LOBYTE(streamId));

    // destination callsign (6 bytes) - use reflector callsign
    uint8 dest[6];
    EncodeCallsign(m_StreamsCache[iModId].m_dvHeader.GetUrCallsign(), dest);
    Buffer->Append(dest, 6);

    // source callsign (6 bytes) - use originator's callsign
    uint8 source[6];
    EncodeCallsign(m_StreamsCache[iModId].m_dvHeader.GetMyCallsign(), source);
    Buffer->Append(source, 6);

    // reserved (1 byte)
    Buffer->Append((uint8)0);

    // frame type
    Buffer->Append((uint8)M17_FRAMETYPE_VOICE);

    // reserved (14 bytes)
    for ( int i = 0; i < 14; i++ )
    {
        Buffer->Append((uint8)0);
    }

    // M17 frame sequence (big-endian, incremented for each 40ms packet sent)
    uint16 m17seq = m_StreamsCache[iModId].m_uiFrameSequence++;
    Buffer->Append((uint8)HIBYTE(m17seq & 0x7FFF));
    Buffer->Append((uint8)LOBYTE(m17seq & 0x7FFF));

    // codec2 payload (16 bytes = 2 x 8-byte Codec2 frames)
    // First 8 bytes: the pending (buffered) frame
    Buffer->Append(m_StreamsCache[iModId].m_uiPendingCodec2, 8);

    // Second 8 bytes: current frame
    if ( Packet.HasCodec2Data() )
    {
        Buffer->Append(Packet.GetCodec2(), 8);
    }
    else
    {
        for ( int i = 0; i < 8; i++ )
            Buffer->Append((uint8)0);
    }

    // CRC over bytes 0..51
    AppendCrc(Buffer);

    // clear the pending flag
    m_StreamsCache[iModId].m_bHasPendingCodec2 = false;

    return true;
}

bool CM17Protocol::EncodeDvLastFramePacket(const CDvLastFramePacket &Packet, uint16 streamId, CBuffer *Buffer)
{
    // Get module ID to access cached header for callsigns
    int iModId = g_Reflector.GetModuleIndex(Packet.GetModuleId());

    // Bounds check for module index
    if ( iModId < 0 || iModId >= NB_OF_MODULES )
    {
        return false;
    }

    uint8 tag[] = { 'M','1','7',' ' };

    // set magic
    Buffer->Set(tag, sizeof(tag));

    // stream ID (big-endian per M17 spec)
    Buffer->Append((uint8)HIBYTE(streamId));
    Buffer->Append((uint8)LOBYTE(streamId));

    // destination callsign (6 bytes) - use reflector callsign
    uint8 dest[6];
    EncodeCallsign(m_StreamsCache[iModId].m_dvHeader.GetUrCallsign(), dest);
    Buffer->Append(dest, 6);

    // source callsign (6 bytes) - use originator's callsign
    uint8 source[6];
    EncodeCallsign(m_StreamsCache[iModId].m_dvHeader.GetMyCallsign(), source);
    Buffer->Append(source, 6);

    // reserved (1 byte)
    Buffer->Append((uint8)0);

    // frame type
    Buffer->Append((uint8)M17_FRAMETYPE_VOICE);

    // reserved (14 bytes)
    for ( int i = 0; i < 14; i++ )
    {
        Buffer->Append((uint8)0);
    }

    // M17 frame sequence with EOT flag (big-endian, bit 15 set)
    uint16 m17seq = m_StreamsCache[iModId].m_uiFrameSequence;
    uint16 seqWithEOT = (m17seq & 0x7FFF) | 0x8000;
    Buffer->Append((uint8)HIBYTE(seqWithEOT));
    Buffer->Append((uint8)LOBYTE(seqWithEOT));

    // Codec2 3200bps silence (encoded from 160 zero PCM samples)
    static const uint8 CODEC2_SILENCE[8] = { 0xC0, 0x00, 0x6A, 0x43, 0x9C, 0xE4, 0x21, 0x08 };

    // codec2 payload (16 bytes = 2 x 8-byte Codec2 frames)
    // For the last frame, send pending frame (if any) + current frame
    if ( m_StreamsCache[iModId].m_bHasPendingCodec2 )
    {
        // First 8 bytes: the pending (buffered) frame
        Buffer->Append(m_StreamsCache[iModId].m_uiPendingCodec2, 8);
    }
    else
    {
        // No pending frame - use proper Codec2 silence
        Buffer->Append(CODEC2_SILENCE, 8);
    }

    // Second 8 bytes: current frame
    if ( Packet.HasCodec2Data() )
    {
        Buffer->Append(Packet.GetCodec2(), 8);
    }
    else
    {
        // No Codec2 data (transcoded stream) - use proper silence
        Buffer->Append(CODEC2_SILENCE, 8);
    }

    // CRC over bytes 0..51
    AppendCrc(Buffer);

    // Reset the cache for next stream
    m_StreamsCache[iModId].m_bHasPendingCodec2 = false;
    m_StreamsCache[iModId].m_uiFrameSequence = 0;

    return true;
}

// Append the M17 CRC-16, big-endian, computed over everything already
// in the buffer (bytes 0..51 of a 54-byte stream packet, magic included).
void CM17Protocol::AppendCrc(CBuffer *Buffer) const
{
    uint16 crc = CCRC::crcM17(Buffer->data(), (unsigned int)Buffer->size());
    Buffer->Append((uint8)HIBYTE(crc));
    Buffer->Append((uint8)LOBYTE(crc));
}

////////////////////////////////////////////////////////////////////////////////////////
// M17 callsign encoding/decoding helpers

void CM17Protocol::EncodeCallsign(const CCallsign &Callsign, uint8 *encoded) const
{
    // broadcast keeps its wire value
    if ( IsM17Broadcast(Callsign) )
    {
        ::memset(encoded, 0xFF, 6);
        return;
    }

    char cs[10];
    ::memset(cs, 0, sizeof(cs));

    // get callsign string (without module)
    Callsign.GetCallsignString(cs);
    int len = MIN(9, (int)::strlen(cs));

    // pad with spaces
    for ( int i = len; i < 9; i++ )
    {
        cs[i] = ' ';
    }

    // convert to base-40
    uint64 val = CallsignToBase40(cs);

    // encode to 6 bytes (48 bits)
    encoded[0] = (val >> 40) & 0xFF;
    encoded[1] = (val >> 32) & 0xFF;
    encoded[2] = (val >> 24) & 0xFF;
    encoded[3] = (val >> 16) & 0xFF;
    encoded[4] = (val >> 8) & 0xFF;
    encoded[5] = val & 0xFF;
}

bool CM17Protocol::DecodeCallsign(const uint8 *encoded, CCallsign *callsign) const
{
    // decode from 6 bytes to 48-bit value
    uint64 val = 0;
    val |= ((uint64)encoded[0]) << 40;
    val |= ((uint64)encoded[1]) << 32;
    val |= ((uint64)encoded[2]) << 24;
    val |= ((uint64)encoded[3]) << 16;
    val |= ((uint64)encoded[4]) << 8;
    val |= ((uint64)encoded[5]);

    // Check for special M17 addresses
    if ( val == 0xFFFFFFFFFFFFULL )
    {
        // Broadcast address (@ALL)
        callsign->SetCallsign("ALL");
        const char mark[2] = { M17_BROADCAST_MARK, 0 };
        callsign->SetSuffix(mark);
        return true;  // Valid special address
    }
    else if ( val == 0 )
    {
        // Empty/unset address
        callsign->SetCallsign("");
        return false;
    }

    // convert from base-40
    char cs[10];
    Base40ToCallsign(val, cs);

    // trim trailing spaces
    int len = 9;
    while ( len > 0 && cs[len-1] == ' ' )
    {
        cs[len-1] = 0;
        len--;
    }
    cs[9] = 0;

    // create callsign
    callsign->SetCallsign(cs);

    return callsign->IsValid();
}

uint64 CM17Protocol::CallsignToBase40(const char *cs) const
{
    uint64 val = 0;
    const char *alphabet = M17_CALLSIGN_ALPHABET;

    // M17 encoding processes callsign from RIGHT to LEFT (index 8 down to 0)
    // This matches mrefd's CSIn() implementation
    int len = (int)::strlen(cs);
    if ( len > 9 ) len = 9;

    for ( int i = len - 1; i >= 0; i-- )
    {
        char c = cs[i];
        int idx = 0;

        // find character in alphabet
        for ( int j = 0; j < 40; j++ )
        {
            if ( alphabet[j] == c )
            {
                idx = j;
                break;
            }
        }

        val = val * 40 + idx;
    }

    return val;
}

void CM17Protocol::Base40ToCallsign(uint64 val, char *cs) const
{
    const char *alphabet = M17_CALLSIGN_ALPHABET;

    // M17 decoding fills callsign from LEFT to RIGHT (index 0 to 8)
    // This matches mrefd's CodeIn() implementation
    ::memset(cs, 0, 10);
    int i = 0;
    while ( val && i < 9 )
    {
        cs[i++] = alphabet[val % 40];
        val /= 40;
    }
}

bool CM17Protocol::IsValidM17Destination(const CCallsign &Callsign) const
{
    // Check if valid amateur callsign
    if ( Callsign.IsValid() )
    {
        return true;
    }

    // Get the callsign string
    char cs[16];
    Callsign.GetCallsignString(cs);

    // Check for broadcast address
    if ( ::strcmp(cs, "ALL") == 0 )
    {
        return true;
    }

    // Check for M17 reflector address: M17-XXX where X is alphanumeric
    if ( ::strlen(cs) == 7 &&
         cs[0] == 'M' && cs[1] == '1' && cs[2] == '7' && cs[3] == '-' )
    {
        // Check that the last 3 characters are alphanumeric
        bool valid = true;
        for ( int i = 4; i < 7; i++ )
        {
            if ( !((cs[i] >= 'A' && cs[i] <= 'Z') ||
                   (cs[i] >= '0' && cs[i] <= '9')) )
            {
                valid = false;
                break;
            }
        }
        if ( valid )
        {
            return true;
        }
    }

    return false;
}
