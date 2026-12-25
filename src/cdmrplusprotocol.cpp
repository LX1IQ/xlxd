//
//  cdmrplusprotocol.cpp
//  xlxd
//
//  Created by Jean-Luc Deltombe (LX3JL) on 10/01/2016.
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
#include <string.h>
#include "cdmrplusclient.h"
#include "cdmrplusprotocol.h"
#include "creflector.h"
#include "cgatekeeper.h"
#include "cdmriddir.h"
#include "cbptc19696.h"
#include "crs129.h"
#include "cgolay2087.h"
#include "cqr1676.h"

////////////////////////////////////////////////////////////////////////////////////////
// constants

static uint8 g_DmrSyncBSVoice[]    = { 0x07,0x55,0xFD,0x7D,0xF7,0x5F,0x70 };
static uint8 g_DmrSyncBSData[]     = { 0x0D,0xFF,0x57,0xD7,0x5D,0xF5,0xD0 };
static uint8 g_DmrSyncMSVoice[]    = { 0x07,0xF7,0xD5,0xDD,0x57,0xDF,0xD0 };
static uint8 g_DmrSyncMSData[]     = { 0x0D,0x5D,0x7F,0x77,0xFD,0x75,0x70 };

// AMBE+2 silence, as sent by DMRPlus equipment at the start of a transmission
static const uint8 g_DmrSilence[9] = { 0xB9,0xE8,0x81,0x52,0x61,0x73,0x00,0x2A,0x6B };


////////////////////////////////////////////////////////////////////////////////////////
// operation

bool CDmrplusProtocol::Init(void)
{
    bool ok;
    
    // base class
    ok = CProtocol::Init();
    
    // update the reflector callsign
    //m_ReflectorCallsign.PatchCallsign(0, (const uint8 *)"DMR", 3);
    
    // create our socket
    ok &= m_Socket.Open(g_Config.GetPort("DMRPLUS_PORT"));
    
    // update time
    m_LastKeepaliveTime.Now();
    
    // random number generator
    time_t t;
    ::srand((unsigned) time(&t));
    
    // done
    return ok;
}



////////////////////////////////////////////////////////////////////////////////////////
// task

void CDmrplusProtocol::Task(void)
{
    CBuffer             Buffer;
    CIp                 Ip;
    CCallsign           Callsign;
    char                ToLinkModule;
    char                VoiceModule;
    CDvHeaderPacket     *Header;
    CDvFramePacket      *Frames[3];
    
    // handle incoming packets
    if ( m_Socket.Receive(&Buffer, &Ip, 20) != -1 )
    {
       // crack the packet
        if ( IsValidDvFramePacket(Ip, Buffer, Frames, &VoiceModule) )
        {
            //std::cout << "DMRplus DV frame" << std::endl;
            //Buffer.DebugDump(g_Reflector.m_DebugFile);

            // An ending must follow the last packet, up to two lost packets are
            // allowed. Otherwise it is a late one of an earlier transmission, or
            // more packets were lost. It must not end the present transmission:
            // the stream timeout will.
            const bool last = Frames[2]->IsLastPacket();
            if ( FollowSequence(Ip, Buffer.data()[4], last) || !last || KeepEndingVoice(Frames) )
            {
                OnDvFramePacketsIn(Frames, VoiceModule, Ip);
            }
        }
        else if ( IsValidDvHeaderPacket(Ip, Buffer, &Header) )
        {
            //std::cout << "DMRplus DV header:"  << std::endl;
            //std::cout << "DMRplus DV header:"  << std::endl <<  *Header << std::endl;
            //Buffer.DebugDump(g_Reflector.m_DebugFile);
            
            // callsign muted?
            if ( g_GateKeeper.MayTransmit(Header->GetMyCallsign(), Ip, PROTOCOL_DMRPLUS) )
            {
                // handle it
                StartSequence(Ip, Buffer.data()[4]);
                OnDvHeaderPacketIn(Header, Ip);
            }
            else
            {
                delete Header;
            }
        }
        else if ( IsValidConnectPacket(Buffer, &Callsign, &ToLinkModule, Ip) )
        {
            //std::cout << "DMRplus keepalive/connect packet for module " << ToLinkModule << " from " << Callsign << " at " << Ip << std::endl;
            
            // callsign authorized?
            if ( g_GateKeeper.MayLink(Callsign, Ip, PROTOCOL_DMRPLUS) )
            {
                // acknowledge the request
                const bool bUnlink = IsUnlinkRequest(Buffer);
                EncodeConnectAckPacket(&Buffer);
                m_Socket.Send(Buffer, Ip);
                
                // add client if needed
                CClients *clients = g_Reflector.GetClients();
                CClient *client = clients->FindClient(Callsign, Ip, PROTOCOL_DMRPLUS);
                // client already connected ?
                bool bRejected = false;
                if ( client == NULL )
                {
                    // new connection — validate module before linking
                    if ( g_Reflector.IsValidModule(ToLinkModule) )
                    {
                        std::cout << "DMRplus connect packet for module " << ToLinkModule << " from " << Callsign << " at " << Ip << std::endl;
                        CDmrplusClient *newclient = new CDmrplusClient(Callsign, Ip, ToLinkModule);
                        clients->AddClient(newclient);
                        InvalidateClientCache(ToLinkModule);
                    }
                    else
                    {
                        std::cout << "DMRplus connect rejected: invalid module from " << Callsign << " at " << Ip << std::endl;
                        bRejected = true;
                    }
                }
                else
                {
                    client->Alive();

                    // The request is also the keepalive. While the client is
                    // transmitting keep the link; the next request repeats it.
                    const char linked = client->GetReflectorModule();
                    if ( !client->IsAMaster() )
                    {
                        if ( bUnlink )
                        {
                            std::cout << "DMRplus unlink from module " << linked << " by " << Callsign << " at " << Ip << std::endl;
                            clients->RemoveClient(client);
                            InvalidateClientCache(linked);
                            bRejected = true;
                        }
                        else if ( (ToLinkModule != linked) && g_Reflector.IsValidModule(ToLinkModule) )
                        {
                            std::cout << "DMRplus client " << Callsign << " at " << Ip << " moves from module " << linked << " to " << ToLinkModule << std::endl;
                            // a call still waiting for the old module is void
                            g_Reflector.GetPromotedStream(IpToStreamId(Ip), true, PROTOCOL_DMRPLUS, &Ip);
                            client->SetReflectorModule(ToLinkModule);
                            InvalidateClientCache(linked);
                            InvalidateClientCache(ToLinkModule);
                        }
                    }
                }
                g_Reflector.ReleaseClients();

                // NACK if the client is not linked: invalid module, or unlink
                if ( bRejected )
                {
                    EncodeConnectNackPacket(&Buffer);
                    m_Socket.Send(Buffer, Ip);
                }
            }
            else
            {
                // deny the request
                EncodeConnectNackPacket(&Buffer);
                m_Socket.Send(Buffer, Ip);
            }
            
        }
        else if ( IsValidDisconnectPacket(Buffer, &Callsign, &ToLinkModule) )
        {
            std::cout << "DMRplus disconnect packet for module " << ToLinkModule << " from " << Callsign << " at " << Ip << std::endl;
            
            // find client & remove it
            CClients *clients = g_Reflector.GetClients();
            CClient *client = clients->FindClient(Ip, PROTOCOL_DMRPLUS);
            if ( client != NULL )
            {
                InvalidateClientCache(client->GetReflectorModule());
                clients->RemoveClient(client);
            }
            g_Reflector.ReleaseClients();
        }
        else
        {
            //std::cout << "DMRPlus packet (" << Buffer.size() << ")"  <<  " at " << Ip << std::endl;
        }
    }
    
    // close the streams that have ended and drained
    CloseDrainedStreams();

    // handle end of streaming timeout
    CheckStreamsTimeout();
    
    // handle queue from reflector
    HandleQueue();
    
    
    // keep client alive
    if ( m_LastKeepaliveTime.DurationSinceNow() > DMRPLUS_KEEPALIVE_PERIOD )
    {
        //
        HandleKeepalives();
        
        // update time
        m_LastKeepaliveTime.Now();
    }
}

////////////////////////////////////////////////////////////////////////////////////////
// streams helpers

bool CDmrplusProtocol::OnDvHeaderPacketIn(CDvHeaderPacket *Header, const CIp &Ip)
{
    bool newstream = false;

    // set default suffix if not already set
    if ( !Header->HasMySuffix() )
    {
        Header->SetMySuffix("DMR");
    }

    // The stream ID comes from the endpoint, so the next transmission has the
    // same one. Keep it until the ended stream has closed, or they would merge.
    CDmrplusEndedStream *ended = FindEndedStream(Header->GetStreamId(), Ip);
    if ( ended != NULL )
    {
        CDmrplusHeldPacket held;
        held.m_Header.reset(Header);
        held.m_Module = Header->GetRpt2Module();
        if ( ended->m_Held.size() < DMRPLUS_MAX_HELD_PACKETS )
        {
            ended->m_Held.push_back(std::move(held));
        }
        return false;
    }

    // find the stream (match on both StreamId and IP to avoid false matches)
    CCallsign myCallsign;
    CCallsign rpt1Callsign;
    CCallsign rpt2Callsign;
    CStreamReservation stream = GetStream(Header->GetStreamId(), &Ip);
    if ( !stream )
    {
        // no stream open yet, open a new one
        // find this client. It may only transmit on the module it is linked to
        const char module = Header->GetRpt2Module();
        char linked = ' ';
        int index = -1;
        CClients *clients = g_Reflector.GetClients();
        CClient *client = NULL;
        while ( ((client = clients->FindNextClient(Ip, PROTOCOL_DMRPLUS, &index)) != NULL) &&
                (client->GetReflectorModule() != module) )
        {
            linked = client->GetReflectorModule();
        }
        if ( (client == NULL) && (linked != ' ') )
        {
            std::cout << "DMRplus voice for module " << module << " refused from " << Header->GetMyCallsign()
                      << " at " << Ip << ": linked to module " << linked << std::endl;
            // an earlier call of this endpoint has ended: do not add to it
            g_Reflector.GetPromotedStream(Header->GetStreamId(), true, PROTOCOL_DMRPLUS, &Ip);
        }
        if ( client != NULL )
        {
            // save callsigns before OpenStream — OpenStream transfers Header
            // to the router queue where the router thread may delete it
            myCallsign = Header->GetMyCallsign();
            rpt1Callsign = Header->GetRpt1Callsign();
            rpt2Callsign = Header->GetRpt2Callsign();

            // and try to open the stream
            stream = g_Reflector.OpenStream(Header, client);
            if ( stream )
            {
                // keep the handle — Header ownership transferred to stream
                m_Streams.push_back(stream);
                newstream = true;
                Header = NULL;
            }
            else if ( Header != NULL && g_Reflector.TryLateEntry(Header, client) )
            {
                Header = NULL;  // ownership transferred
            }
        }
        // release
        g_Reflector.ReleaseClients();
    }
    else if ( g_Reflector.GetStream(Header->GetRpt2Module()) != stream.slot )
    {
        // the ending of the open stream was lost, and this is another module
        std::cout << "DMRplus voice for module " << Header->GetRpt2Module() << " refused from " << Header->GetMyCallsign()
                  << " at " << Ip << ": stream open on another module" << std::endl;
    }
    else
    {
        // stream already open
        // skip packet, but tickle the stream
        stream->Tickle(stream);
        // and delete packet
        delete Header;
        Header = NULL;
    }

    // update last heard
    if ( newstream )
    {
        g_Reflector.GetUsers()->Hearing(myCallsign, rpt1Callsign, rpt2Callsign);
        g_Reflector.ReleaseUsers();
    }

    // delete header if needed
    if ( Header != NULL )
    {
        delete Header;
    }
    
    
    // done
    return newstream;
}

// The three voice frames of one packet. Module is ' ' if the packet names none.
void CDmrplusProtocol::OnDvFramePacketsIn(CDvFramePacket **Frames, char Module, const CIp &Ip)
{
    const uint16 sid = Frames[0]->GetStreamId();
    const bool last = Frames[2]->IsLastPacket();

    // after an ending: keep the voice of the next transmission with its header.
    // Without a new header drop it
    CDmrplusEndedStream *ended = FindEndedStream(sid, Ip);
    if ( (ended != NULL) && !ended->m_Held.empty() && (ended->m_Held.size() < DMRPLUS_MAX_HELD_PACKETS) )
    {
        CDmrplusHeldPacket held;
        for ( int i = 0; i < 3; i++ )
        {
            held.m_Frames[i].reset(Frames[i]);
        }
        held.m_Module = Module;
        ended->m_Held.push_back(std::move(held));
        return;
    }
    bool drop = (ended != NULL);
    // voice for another module never enters the open stream
    if ( !drop && (Module != ' ') )
    {
        CStreamReservation stream = GetStream(sid, &Ip);
        if ( !stream )
        {
            stream = g_Reflector.GetPromotedStream(sid, false, PROTOCOL_DMRPLUS, &Ip);
        }
        drop = stream && (g_Reflector.GetStream(Module) != stream.slot);
    }
    if ( drop )
    {
        for ( int i = 0; i < 3; i++ )
        {
            delete Frames[i];
        }
        return;
    }

    OnDvFramePacketIn(Frames[0], &Ip);
    OnDvFramePacketIn(Frames[1], &Ip);
    if ( last )
    {
        OnDvEndingIn(Frames[2], Ip);
    }
    else
    {
        OnDvFramePacketIn(Frames[2], &Ip);
    }
}

// A last frame often holds no voice: DMR, YSF, NXDN and P25 endings are empty,
// DMRPlus endings are silence, and D-Star ends with a fixed pattern. That pattern
// stays in the D-Star data when the frame is transcoded. M17 sends speech in its
// last frame.
bool CDmrplusProtocol::HasFinalVoice(const CDvFramePacket &Frame) const
{
    static const uint8 empty[IMBE_SIZE] = { 0 };
    static const uint8 end1[3] = { 0x55,0xC8,0x7A };
    static const uint8 end2[6] = { 0x55,0x55,0x55,0x55,0xC8,0x7A };

    return Frame.HasAmbePlusData() &&
           (::memcmp(Frame.GetAmbePlus(), empty, AMBEPLUS_SIZE) != 0) &&
           (::memcmp(Frame.GetAmbePlus(), g_DmrSilence, sizeof(g_DmrSilence)) != 0) &&
           !(Frame.HasImbeData() && (::memcmp(Frame.GetImbe(), empty, IMBE_SIZE) == 0)) &&
           (::memcmp(Frame.GetAmbe(), end1, sizeof(end1)) != 0) &&
           (::memcmp(Frame.GetAmbe(), end2, sizeof(end2)) != 0);
}

// A header starts the numbering of a transmission. The first packet after it has
// the same number as the header. Called on arrival, also if the header is then
// kept or repeats an earlier one.
void CDmrplusProtocol::StartSequence(const CIp &Ip, uint8 uiSeqId)
{
    CDmrplusSequence *sequence = NULL;
    for ( auto &known : m_Sequences )
    {
        if ( known.m_Ip == Ip )
        {
            sequence = &known;
        }
    }
    if ( sequence == NULL )
    {
        // linked stations only, or strangers could fill the list. For the same
        // reason forget all that are silent or no longer linked: stations that
        // come and go must not make it grow. A transmitting client stays linked.
        CClients *clients = g_Reflector.GetClients();
        const bool linked = clients->FindClient(Ip, PROTOCOL_DMRPLUS) != NULL;
        for ( auto it = m_Sequences.begin(); linked && (it != m_Sequences.end()); )
        {
            const bool keep = (it->m_LastTime.DurationSinceNow() <= DMRPLUS_SEQUENCE_TIMEOUT) &&
                              (clients->FindClient(it->m_Ip, PROTOCOL_DMRPLUS) != NULL);
            it = keep ? it + 1 : m_Sequences.erase(it);
        }
        g_Reflector.ReleaseClients();
        if ( !linked )
        {
            return;
        }
        m_Sequences.push_back(CDmrplusSequence());
        sequence = &m_Sequences.back();
        sequence->m_Ip = Ip;
    }
    sequence->m_uiSeqId = (uint8)(uiSeqId - 1);
    sequence->m_bReported = false;
    sequence->m_LastTime.Now();
}

// Returns true if the packet, voice or ending, follows the last one of this
// station. Then its number becomes the last one. The number is one byte and
// starts again after 255.
bool CDmrplusProtocol::FollowSequence(const CIp &Ip, uint8 uiSeqId, bool bEnding)
{
    for ( auto &sequence : m_Sequences )
    {
        if ( sequence.m_Ip == Ip )
        {
            const uint8 step = (uint8)(uiSeqId - sequence.m_uiSeqId);
            const bool follows = (step >= 1) && (step <= DMRPLUS_MAX_SEQUENCE_STEP);
            if ( bEnding && !follows && !sequence.m_bReported )
            {
                std::cout << "DMRplus ending ignored from " << Ip << ": packet number " << (int)uiSeqId
                          << ", expected " << (int)(uint8)(sequence.m_uiSeqId + 1)
                          << " to " << (int)(uint8)(sequence.m_uiSeqId + DMRPLUS_MAX_SEQUENCE_STEP) << std::endl;
            }
            if ( follows )
            {
                sequence.m_uiSeqId = uiSeqId;
            }
            sequence.m_bReported |= bEnding;
            sequence.m_LastTime.Now();
            return follows;
        }
    }
    return false;
}

// For an ending that is ignored: keep its voice, if it has any, as an ordinary
// voice packet and return true. Otherwise delete the frames.
bool CDmrplusProtocol::KeepEndingVoice(CDvFramePacket **Frames) const
{
    const bool voice = HasFinalVoice(*Frames[0]) || HasFinalVoice(*Frames[1]) || HasFinalVoice(*Frames[2]);
    if ( voice )
    {
        CDvFramePacket *frame = new CDvFramePacket(*Frames[2]);
        delete Frames[2];
        Frames[2] = frame;
    }
    else
    {
        for ( int i = 0; i < 3; i++ )
        {
            delete Frames[i];
        }
    }
    return voice;
}

// Pass the last frame on and remember the stream. This thread also sends to
// all modules, so it must not wait here for the transcoder to drain.
void CDmrplusProtocol::OnDvEndingIn(CDvFramePacket *Frame, const CIp &Ip)
{
    const uint16 sid = Frame->GetStreamId();
    std::unique_ptr<CPacket> packet(Frame);
    CStreamReservation stream = GetStream(sid, &Ip, &packet);
    if ( !stream )
    {
        // a call still waiting for a busy module is cancelled
        stream = g_Reflector.GetPromotedStream(sid, true, PROTOCOL_DMRPLUS, &Ip);
        if ( !stream || !stream->MatchInput(stream, sid, &Ip, &packet) )
        {
            return;
        }
    }

    CDmrplusEndedStream ended;
    ended.m_Stream = stream;
    ended.m_uiStreamId = sid;
    ended.m_Ip = Ip;
    ended.m_Module = ' ';
    ended.m_bDrained = false;
    ended.m_EndedTime.Now();
    for ( int i = 0; i < NB_OF_MODULES; i++ )
    {
        if ( g_Reflector.GetStream(g_Reflector.GetModuleLetter(i)) == stream.slot )
        {
            ended.m_Module = g_Reflector.GetModuleLetter(i);
        }
    }
    m_EndedStreams.push_back(std::move(ended));
}

CDmrplusEndedStream *CDmrplusProtocol::FindEndedStream(uint16 sid, const CIp &Ip)
{
    for ( auto &ended : m_EndedStreams )
    {
        if ( (ended.m_uiStreamId == sid) && (ended.m_Ip == Ip) )
        {
            return &ended;
        }
    }
    return NULL;
}

void CDmrplusProtocol::CloseDrainedStreams(void)
{
    for ( auto it = m_EndedStreams.begin(); it != m_EndedStreams.end(); )
    {
        const CStreamReservation stream = it->m_Stream;
        stream->Lock();
        const bool current = stream->AcceptsLocked(stream);
        // closed by the router after a timeout: wait until the slot is free.
        // An open slot with another reservation is a later stream
        const bool closing = !current && (it->m_EndedTime.DurationSinceNow() < DMRPLUS_ENDED_STREAM_TIMEOUT) &&
            (stream->IsOpen() ? (stream->ReservationLocked() == stream) : !stream->EchoClosed());
        stream->Unlock();
        if ( closing || (current && !it->m_bDrained) )
        {
            // still draining. Do not ask the transcoder stream here: the router
            // may just release it. If the last frame is lost, the timeout closes
            ++it;
            continue;
        }
        CDmrplusEndedStream ended = std::move(*it);
        it = m_EndedStreams.erase(it);
        if ( current )
        {
            g_Reflector.CloseStream(stream);
        }

        // now handle what this station has sent since. This can end in a new
        // entry at the end of the list, which then keeps the rest
        for ( auto &held : ended.m_Held )
        {
            if ( held.m_Header )
            {
                if ( g_GateKeeper.MayTransmit(held.m_Header->GetMyCallsign(), ended.m_Ip, PROTOCOL_DMRPLUS) )
                {
                    OnDvHeaderPacketIn(held.m_Header.release(), ended.m_Ip);
                }
            }
            else
            {
                CDvFramePacket *frames[3] = { held.m_Frames[0].release(), held.m_Frames[1].release(), held.m_Frames[2].release() };
                OnDvFramePacketsIn(frames, held.m_Module, ended.m_Ip);
            }
        }
    }
}

////////////////////////////////////////////////////////////////////////////////////////
// queue helper

// The client list of a module has changed: read it again before the next packet.
void CDmrplusProtocol::InvalidateClientCache(char module)
{
    const int iModId = g_Reflector.GetModuleIndex(module);
    if ( iModId >= 0 && iModId < NB_OF_MODULES )
    {
        std::lock_guard<std::mutex> lock(m_ClientCache[iModId].m_Mutex);
        m_ClientCache[iModId].m_bInitialized = false;
    }
}

void CDmrplusProtocol::RefreshClientCache(int iModId)
{
    // bounds check
    if ( iModId < 0 || iModId >= NB_OF_MODULES )
    {
        return;
    }

    // Check freshness under cache lock, release before acquiring Clients lock
    {
        std::lock_guard<std::mutex> lock(m_ClientCache[iModId].m_Mutex);
        if ( m_ClientCache[iModId].m_bInitialized &&
             m_ClientCache[iModId].m_LastRefresh.DurationSinceNow() < DMRPLUS_CLIENT_CACHE_REFRESH_INTERVAL )
        {
            return;  // Cache is still fresh
        }
    }

    // Scan clients WITHOUT holding cache lock
    // The active talker stays listed: SendToModuleClients excludes the sender
    // of each packet, and the talker must hear a reply right after it stops.
    char moduleId = 'A' + iModId;
    std::vector<CIp> freshIps;

    CClients *clients = g_Reflector.GetClients();
    int index = -1;
    CClient *client = NULL;
    while ( (client = clients->FindNextClient(PROTOCOL_DMRPLUS, &index)) != NULL )
    {
        if ( client->GetReflectorModule() == moduleId )
        {
            freshIps.push_back(client->GetIp());
        }
    }
    g_Reflector.ReleaseClients();

    // Write results under cache lock
    std::lock_guard<std::mutex> lock(m_ClientCache[iModId].m_Mutex);
    m_ClientCache[iModId].m_ClientIps.swap(freshIps);
    m_ClientCache[iModId].m_LastRefresh.Now();
    m_ClientCache[iModId].m_bInitialized = true;
}

void CDmrplusProtocol::SendToModuleClients(int iModId, const CBuffer &buffer, uint16 streamId)
{
    // bounds check
    if ( iModId < 0 || iModId >= NB_OF_MODULES )
    {
        return;
    }

    // refresh cache if needed
    RefreshClientCache(iModId);

    // send to cached clients (cache mutex is TX-thread-only, safe to hold during sends)
    const auto &cache = m_StreamsCache[iModId];
    const bool hasOwner = cache.m_Owner != CDmrplusStreamCacheItem::None && cache.m_uiOutboundStreamId == streamId;
    const bool collision = hasOwner && cache.m_Owner == CDmrplusStreamCacheItem::Collision;
    const CIp senderIp(&cache.m_dvHeader.GetOrigin().endpoint);     // used on a same-SID collision only
    std::lock_guard<std::mutex> lock(m_ClientCache[iModId].m_Mutex);
    for ( const CIp &ip : m_ClientCache[iModId].m_ClientIps )
    {
        // skip the stream owner to prevent audio echo back to transmitter
        if ( (hasOwner && cache.m_OwnerIp == ip) || (collision && senderIp == ip) )
        {
            continue;
        }
        m_Socket.SendVoice(buffer, ip);
    }
}

void CDmrplusProtocol::HandleQueue(void)
{
    // drain queue quickly while holding lock
    std::vector<CPacket *> packets;
    packets.reserve(100);

    m_Queue.Lock();
    while ( !m_Queue.empty() )
    {
        packets.push_back(m_Queue.front());
        m_Queue.pop();
    }
    m_Queue.Unlock();

    // process packets without holding queue lock
    for ( size_t i = 0; i < packets.size(); i++ )
    {
        CPacket *packet = packets[i];

        // get our sender's id
        int iModId = g_Reflector.GetModuleIndex(packet->GetModuleId());

        // bounds check
        if ( iModId < 0 || iModId >= NB_OF_MODULES )
        {
            delete packet;
            continue;
        }

        // encode
        CBuffer buffer;

        // check if it's header
        if ( packet->IsDvHeader() )
        {
            // update local stream cache
            // this relies on queue feeder setting valid module id
            m_StreamsCache[iModId].m_dvHeader = CDvHeaderPacket((const CDvHeaderPacket &)*packet);
            m_StreamsCache[iModId].m_uiSeqId = 4;
            m_StreamsCache[iModId].m_uiOutboundStreamId = packet->GetStreamId();
            m_StreamsCache[iModId].m_uiWaiting = 0;
            m_StreamsCache[iModId].m_bEnded = false;
            // capture stream owner IP for send-time exclusion
            // (cached header, just stored above, carries the sender's stamp)
            auto &cache = m_StreamsCache[iModId];
            const auto &origin = cache.m_dvHeader.GetOrigin();
            const bool stamped = origin.hasOwner && origin.generation &&
                origin.module == packet->GetModuleId() && origin.streamId == packet->GetStreamId();
            cache.m_Owner = CDmrplusStreamCacheItem::None;
            CPacketStream *stream = g_Reflector.GetStream(packet->GetModuleId());
            if ( stream != NULL )
            {
                stream->Lock();
                if ( stream->IsOpen() && stream->GetStreamId() == packet->GetStreamId() )
                {
                    const CIp *ownerIp = stream->GetOwnerIp();
                    if ( ownerIp != NULL )
                    {
                        cache.m_OwnerIp = *ownerIp;
                        cache.m_Owner = CDmrplusStreamCacheItem::Live;
                        // A successor reused this SID before our header was
                        // consumed. Exclude both it and the stamped sender.
                        if ( stamped && stream->ReservationLocked().generation != origin.generation &&
                             !(*ownerIp == CIp(&origin.endpoint)) )
                            cache.m_Owner = CDmrplusStreamCacheItem::Collision;
                    }
                }
                stream->Unlock();
            }
            if ( stamped && cache.m_Owner == CDmrplusStreamCacheItem::None )
            {
                // The opening has retired. Still never send it to its sender.
                *cache.m_OwnerIp.GetSockAddr() = origin.endpoint;
                cache.m_Owner = CDmrplusStreamCacheItem::SenderOnly;
            }

            // encode it
            EncodeDvHeaderPacket((const CDvHeaderPacket &)*packet, &buffer);
        }
        else if ( packet->IsLastPacket() )
        {
            auto &cache = m_StreamsCache[iModId];

            // send the voice still waiting, and the voice of the last frame if it
            // has any. The rest of the packet is silence. A last frame in the
            // third position completes the packet as before, whatever it holds.
            const bool opened = !cache.m_bEnded && (cache.m_uiOutboundStreamId == packet->GetStreamId());
            const bool complete = (cache.m_uiWaiting == 2) && (packet->GetDmrPacketSubid() == 3);
            const bool speech = complete || (opened && HasFinalVoice((const CDvFramePacket &)*packet));
            if ( (cache.m_uiWaiting > 0) || speech )
            {
                CBuffer voice;
                const uint8 sync[7] = { 0 };
                const CDvFramePacket pad(g_DmrSilence, sync, packet->GetStreamId(), 0, 3);
                const CDvFramePacket *frames[3] = { &pad, &pad, &pad };
                if ( cache.m_uiWaiting > 0 ) frames[0] = &cache.m_dvFrame0;
                if ( cache.m_uiWaiting > 1 ) frames[1] = &cache.m_dvFrame1;
                if ( speech ) frames[cache.m_uiWaiting] = (const CDvFramePacket *)packet;
                EncodeDvPacket(cache.m_dvHeader, *frames[0], *frames[1], *frames[2], cache.m_uiSeqId, &voice);
                cache.m_uiSeqId = GetNextSeqId(cache.m_uiSeqId);
                cache.m_uiWaiting = 0;
                SendToModuleClients(iModId, voice, packet->GetStreamId());
            }

            // then one ending per header
            if ( !cache.m_bEnded && (cache.m_uiOutboundStreamId == packet->GetStreamId()) )
            {
                EncodeDvLastPacket(cache.m_dvHeader, cache.m_uiSeqId, &buffer);
                cache.m_uiSeqId = GetNextSeqId(cache.m_uiSeqId);
                cache.m_bEnded = true;
            }

            // one of our own streams has passed the transcoder. The header before
            // this last frame tells which one: the next call of a station has the
            // same stream id, but never the same generation
            for ( auto &ended : m_EndedStreams )
            {
                ended.m_bDrained |= (ended.m_Stream.generation == cache.m_dvHeader.GetOrigin().generation) &&
                                    (ended.m_uiStreamId == packet->GetStreamId()) &&
                                    (ended.m_Module == packet->GetModuleId());
            }
        }
        else
        {
            // update local stream cache or send triplet when needed
            switch ( packet->GetDmrPacketSubid() )
            {
                case 1:
                    m_StreamsCache[iModId].m_dvFrame0 = CDvFramePacket((const CDvFramePacket &)*packet);
                    m_StreamsCache[iModId].m_uiWaiting = 1;
                    break;
                case 2:
                    m_StreamsCache[iModId].m_dvFrame1 = CDvFramePacket((const CDvFramePacket &)*packet);
                    m_StreamsCache[iModId].m_uiWaiting = 2;
                    break;
                case 3:
                    EncodeDvPacket(
                                   m_StreamsCache[iModId].m_dvHeader,
                                   m_StreamsCache[iModId].m_dvFrame0,
                                   m_StreamsCache[iModId].m_dvFrame1,
                                   (const CDvFramePacket &)*packet,
                                   m_StreamsCache[iModId].m_uiSeqId,
                                   &buffer);
                    m_StreamsCache[iModId].m_uiSeqId = GetNextSeqId(m_StreamsCache[iModId].m_uiSeqId);
                    m_StreamsCache[iModId].m_uiWaiting = 0;
                    break;
                default:
                    break;
            }

        }

        // send it
        if ( buffer.size() > 0 )
        {
            SendToModuleClients(iModId, buffer, packet->GetStreamId());
        }

        // done
        delete packet;
    }
}


////////////////////////////////////////////////////////////////////////////////////////
// keepalive helpers

void CDmrplusProtocol::HandleKeepalives(void)
{
    // DMRplus protocol keepalive request is client tasks
    // here, just check that all clients are still alive
    // and disconnect them if not
    
    // iterate on clients
    CClients *clients = g_Reflector.GetClients();
    int index = -1;
    CClient *client = NULL;
    std::vector<CClient *> toRemove;
    while ( (client = clients->FindNextClient(PROTOCOL_DMRPLUS, &index)) != NULL )
    {
        // is this client busy ?
        if ( client->IsAMaster() )
        {
            // yes, just tickle it
            client->Alive();
        }
        // check it's still with us
        else if ( !client->IsAlive() )
        {
            // no, disconnect
            //CBuffer disconnect;
            //EncodeDisconnectPacket(&disconnect, client);
            //m_Socket.Send(disconnect, client->GetIp());

            // collect for removal after loop
            std::cout << "DMRplus client " << client->GetCallsign() << " keepalive timeout" << std::endl;
            toRemove.push_back(client);
        }

    }
    for ( size_t i = 0; i < toRemove.size(); i++ )
    {
        InvalidateClientCache(toRemove[i]->GetReflectorModule());
        clients->RemoveClient(toRemove[i]);
    }
    g_Reflector.ReleaseClients();
}

////////////////////////////////////////////////////////////////////////////////////////
// packet decoding helpers

bool CDmrplusProtocol::IsValidConnectPacket(const CBuffer &Buffer, CCallsign *callsign, char *reflectormodule, const CIp &Ip)
{
    bool valid = false;
    if ( Buffer.size() == 31 )
    {
        char sz[9];
        ::memcpy(sz, Buffer.data(), 8);
        sz[8] = 0;
        uint32 dmrid = atoi(sz);
        callsign->SetDmrid(dmrid, true);
        callsign->SetModule(DMRPLUS_MODULE_ID);
        ::memcpy(sz, &Buffer.data()[8], 4);
        sz[4] = 0;
        *reflectormodule = DmrDstIdToModule(atoi(sz));
        // Allow ' ' for reflectormodule — DMR Plus uses the same packet format
        // for both connect and keepalive. Keepalives may carry a TG that doesn't
        // map to a valid module. The module is validated downstream for new links.
        valid = (callsign->IsValid() && (std::isupper(*reflectormodule) || (*reflectormodule == ' ')) );
        if ( !valid)
        {
            std::cout << "DMRplus connect packet from IP address " << Ip << " / unrecognized id " << (int)callsign->GetDmrid()  << std::endl;
        }
    }
    return valid;
}

// Reflector 4000 is the unlink request. Equipment may use other numbers without
// a module in its keepalives, so only this one ends a link.
bool CDmrplusProtocol::IsUnlinkRequest(const CBuffer &Buffer) const
{
    return (Buffer.size() == 31) && (::memcmp(&Buffer.data()[8], "4000", 4) == 0);
}

bool CDmrplusProtocol::IsValidDisconnectPacket(const CBuffer &Buffer, CCallsign *callsign, char *reflectormodule)
{
    bool valid = false;
    if ( Buffer.size() == 32 )
    {
        char sz[9];
        ::memcpy(sz, Buffer.data(), 8);
        sz[8] = 0;
        uint32 dmrid = atoi(sz);
        callsign->SetDmrid(dmrid, true);
        callsign->SetModule(DMRPLUS_MODULE_ID);
        *reflectormodule = Buffer.data()[11] - '0' + 'A';
        valid = (callsign->IsValid() && std::isupper(*reflectormodule));
    }
    return valid;
}

bool CDmrplusProtocol::IsValidDvHeaderPacket(const CIp &Ip, const CBuffer &Buffer, CDvHeaderPacket **Header)
{
    bool valid = false;
    *Header = NULL;

    uint8 uiPacketType = Buffer.data()[8];
    if ( (Buffer.size() == 72)  && ( uiPacketType == 2 ) )
    {
        // frame details
        uint8 uiSlot = (Buffer.data()[16] == 0x22) ? DMR_SLOT2 : DMR_SLOT1;
        uint8 uiCallType = (Buffer.data()[62] == 1) ? DMR_GROUP_CALL : DMR_PRIVATE_CALL;
        uint8 uiColourCode = Buffer.data()[20] & 0x0F;
        if ( (uiSlot == DMRPLUS_REFLECTOR_SLOT) && (uiCallType == DMR_GROUP_CALL) && (uiColourCode == DMRPLUS_REFLECTOR_COLOUR) )
        {
            // more frames details
            //uint8 uiSeqId = Buffer.data()[4];
            //uint8 uiVoiceSeq = (Buffer.data()[18] & 0x0F) - 7; // aka slot type
            uint32 uiDstId; ::memcpy(&uiDstId, &Buffer.data()[64], sizeof(uint32)); uiDstId &= 0x00FFFFFF;
            uint32 uiSrcId; ::memcpy(&uiSrcId, &Buffer.data()[68], sizeof(uint32)); uiSrcId &= 0x00FFFFFF;

            // build DVHeader
            // RPT1 uses caller's callsign + 'B' — D-Star hotspot convention.
            // See cnxdnprotocol.cpp for the rationale.
            CCallsign csMY =  CCallsign("", uiSrcId);
            CCallsign rpt1 = CCallsign("", uiSrcId);
            rpt1.SetModule('B');
            CCallsign rpt2 = m_ReflectorCallsign;
            rpt2.SetModule(DmrDstIdToModule(uiDstId));
            uint32 uiStreamId = IpToStreamId(Ip);
            
            // and packet
            *Header = new CDvHeaderPacket(uiSrcId, CCallsign("CQCQCQ"), rpt1, rpt2, uiStreamId, 0, 0);
            valid = (*Header)->IsValid();
            if ( !valid )
            {
                if ( DmrDstIdToModule(uiDstId) == ' ' )
                    std::cout << "DMRplus voice packet dropped: invalid TG " << uiDstId << " from DMR ID " << uiSrcId << std::endl;
                delete *Header;
                *Header = NULL;
            }
        }
    }
    // done
    return valid;
}

bool CDmrplusProtocol::IsValidDvFramePacket(const CIp &Ip, const CBuffer &Buffer, CDvFramePacket **frames, char *module)
{
    bool valid = false;
    frames[0] = NULL;
    frames[1] = NULL;
    frames[2] = NULL;
    *module = ' ';
    
    uint8 uiPacketType = Buffer.data()[8];
    if ( (Buffer.size() == 72)  && ((uiPacketType == 1) || (uiPacketType == 3)) )
    {
        // frame details
        uint8 uiSlot = (Buffer.data()[16] == 0x22) ? DMR_SLOT2 : DMR_SLOT1;
        uint8 uiCallType = (Buffer.data()[62] == 1) ? DMR_GROUP_CALL : DMR_PRIVATE_CALL;
        uint8 uiColourCode = Buffer.data()[20] & 0x0F;
        if ( (uiSlot == DMRPLUS_REFLECTOR_SLOT) && (uiCallType == DMR_GROUP_CALL) && (uiColourCode == DMRPLUS_REFLECTOR_COLOUR) )
        {
            // more frames details
            //uint8 uiSeqId = Buffer.data()[4];
            uint8 uiVoiceSeq = (Buffer.data()[18] & 0x0F) - 7; // aka slot type
            uint32 uiDstId; ::memcpy(&uiDstId, &Buffer.data()[64], sizeof(uint32)); uiDstId &= 0x00FFFFFF;
            *module = DmrDstIdToModule(uiDstId);
            //uint32 uiSrcId = *(uint32 *)(&Buffer.data()[68]) & 0x00FFFFFF;
        
            // crack payload
            uint8 dmrframe[34];
            uint8 dmr3ambe[27];
            uint8 dmrambe[9];
            uint8 dmrsync[7];
            // get the 33 bytes ambe. They are sent as 17 swapped pairs, so the
            // last one is the second byte of its pair
            memcpy(dmrframe, &(Buffer.data()[26]), 34);
            // handle endianess
            SwapEndianess(dmrframe, sizeof(dmrframe));
            // extract the 3 ambe frames
            memcpy(dmr3ambe, dmrframe, 14);
            dmr3ambe[13] &= 0xF0;
            dmr3ambe[13] |= (dmrframe[19] & 0x0F);
            memcpy(&dmr3ambe[14], &dmrframe[20], 13);
            // extract sync
            dmrsync[0] = dmrframe[13] & 0x0F;
            ::memcpy(&dmrsync[1], &dmrframe[14], 5);
            dmrsync[6] = dmrframe[19] & 0xF0;
            
            // an ending normally carries a DMR data burst (terminator with link
            // control) and no voice. Its slot type is no voice sequence either:
            // let the stream number the frames
            if ( uiPacketType == 3 )
            {
                if ( (::memcmp(dmrsync, g_DmrSyncBSData, sizeof(dmrsync)) == 0) ||
                     (::memcmp(dmrsync, g_DmrSyncMSData, sizeof(dmrsync)) == 0) )
                {
                    for ( int i = 0; i < 3; i++ )
                    {
                        ::memcpy(&dmr3ambe[i*9], g_DmrSilence, sizeof(g_DmrSilence));
                    }
                }
                if ( uiVoiceSeq > 5 )
                {
                    uiVoiceSeq = 0xFF;
                }
            }
            
            // and create 3 dv frames
            uint32 uiStreamId = IpToStreamId(Ip);
            // frame1
            memcpy(dmrambe, &dmr3ambe[0], 9);
            frames[0] = new CDvFramePacket(dmrambe, dmrsync, uiStreamId, uiVoiceSeq, 1);
            
            // frame2
            memcpy(dmrambe, &dmr3ambe[9], 9);
            frames[1] = new CDvFramePacket(dmrambe, dmrsync, uiStreamId, uiVoiceSeq, 2);
            
            // frame3
            memcpy(dmrambe, &dmr3ambe[18], 9);
            if ( uiPacketType == 3 )
            {
                frames[2] = new CDvLastFramePacket(dmrambe, dmrsync, uiStreamId, uiVoiceSeq, 3);
            }
            else
            {
                frames[2] = new CDvFramePacket(dmrambe, dmrsync, uiStreamId, uiVoiceSeq, 3);
            }
            
            // check
            valid = true;
        }
    }
    
    // done
    return valid;
}


////////////////////////////////////////////////////////////////////////////////////////
// packet encoding helpers

void CDmrplusProtocol::EncodeConnectAckPacket(CBuffer *Buffer)
{
    uint8 tag[] = { 'A','C','K',' ','O','K',0x0A,0x00 };
    Buffer->Set(tag, sizeof(tag));
}

void CDmrplusProtocol::EncodeConnectNackPacket(CBuffer *Buffer)
{
    uint8 tag[] = { 'N','A','K',' ','O','K',0x0A,0x00 };
    Buffer->Set(tag, sizeof(tag));
}

bool CDmrplusProtocol::EncodeDvHeaderPacket(const CDvHeaderPacket &Packet, CBuffer *Buffer) const
{
    uint8 tag[]	= { 0x00,0x00,0x00,0x00,0x02,0x00,0x00,0x00,0x02,
        0x00,0x05,0x01,0x02,0x00,0x00,0x00  } ;
    Buffer->Set(tag, sizeof(tag));
    
    // uiSeqId
    //Buffer->ReplaceAt(4, 2);
    // uiPktType
    //Buffer->ReplaceAt(8, 2);
    // uiSlot
    Buffer->Append((uint16)((DMRPLUS_REFLECTOR_SLOT == DMR_SLOT1) ? 0x1111 : 0x2222));
    // uiSlotType
    Buffer->Append((uint16)0xEEEE);
    // uiColourCode
    uint8 uiColourCode = DMRPLUS_REFLECTOR_COLOUR | (DMRPLUS_REFLECTOR_COLOUR << 4);
    Buffer->Append((uint8)uiColourCode);
    Buffer->Append((uint8)uiColourCode);
    // uiFrameType
    Buffer->Append((uint16)0x1111);
    // reserved
    Buffer->Append((uint16)0x0000);
    // payload
    uint32 uiSrcId = Packet.GetMyCallsign().GetDmrid()  & 0x00FFFFFF;
    uint32 uiDstId = ModuleToDmrDestId(Packet.GetRpt2Module()) & 0x00FFFFFF;
    Buffer->Append((uint8)0x00, 34);
    Buffer->ReplaceAt(36, HIBYTE(HIWORD(uiSrcId)));
    Buffer->ReplaceAt(38, LOBYTE(HIWORD(uiSrcId)));
    Buffer->ReplaceAt(40, HIBYTE(LOWORD(uiSrcId)));
    Buffer->ReplaceAt(42, LOBYTE(LOWORD(uiSrcId)));
    
    // reserved
    Buffer->Append((uint16)0x0000);
    // uiCallType
    Buffer->Append((uint8)0x01);
    // reserved
    Buffer->Append((uint8)0x00);
    // uiDstId
    Buffer->Append(uiDstId);
    // uiSrcId
    Buffer->Append(uiSrcId);
    
    // done
    return true;
}

void CDmrplusProtocol::EncodeDvPacket
    (const CDvHeaderPacket &Header,
     const CDvFramePacket &DvFrame0, const CDvFramePacket &DvFrame1, const CDvFramePacket &DvFrame2,
     uint8 seqid, CBuffer *Buffer) const
 {
     
     uint8 tag[]	= { 0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x01,
                        0x00,0x05,0x01,0x02,0x00,0x00,0x00  } ;
     Buffer->Set(tag, sizeof(tag));
     
     // uiSeqId
     Buffer->ReplaceAt(4, seqid);
     // uiPktType
     //Buffer->ReplaceAt(8, 1);
     // uiSlot
     Buffer->Append((uint16)((DMRPLUS_REFLECTOR_SLOT == DMR_SLOT1) ? 0x1111 : 0x2222));
     // uiVoiceSeq
     uint8 uiVoiceSeq = (DvFrame0.GetDmrPacketId() + 7) | ((DvFrame0.GetDmrPacketId() + 7) << 4);
     Buffer->Append((uint8)uiVoiceSeq);
     Buffer->Append((uint8)uiVoiceSeq);
     // uiColourCode
     uint8 uiColourCode = DMRPLUS_REFLECTOR_COLOUR | (DMRPLUS_REFLECTOR_COLOUR << 4);
     Buffer->Append((uint8)uiColourCode);
     Buffer->Append((uint8)uiColourCode);
     // uiFrameType
     Buffer->Append((uint16)0x1111);
     // reserved
     Buffer->Append((uint16)0x0000);
     
     // payload
     uint32 uiSrcId = Header.GetMyCallsign().GetDmrid()  & 0x00FFFFFF;
     uint32 uiDstId = ModuleToDmrDestId(Header.GetRpt2Module()) & 0x00FFFFFF;
     // frame0
     Buffer->ReplaceAt(26, DvFrame0.GetAmbePlus(), 9);
     // 1/2 frame1
     Buffer->ReplaceAt(35, DvFrame1.GetAmbePlus(), 5);
     Buffer->ReplaceAt(39, (uint8)(Buffer->at(39) & 0xF0));
     // 1/2 frame1
     Buffer->ReplaceAt(45, DvFrame1.GetAmbePlus()+4, 5);
     Buffer->ReplaceAt(45, (uint8)(Buffer->at(45) & 0x0F));
     // frame2
     Buffer->ReplaceAt(50, DvFrame2.GetAmbePlus(), 9);

     // sync or embedded signaling
     ReplaceEMBInBuffer(Buffer, DvFrame0.GetDmrPacketId());

     // reserved
     Buffer->Append((uint16)0x0000);
     Buffer->Append((uint8)0x00);
     // uiCallType
     Buffer->Append((uint8)0x01);
     // reserved
     Buffer->Append((uint8)0x00);
     // uiDstId
     Buffer->Append(uiDstId);
     // uiSrcId
     Buffer->Append(uiSrcId);

     // handle indianess
     SwapEndianess(&(Buffer->data()[26]), 34);
}


// Terminator with link control, in the format sent by DMRPlus equipment
void CDmrplusProtocol::EncodeDvLastPacket
    (const CDvHeaderPacket &Header, uint8 seqid, CBuffer *Buffer) const
{
    uint8 tag[]	= { 0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x03,
        0x00,0x05,0x01,0x02,0x00,0x00,0x00  } ;
    Buffer->Set(tag, sizeof(tag));

    // uiSeqId
    Buffer->ReplaceAt(4, seqid);
    // uiSlot
    Buffer->Append((uint16)((DMRPLUS_REFLECTOR_SLOT == DMR_SLOT1) ? 0x1111 : 0x2222));
    // uiSlotType
    Buffer->Append((uint16)0x2222);
    // uiColourCode
    uint8 uiColourCode = DMRPLUS_REFLECTOR_COLOUR | (DMRPLUS_REFLECTOR_COLOUR << 4);
    Buffer->Append((uint8)uiColourCode);
    Buffer->Append((uint8)uiColourCode);
    // uiFrameType
    Buffer->Append((uint16)0x0000);
    // reserved
    Buffer->Append((uint16)0x0000);

    // payload
    uint32 uiSrcId = Header.GetMyCallsign().GetDmrid()  & 0x00FFFFFF;
    uint32 uiDstId = ModuleToDmrDestId(Header.GetRpt2Module()) & 0x00FFFFFF;
    AppendTerminatorLCToBuffer(Buffer, uiSrcId);

    // reserved
    Buffer->Append((uint16)0x0000);
    // uiCallType
    Buffer->Append((uint8)0x01);
    // reserved
    Buffer->Append((uint8)0x00);
    // uiDstId
    Buffer->Append(uiDstId);
    // uiSrcId
    Buffer->Append(uiSrcId);

    // handle indianess
    SwapEndianess(&(Buffer->data()[26]), 34);
}

void CDmrplusProtocol::SwapEndianess(uint8 *buffer, int len) const
{
    for ( int i = 0; i + 1 < len; i += 2 )
    {
        uint8 t = buffer[i];
        buffer[i] = buffer[i+1];
        buffer[i+1] = t;
    }
}


////////////////////////////////////////////////////////////////////////////////////////
// SeqId helper

uint8 CDmrplusProtocol::GetNextSeqId(uint8 uiSeqId) const
{
    return (uiSeqId + 1) & 0xFF;
}

////////////////////////////////////////////////////////////////////////////////////////
// DestId to Module helper

char CDmrplusProtocol::DmrDstIdToModule(uint32 tg) const
{
    // is it a 4xxx ?
    if ( (tg >= 4001) && (tg <= (4000 + NB_OF_MODULES)) )
    {
        return ((char)(tg - 4001) + 'A');
    }
    return ' ';
}

uint32 CDmrplusProtocol::ModuleToDmrDestId(char m) const
{
    return (uint32)(m - 'A')+4001;
}

////////////////////////////////////////////////////////////////////////////////////////
// Buffer & LC helpers

void CDmrplusProtocol::AppendVoiceLCToBuffer(CBuffer *buffer, uint32 uiSrcId) const
{
    uint8 payload[34];
    
    // fill payload
    CBPTC19696 bptc;
    ::memset(payload, 0, sizeof(payload));
    // LC data
    uint8 lc[12];
    {
        ::memset(lc, 0, sizeof(lc));
        // uiDstId = TG9
        lc[5] = 9;
        // uiSrcId
        lc[6] = (uint8)LOBYTE(HIWORD(uiSrcId));
        lc[7] = (uint8)HIBYTE(LOWORD(uiSrcId));
        lc[8] = (uint8)LOBYTE(LOWORD(uiSrcId));
        // parity
        uint8 parity[4];
        CRS129::encode(lc, 9, parity);
        lc[9]  = parity[2] ^ DMR_VOICE_LC_HEADER_CRC_MASK;
        lc[10] = parity[1] ^ DMR_VOICE_LC_HEADER_CRC_MASK;
        lc[11] = parity[0] ^ DMR_VOICE_LC_HEADER_CRC_MASK;
    }
    // sync
    ::memcpy(payload+13, g_DmrSyncBSData, sizeof(g_DmrSyncBSData));
    // slot type
    {
        // slot type
        uint8 slottype[3];
        ::memset(slottype, 0, sizeof(slottype));
        slottype[0]  = (DMRPLUS_REFLECTOR_COLOUR << 4) & 0xF0;
        slottype[0] |= (DMR_DT_VOICE_LC_HEADER  << 0) & 0x0FU;
        CGolay2087::encode(slottype);
        payload[12U] = (payload[12U] & 0xC0U) | ((slottype[0U] >> 2) & 0x3FU);
        payload[13U] = (payload[13U] & 0x0FU) | ((slottype[0U] << 6) & 0xC0U) | ((slottype[1U] >> 2) & 0x30U);
        payload[19U] = (payload[19U] & 0xF0U) | ((slottype[1U] >> 2) & 0x0FU);
        payload[20U] = (payload[20U] & 0x03U) | ((slottype[1U] << 6) & 0xC0U) | ((slottype[2U] >> 2) & 0x3CU);
        
    }
    // and encode
    bptc.encode(lc, payload);
    
    // and append
    buffer->Append(payload, sizeof(payload));
}

void CDmrplusProtocol::AppendTerminatorLCToBuffer(CBuffer *buffer, uint32 uiSrcId) const
{
    // 33 bytes and the unused half of the last swapped pair
    uint8 payload[34];

    // fill payload
    CBPTC19696 bptc;
    ::memset(payload, 0, sizeof(payload));
    // LC data
    uint8 lc[12];
    {
        ::memset(lc, 0, sizeof(lc));
        // uiDstId = TG9
        lc[5] = 9;
        // uiSrcId
        lc[6] = (uint8)LOBYTE(HIWORD(uiSrcId));
        lc[7] = (uint8)HIBYTE(LOWORD(uiSrcId));
        lc[8] = (uint8)LOBYTE(LOWORD(uiSrcId));
        // parity
        uint8 parity[4];
        CRS129::encode(lc, 9, parity);
        lc[9]  = parity[2] ^ DMR_TERMINATOR_WITH_LC_CRC_MASK;
        lc[10] = parity[1] ^ DMR_TERMINATOR_WITH_LC_CRC_MASK;
        lc[11] = parity[0] ^ DMR_TERMINATOR_WITH_LC_CRC_MASK;
    }
    // sync
    ::memcpy(payload+13, g_DmrSyncBSData, sizeof(g_DmrSyncBSData));
    // slot type
    {
        uint8 slottype[3];
        ::memset(slottype, 0, sizeof(slottype));
        slottype[0]  = (DMRPLUS_REFLECTOR_COLOUR << 4) & 0xF0;
        slottype[0] |= (DMR_DT_TERMINATOR_WITH_LC  << 0) & 0x0FU;
        CGolay2087::encode(slottype);
        payload[12U] = (payload[12U] & 0xC0U) | ((slottype[0U] >> 2) & 0x3FU);
        payload[13U] = (payload[13U] & 0x0FU) | ((slottype[0U] << 6) & 0xC0U) | ((slottype[1U] >> 2) & 0x30U);
        payload[19U] = (payload[19U] & 0xF0U) | ((slottype[1U] >> 2) & 0x0FU);
        payload[20U] = (payload[20U] & 0x03U) | ((slottype[1U] << 6) & 0xC0U) | ((slottype[2U] >> 2) & 0x3CU);
    }
    // and encode
    bptc.encode(lc, payload);

    // and append
    buffer->Append(payload, sizeof(payload));
}

void CDmrplusProtocol::ReplaceEMBInBuffer(CBuffer *buffer, uint8 uiDmrPacketId) const
{
    // voice packet A ?
    if ( uiDmrPacketId == 0 )
    {
        // sync
        buffer->ReplaceAt(39, (uint8)(buffer->at(39) | (g_DmrSyncBSVoice[0] & 0x0F)));
        buffer->ReplaceAt(40, g_DmrSyncBSVoice+1, 5);
        buffer->ReplaceAt(45, (uint8)(buffer->at(45) | (g_DmrSyncBSVoice[6] & 0xF0)));
    }
    // voice packet B,C,D,E ?
    else if ( (uiDmrPacketId >= 1) && (uiDmrPacketId <= 4 ) )
    {
        // EMB LC
        uint8 emb[2];
        emb[0]  = (DMRPLUS_REFLECTOR_COLOUR << 4) & 0xF0;
        //emb[0] |= PI ? 0x08U : 0x00;
        //emb[0] |= (LCSS << 1) & 0x06;
        emb[1]  = 0x00;
        // encode
        CQR1676::encode(emb);
        // and append
        buffer->ReplaceAt(39, (uint8)((buffer->at(39) & 0xF0) | ((emb[0U] >> 4) & 0x0F)));
        buffer->ReplaceAt(40, (uint8)((buffer->at(40) & 0x0F) | ((emb[0U] << 4) & 0xF0)));
        buffer->ReplaceAt(40, (uint8)(buffer->at(40) & 0xF0));
        buffer->ReplaceAt(41, (uint8)0);
        buffer->ReplaceAt(42, (uint8)0);
        buffer->ReplaceAt(43, (uint8)0);
        buffer->ReplaceAt(44, (uint8)(buffer->at(44) & 0x0F));
        buffer->ReplaceAt(44, (uint8)((buffer->at(44) & 0xF0) | ((emb[1U] >> 4) & 0x0F)));
        buffer->ReplaceAt(45, (uint8)((buffer->at(45) & 0x0F) | ((emb[1U] << 4) & 0xF0)));
    }
    // voice packet F
    else
    {
        // NULL
        uint8 emb[2];
        emb[0]  = (DMRPLUS_REFLECTOR_COLOUR << 4) & 0xF0;
        //emb[0] |= PI ? 0x08U : 0x00;
        //emb[0] |= (LCSS << 1) & 0x06;
        emb[1]  = 0x00;
        // encode
        CQR1676::encode(emb);
        // and append
        buffer->ReplaceAt(39, (uint8)((buffer->at(39) & 0xF0) | ((emb[0U] >> 4) & 0x0F)));
        buffer->ReplaceAt(40, (uint8)((buffer->at(40) & 0x0F) | ((emb[0U] << 4) & 0xF0)));
        buffer->ReplaceAt(40, (uint8)(buffer->at(40) & 0xF0));
        buffer->ReplaceAt(41, (uint8)0);
        buffer->ReplaceAt(42, (uint8)0);
        buffer->ReplaceAt(43, (uint8)0);
        buffer->ReplaceAt(44, (uint8)(buffer->at(44) & 0x0F));
        buffer->ReplaceAt(44, (uint8)((buffer->at(44) & 0xF0) | ((emb[1U] >> 4) & 0x0F)));
        buffer->ReplaceAt(45, (uint8)((buffer->at(45) & 0x0F) | ((emb[1U] << 4) & 0xF0)));
    }
}

////////////////////////////////////////////////////////////////////////////////////////
// uiStreamId helpers


// uiStreamId helpers
uint32 CDmrplusProtocol::IpToStreamId(const CIp &ip) const
{
    return ip.GetAddr() ^ (uint32)(MAKEDWORD(ip.GetPort(), ip.GetPort()));
}
