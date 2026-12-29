//
//  cudpsocket.h
//  xlxd
//
//  Created by Jean-Luc Deltombe (LX3JL) on 31/10/2015.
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

#ifndef cudpsocket_h
#define cudpsocket_h

#include <sys/types.h>
//#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <functional>
#include <mutex>

#include "main.h"
#include "cip.h"
#include "cbuffer.h"

////////////////////////////////////////////////////////////////////////////////////////
// define

#define UDP_BUFFER_LENMAX       1024


////////////////////////////////////////////////////////////////////////////////////////
// class
//
// Per-class DSCP marking:
//   Send()      → IP_TOS 0  (signalling: keepalives, logins, acks, disconnects)
//   SendVoice() → IP_TOS DSCP_VALUE<<2  (voice flow: voice frames, headers, EoT),
//                 or 0 when DSCP_MARKING_ENABLE is 0 in xlxd.ini
//
// One thread sends voice on a socket while another one sends signalling, so
// the marking must belong to the packet and not to the socket. Two methods:
//   per packet  each voice packet carries its own marking (IP_TOS control
//               message). The socket itself always stays unmarked.
//   per socket  for systems without the first method. Marking the socket,
//               sending and removing the marking are one step under a lock,
//               and every other packet of the socket uses the same lock.
// The first Open() checks which one works, before any protocol thread sends.
// The result never changes afterwards.

class CUdpSocket
{
public:
    // constructor
    CUdpSocket();

    // destructor
    ~CUdpSocket();

    // open & close
    bool Open(uint16);                  // on LISTEN_IP
    bool Open(uint16, const CIp &);
    void Close(void);
    int  GetSocket(void)        { return m_Socket; }

    // read
    int Receive(CBuffer *, CIp *, int);

    // write
    int Send(const CBuffer &, const CIp &);
    int Send(const CBuffer &, const CIp &, uint16);
    int Send(const char *, const CIp &);
    int Send(const char *, const CIp &, uint16);

    // write - voice packets with DSCP marking
    int SendVoice(const CBuffer &, const CIp &);
    int SendVoice(const CBuffer &, const CIp &, uint16);

    // write - one voice packet that may leave only while allowed() is true, for
    // the Native Parrot. Whoever locks guard and makes allowed() false can be
    // sure that nothing leaves afterwards. A failed packet is not repeated.
    // Lock order: m_TosMutex, then guard. Nothing is locked inside guard.
    int SendGuardedVoice(const CBuffer &, const CIp &, std::mutex &guard,
                         const std::function<bool()> &allowed);

    static void LogDscpStatus(void);

protected:
    // data
    int                 m_Socket;
    struct sockaddr_in  m_SocketAddr;

    // per socket method only, protected by m_TosMutex
    std::mutex          m_TosMutex;
    int                 m_iCurrentTos = 0;  // last IP_TOS the kernel accepted, 0 for a new socket

private:
    // which method works on this system, checked once
    static bool MarksPackets(void);

    // send once, with IP_TOS tos (0 = unmarked)
    int SendOnce(const void *, size_t, const struct sockaddr_in &, int tos);
    int SendMarked(const void *, size_t, const struct sockaddr_in &, int tos);
    int SendVoice(const CBuffer &, const struct sockaddr_in &);

    // per socket method: call it with m_TosMutex locked. If the kernel refuses
    // tos, m_iCurrentTos keeps the old value and errno holds the reason
    void SetTosIfChanged(int tos);
};

////////////////////////////////////////////////////////////////////////////////////////
#endif /* cudpsocket_h */
