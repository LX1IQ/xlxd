//
//  creflector.h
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

#ifndef creflector_h
#define creflector_h

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <random>
#include "cusers.h"
#include "cclients.h"
#include "cpeers.h"
#include "cprotocols.h"
#include "cpacketstream.h"
#include "cnotificationqueue.h"
#include "cpendingentry.h"
#include <mutex>


////////////////////////////////////////////////////////////////////////////////////////
// define

// event defines
#define EVENT_NONE      0
#define EVENT_CLIENTS   1
#define EVENT_USERS     2

////////////////////////////////////////////////////////////////////////////////////////
// class

class CReflector
{
public:
    // constructor
    CReflector();
    CReflector(const CCallsign &);
    
    // destructor
    virtual ~CReflector();
    
    // settings
    void SetCallsign(const CCallsign &callsign)     { m_Callsign = callsign; }
    const CCallsign &GetCallsign(void) const        { return m_Callsign; }
    void SetListenIp(const CIp &ip)                 { m_Ip = ip; UpdateListenMac(); }
    const CIp &GetListenIp(void) const              { return m_Ip; }
    const uint8 *GetListenMac(void) const           { return (const uint8 *)m_Mac; }
    
    // operation
    bool Start(void);
    enum class State : unsigned char { Running, Stopping, Stopped, Incomplete };
    State Stop(void);
    bool IsStopping() const { return m_State.load() != State::Running; }
    
    // clients
    CClients  *GetClients(void)                     { m_Clients.Lock(); return &m_Clients; }
    void      ReleaseClients(void)                  { m_Clients.Unlock(); }
    
    // peers
    CPeers   *GetPeers(void)                        { m_Peers.Lock(); return &m_Peers; }
    void      ReleasePeers(void)                    { m_Peers.Unlock(); }
    
    bool IsEchoModule(char) const;
    bool IsEchoStream(CPacketStream *);
    bool IsEchoPlayback(uint16, int, const CIp &) const;
    void FinishEcho();

    // stream opening & closing
    // Both admission calls clear the caller pointer on transfer only.
    // Empty result with cleared header means consumed and already retired.
    CStreamReservation OpenStream(CDvHeaderPacket *&, CClient *);
    bool CloseStream(CStreamReservation, bool expiredOnly = false,
                     std::unique_ptr<CPacket> last = nullptr);
    void ForgetClient(CClient *); // Clients held, before removal

    // Codec presence accounting (used by OpenStream to decide whether
    // a local transcode is required to fill missing codecs for the
    // clients connected to a given module). Returns a bitmask
    // (1 << CODEC_*) of codecs that at least one client on this
    // module would consume. AMBE+ and AMBE+2 are always included as
    // "core" codecs regardless of which clients are connected
    // (operator policy — these always-on codecs cover D-Star and
    // the DMR-family protocols which dominate cross-mode traffic).
    // Codec2 is included iff there is at least one M17 client on
    // the module; IMBE iff there is at least one P25 client.
    // Caller MUST hold the Clients lock.
    uint32 GetNeededCodecsOnModule(char module) const;

    // late entry support
    bool TryLateEntry(CDvHeaderPacket *&, CClient *);
    // False leaves ownership with the caller. A waiting or promoted entry
    // matches only the address and port of the station that opened it.
    bool BufferPendingFrame(uint16 streamId, std::unique_ptr<CPacket> &frame,
                            int protocol, const CIp *ip);
    bool HasPendingEntry(uint16 streamId, int protocol, const CIp *ip);
    CStreamReservation GetPromotedStream(uint16 streamId, bool cancelWaiting,
                                         int protocol, const CIp *ip);
    
    // users
    CUsers  *GetUsers(void)                         { m_Users.Lock(); return &m_Users; }
    void    ReleaseUsers(void)                      { m_Users.Unlock(); }
    
    // get
    bool IsValidModule(char c) const                { return (GetModuleIndex(c) >= 0); }
    int  GetModuleIndex(char) const;
    char GetModuleLetter(int i) const               { return 'A' + (char)i; }
    
    // notifications
    void OnPeersChanged(void);
    void OnClientsChanged(void);
    void OnUsersChanged(void);
    void OnStreamOpen(const CCallsign &);
    void OnStreamClose(const CCallsign &);

    // streams - public for loop prevention in protocol handlers
    CPacketStream *GetStream(char);
    void           ReleaseStreamOwner(CClient *);

protected:
    // threads
    static void RouterThread(CReflector *, CPacketStream *);
    static void XmlReportThread(CReflector *);
    static void JsonReportThread(CReflector *);

    // streams
    enum class CloseProgress { Waiting, Finished, RetirementPending, Failed };
    void ClearPromoted(CStreamReservation, int);
    int BeginDrain(CStreamReservation, bool, std::unique_ptr<CPacket>);
    CloseProgress AdvanceDrain(CStreamReservation, int, int &waitedMs, bool yieldToRouter);
    bool          IsStreamOpen(const CDvHeaderPacket *);
    char          GetStreamModule(CPacketStream *);

    // late entry
    void          PromotePendingEntry(int moduleIndex);
    
    // xml helpers
    void WriteXmlFile(std::ofstream &, std::uint64_t *sampled = nullptr);
    
    // json helpers
    void SendJsonReflectorObject(CUdpSocket &, CIp &);
    void SendJsonNodesObject(CUdpSocket &, CIp &);
    void SendJsonStationsObject(CUdpSocket &, CIp &);
    void SendJsonOnairObject(CUdpSocket &, CIp &, const CCallsign &);
    void SendJsonOffairObject(CUdpSocket &, CIp &, const CCallsign &);
    
    void PushNotification(const CNotification &);

    // MAC address helpers
    bool UpdateListenMac(void);
    
protected:
    // identity
    CCallsign       m_Callsign;
    CIp             m_Ip;
    uint8           m_Mac[6];
    
private:
    // Outlive protocol and stream members. This mutex is always acquired last.
    std::mutex m_XmlMutex;
    std::condition_variable m_XmlWake;
    std::uint64_t m_XmlGeneration = 0;
    bool m_XmlWaitingForChange = false;
    bool MarkEchoChange();
    bool ReleaseEchoReservation(CPacketStream *);
    // Call after m_State leaves Running. Serializes with the XML wait predicate.
    void WakeXmlForStop();

protected:
    // objects
    CUsers          m_Users;            // sorted list of lastheard stations
    CClients        m_Clients;          // list of linked repeaters/nodes/peers's modules
    CPeers          m_Peers;            // list of linked peers
    CProtocols      m_Protocols;        // list of supported protocol handlers
    
    // Protected by the dedicated module stream lock until handed to TX.
    std::unique_ptr<CEchoRecording> m_Echo;
    // One active playback plus bounded grace for recent senders. Never
    // hold this mutex while acquiring Clients, pending or stream locks.
    struct EchoPlayback
    {
        uint16 id;
        int protocol;
        CIp ip;
        std::chrono::steady_clock::time_point until;
    };
    mutable std::mutex m_EchoGuardMutex;
    std::deque<EchoPlayback> m_EchoGuards;
    void PruneEchoGuards();
    // Router of the Echo module only, inside the ordinary slot lifecycle.
    void RecordEcho(CPacketStream *, std::unique_ptr<CPacket>);
    void CompleteEcho(CPacketStream *);
    void ClearEcho();

    // queues
    std::array<CPacketStream, NB_OF_MODULES> m_Streams;

    // late entry pending entries (one per module)
    std::array<CPendingEntry, NB_OF_MODULES> m_PendingEntries;
    std::array<std::mutex, NB_OF_MODULES>    m_PendingMutex;
    
    // threads
    std::atomic<State> m_State { State::Running };
    bool StartComponents();
    State CoordinateStop(bool &unsafeExit);
    void StopComponents(bool &unsafeExit);
    std::array<std::thread *, NB_OF_MODULES> m_RouterThreads;
    std::thread    *m_XmlReportThread;
    std::thread    *m_JsonReportThread;
    std::atomic<bool> m_bJsonRunning;   // notifications are only queued while the JSON thread runs
    
    // notifications
    CNotificationQueue  m_Notifications;
    
public:
#ifdef DEBUG_DUMPFILE
    std::ofstream        m_DebugFile;
#endif
};

////////////////////////////////////////////////////////////////////////////////////////
#endif /* creflector_h */
