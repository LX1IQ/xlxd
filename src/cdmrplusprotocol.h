//
//  cdmrplusprotocol.h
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

#ifndef cdmrplusprotocol_h
#define cdmrplusprotocol_h

#include <list>
#include <memory>
#include <vector>
#include <mutex>
#include "ctimepoint.h"
#include "cprotocol.h"
#include "cdvheaderpacket.h"
#include "cdvframepacket.h"
#include "cdvlastframepacket.h"

////////////////////////////////////////////////////////////////////////////////////////
// define

// DMR Plus Module ID
#define DMRPLUS_MODULE_ID       'B'

// Packets kept while the previous stream of the same station drains (3 seconds)
#define DMRPLUS_MAX_HELD_PACKETS                50

// Longest wait for another thread to close an ended stream, in seconds. The
// stream timeout and the drain limit of the reflector end earlier.
#define DMRPLUS_ENDED_STREAM_TIMEOUT            5.0

// Largest step from one packet to the next voice packet or ending. Two lost
// packets in a row are allowed. A larger step may belong to a late packet of an
// earlier transmission.
#define DMRPLUS_MAX_SEQUENCE_STEP               3

// A station silent for longer, in seconds, is forgotten
#define DMRPLUS_SEQUENCE_TIMEOUT                5.0

// Client cache refresh interval in seconds
#define DMRPLUS_CLIENT_CACHE_REFRESH_INTERVAL   1.0

////////////////////////////////////////////////////////////////////////////////////////
// class

class CDmrplusStreamCacheItem
{
public:
    CDmrplusStreamCacheItem()     { m_uiSeqId = 0x77; m_uiOutboundStreamId = 0; m_Owner = None; m_uiWaiting = 0; m_bEnded = true; }
    ~CDmrplusStreamCacheItem()    {}

    CDvHeaderPacket m_dvHeader;
    CDvFramePacket  m_dvFrame0;
    CDvFramePacket  m_dvFrame1;

    uint8   m_uiSeqId;
    uint16  m_uiOutboundStreamId;
    CIp     m_OwnerIp;
    enum Owner : uint8 { None, SenderOnly, Live, Collision } m_Owner;
    uint8   m_uiWaiting;        // voice frames cached for the next packet (0..2)
    bool    m_bEnded;           // no ending is due: none opened, or already sent
};

class CDmrplusClientCacheItem
{
public:
    CDmrplusClientCacheItem()     { m_bInitialized = false; }
    ~CDmrplusClientCacheItem()    {}

    std::vector<CIp>    m_ClientIps;
    CTimePoint          m_LastRefresh;
    std::mutex          m_Mutex;
    bool                m_bInitialized;
};

// One received packet of the next transmission: a header or three voice frames.
struct CDmrplusHeldPacket
{
    std::unique_ptr<CDvHeaderPacket>    m_Header;
    std::unique_ptr<CDvFramePacket>     m_Frames[3];
    char                                m_Module;
};

// An inbound stream whose ending has been received. It is closed when its
// last frame comes back from the router, that is after the transcoder.
struct CDmrplusEndedStream
{
    CStreamReservation  m_Stream;
    uint16              m_uiStreamId;
    CIp                 m_Ip;
    char                m_Module;
    bool                m_bDrained;
    CTimePoint          m_EndedTime;
    std::vector<CDmrplusHeldPacket> m_Held;    // starts with a header
};

// Number of the last packet in the present transmission of a station. All its
// transmissions have the same stream ID. Only this number shows whether an
// ending belongs to the present one.
struct CDmrplusSequence
{
    CIp                 m_Ip;
    uint8               m_uiSeqId;
    bool                m_bReported;    // no more messages until the next header
    CTimePoint          m_LastTime;
};

class CDmrplusProtocol : public CProtocol
{
public:
    // constructor
    CDmrplusProtocol() {};
    
    // destructor
    virtual ~CDmrplusProtocol() {};
    
    // initialization
    bool Init(void);
    
    // task
    void Task(void);
    
protected:
    // queue helper
    void HandleQueue(void);

    // client cache helpers
    void RefreshClientCache(int iModId);
    void SendToModuleClients(int iModId, const CBuffer &buffer, uint16 streamId);
    void InvalidateClientCache(char module);

    // keepalive helpers
    void HandleKeepalives(void);
    
    // stream helpers
    bool OnDvHeaderPacketIn(CDvHeaderPacket *, const CIp &);
    void OnDvFramePacketsIn(CDvFramePacket **, char, const CIp &);
    void OnDvEndingIn(CDvFramePacket *, const CIp &);
    void CloseDrainedStreams(void);
    CDmrplusEndedStream *FindEndedStream(uint16, const CIp &);
    bool HasFinalVoice(const CDvFramePacket &) const;

    // inbound sequence helpers
    void StartSequence(const CIp &, uint8);
    bool FollowSequence(const CIp &, uint8, bool);
    bool KeepEndingVoice(CDvFramePacket **) const;
    
    // packet decoding helpers
    bool IsValidConnectPacket(const CBuffer &, CCallsign *, char *, const CIp &);
    bool IsValidDisconnectPacket(const CBuffer &, CCallsign *, char *);
    bool IsValidDvHeaderPacket(const CIp &, const CBuffer &, CDvHeaderPacket **);
    bool IsValidDvFramePacket(const CIp &, const CBuffer &, CDvFramePacket **, char *);
    bool IsUnlinkRequest(const CBuffer &) const;
    
    // packet encoding helpers
    void EncodeConnectAckPacket(CBuffer *);
    void EncodeConnectNackPacket(CBuffer *);
    bool EncodeDvHeaderPacket(const CDvHeaderPacket &, CBuffer *) const;
    void EncodeDvPacket(const CDvHeaderPacket &, const CDvFramePacket &, const CDvFramePacket &, const CDvFramePacket &, uint8, CBuffer *) const;
    void EncodeDvLastPacket(const CDvHeaderPacket &, uint8, CBuffer *) const;
    void SwapEndianess(uint8 *, int) const;
    
    // dmr SeqId helper
    uint8 GetNextSeqId(uint8) const;
    
    // dmr DstId to Module helper
    char DmrDstIdToModule(uint32) const;
    uint32 ModuleToDmrDestId(char) const;
    
    // uiStreamId helpers
    uint32 IpToStreamId(const CIp &) const;
    
    // Buffer & LC helpers
    void AppendVoiceLCToBuffer(CBuffer *, uint32) const;
    void AppendTerminatorLCToBuffer(CBuffer *, uint32) const;
    void ReplaceEMBInBuffer(CBuffer *, uint8) const;

    
protected:
    // for keep alive
    CTimePoint          m_LastKeepaliveTime;

    // inbound streams waiting to drain (one per stream at most)
    std::list<CDmrplusEndedStream> m_EndedStreams;

    // packet numbers of the stations that transmit (one per endpoint at most)
    std::vector<CDmrplusSequence> m_Sequences;
    
    // for queue header caches
    std::array<CDmrplusStreamCacheItem, NB_OF_MODULES>    m_StreamsCache;

    // for client caching - avoids repeated GetClients() lock/unlock per packet
    std::array<CDmrplusClientCacheItem, NB_OF_MODULES>    m_ClientCache;
};

////////////////////////////////////////////////////////////////////////////////////////


#endif /* cdmrplusprotocol_h */
