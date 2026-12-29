//
//  cudpsocket.cpp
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

#include "main.h"
#include "cconfig.h"
#include <errno.h>
#include <poll.h>
#include <string.h>
#include <sys/uio.h>
#include <chrono>
#include "creflector.h"
#include "cudpsocket.h"


////////////////////////////////////////////////////////////////////////////////////////
// constructor

CUdpSocket::CUdpSocket()
{
    m_Socket = -1;
}

////////////////////////////////////////////////////////////////////////////////////////
// destructor

CUdpSocket::~CUdpSocket()
{
    if ( m_Socket != -1 )
    {
        Close();
    }
}

////////////////////////////////////////////////////////////////////////////////////////
// open & close

bool CUdpSocket::Open(uint16 uiPort)
{
    return Open(uiPort, g_Reflector.GetListenIp());
}

bool CUdpSocket::Open(uint16 uiPort, const CIp &Ip)
{
    bool open = false;

    // create socket
    m_Socket = socket(PF_INET,SOCK_DGRAM,0);
    if ( m_Socket != -1 )
    {
        // initialize sockaddr struct
        ::memset(&m_SocketAddr, 0, sizeof(struct sockaddr_in));
        m_SocketAddr.sin_family = AF_INET;
        m_SocketAddr.sin_port = htons(uiPort);
        m_SocketAddr.sin_addr.s_addr = Ip.GetAddr();

        if ( bind(m_Socket, (struct sockaddr *)&m_SocketAddr, sizeof(struct sockaddr_in)) == 0 )
        {
            fcntl(m_Socket, F_SETFL, O_NONBLOCK);

            // the first socket of the process is opened before any protocol
            // thread sends, so this is the time to choose the marking method
            MarksPackets();

            // a new kernel socket is unmarked
            m_iCurrentTos = 0;

            open = true;
        }
        else
        {
            close(m_Socket);
            m_Socket = -1;
        }
    }

    // done
    return open;
}

void CUdpSocket::Close(void)
{
    if ( m_Socket != -1 )
    {
        close(m_Socket);
        m_Socket = -1;
    }
}

////////////////////////////////////////////////////////////////////////////////////////
// read

int CUdpSocket::Receive(CBuffer *Buffer, CIp *Ip, int timeout)
{
    struct sockaddr_in Sin;
    fd_set FdSet;
    unsigned int uiFromLen = sizeof(struct sockaddr_in);
    int iRecvLen = -1;
    struct timeval tv;
    
    // socket valid ?
    if ( m_Socket != -1 )
    {
        // control socket
        FD_ZERO(&FdSet);
        FD_SET(m_Socket, &FdSet);
        tv.tv_sec = timeout / 1000;
        tv.tv_usec = (timeout % 1000) * 1000;
        select(m_Socket + 1, &FdSet, 0, 0, &tv);
        
        // allocate buffer
        Buffer->resize(UDP_BUFFER_LENMAX);
        
        // read
        iRecvLen = (int)recvfrom(m_Socket,
            (void *)Buffer->data(), UDP_BUFFER_LENMAX,
            0, (struct sockaddr *)&Sin, &uiFromLen);
        
        // handle
        if ( iRecvLen != -1 )
        {
            // adjust buffer size
            Buffer->resize(iRecvLen);
            
            // get IP
            Ip->SetSockAddr(&Sin);
        }
    }
 
    // done
    return iRecvLen;
}

////////////////////////////////////////////////////////////////////////////////////////
// marking of single packets — IPv4 only, a future IPv6 port needs
// IPPROTO_IPV6 / IPV6_TCLASS

// Linux takes an int, the BSD systems take one byte
#if defined(__linux__)
typedef int TosValue;
#else
typedef unsigned char TosValue;
#endif

// Sends one packet with its own marking. The socket is not changed.
static int SendWithTos(int Socket, const void *data, size_t size, const struct sockaddr_in &to, int tos, int flags = 0)
{
    struct iovec part;
    part.iov_base = const_cast<void *>(data);
    part.iov_len = size;

    alignas(struct cmsghdr) unsigned char control[CMSG_SPACE(sizeof(TosValue))];
    ::memset(control, 0, sizeof(control));

    struct msghdr msg;
    ::memset(&msg, 0, sizeof(msg));
    msg.msg_name = const_cast<struct sockaddr_in *>(&to);
    msg.msg_namelen = sizeof(to);
    msg.msg_iov = &part;
    msg.msg_iovlen = 1;
    msg.msg_control = control;
    msg.msg_controllen = sizeof(control);

    const TosValue value = (TosValue)tos;
    struct cmsghdr *header = CMSG_FIRSTHDR(&msg);
    header->cmsg_level = IPPROTO_IP;
    header->cmsg_type = IP_TOS;
    header->cmsg_len = CMSG_LEN(sizeof(value));
    ::memcpy(CMSG_DATA(header), &value, sizeof(value));

    return (int)::sendmsg(Socket, &msg, flags);
}

#ifdef IP_RECVTOS
// Reads one packet that Socket has sent to itself and returns its marking,
// -1 if it does not arrive in time or without this information.
static int ReceiveTos(int Socket, const struct sockaddr_in &self, unsigned char expected)
{
    const std::chrono::steady_clock::time_point end = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
    for ( ;; )
    {
        const int left = (int)std::chrono::duration_cast<std::chrono::milliseconds>(end - std::chrono::steady_clock::now()).count();
        if ( left <= 0 ) return -1;

        struct pollfd wait = { Socket, POLLIN, 0 };
        const int ready = ::poll(&wait, 1, left);
        if ( ready == -1 && errno != EINTR ) return -1;
        if ( ready <= 0 ) continue;

        unsigned char data[2];
        struct sockaddr_in from;
        struct iovec part = { data, sizeof(data) };
        alignas(struct cmsghdr) unsigned char control[64];
        struct msghdr msg;
        ::memset(&from, 0, sizeof(from));
        ::memset(&msg, 0, sizeof(msg));
        msg.msg_name = &from;
        msg.msg_namelen = sizeof(from);
        msg.msg_iov = &part;
        msg.msg_iovlen = 1;
        msg.msg_control = control;
        msg.msg_controllen = sizeof(control);
        const ssize_t size = ::recvmsg(Socket, &msg, 0);
        if ( size == -1 && errno != EINTR && errno != EAGAIN ) return -1;

        // anybody on this computer could send to this port
        if ( size != 1 || data[0] != expected || from.sin_port != self.sin_port ||
             from.sin_addr.s_addr != self.sin_addr.s_addr ) continue;

        for ( struct cmsghdr *header = CMSG_FIRSTHDR(&msg); header != NULL; header = CMSG_NXTHDR(&msg, header) )
        {
            if ( header->cmsg_level != IPPROTO_IP ||
                 (header->cmsg_type != IP_TOS && header->cmsg_type != IP_RECVTOS) ) continue;
            if ( header->cmsg_len == CMSG_LEN(sizeof(int)) )
            {
                int value;
                ::memcpy(&value, CMSG_DATA(header), sizeof(value));
                return value;
            }
            if ( header->cmsg_len == CMSG_LEN(1) ) return *CMSG_DATA(header);
        }
        return -1;
    }
}

// A system can refuse a marking per packet, but it can also ignore it without
// an error. So send two packets from a temporary loopback socket to itself:
// the marked one must arrive marked and the next one unmarked. Takes less than
// a quarter of a second in the worst case.
static bool CheckPacketMarking(void)
{
    const int tos = 46 << 2;
    const int on = 1;
    bool ok = false;

    const int Socket = ::socket(PF_INET, SOCK_DGRAM, 0);
    if ( Socket == -1 ) return false;

    struct sockaddr_in self;
    socklen_t size = sizeof(self);
    ::memset(&self, 0, sizeof(self));
    self.sin_family = AF_INET;
    self.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if ( ::fcntl(Socket, F_SETFL, O_NONBLOCK) != -1 &&
         ::bind(Socket, (struct sockaddr *)&self, sizeof(self)) == 0 &&
         ::getsockname(Socket, (struct sockaddr *)&self, &size) == 0 &&
         ::setsockopt(Socket, IPPROTO_IP, IP_RECVTOS, &on, sizeof(on)) == 0 )
    {
        const unsigned char marked = 1, unmarked = 2;
        ok = SendWithTos(Socket, &marked, 1, self, tos) == 1 &&
             ReceiveTos(Socket, self, marked) == tos &&
             ::sendto(Socket, &unmarked, 1, 0, (struct sockaddr *)&self, sizeof(self)) == 1 &&
             ReceiveTos(Socket, self, unmarked) == 0;
    }
    ::close(Socket);
    return ok;
}
#else
static bool CheckPacketMarking(void)
{
    return false;
}
#endif

bool CUdpSocket::MarksPackets(void)
{
    static const bool works = CheckPacketMarking();
    return works;
}

// One line per process for each kind of failure, a system that refuses a
// marking refuses it for every packet. Only the error number is written,
// strerror() is not safe with several threads.
static void ReportTosError(int tos, int error)
{
    static std::atomic<bool> marking(false), restoring(false);
    if ( tos != 0 )
    {
        if ( !marking.exchange(true) )
            std::cout << "Warning: IP_TOS " << tos << " refused, errno=" << error
                      << ", voice packets leave unmarked" << std::endl;
    }
    else if ( !restoring.exchange(true) )
    {
        std::cout << "Warning: IP_TOS 0 refused, errno=" << error
                  << ", signalling packets may leave marked as voice" << std::endl;
    }
}

void CUdpSocket::SetTosIfChanged(int tos)
{
    if ( tos == m_iCurrentTos ) return;
    // after an error the kernel keeps its value, so the cache stays true
    // and the next packet tries again
    if ( ::setsockopt(m_Socket, IPPROTO_IP, IP_TOS, &tos, sizeof(tos)) == 0 ) m_iCurrentTos = tos;
}

////////////////////////////////////////////////////////////////////////////////////////
// write — every UDP packet of xlxd leaves here or in SendGuardedVoice()

// Only these errors can mean that the system refused the marking of a packet.
static bool IsTosRefusal(int error)
{
    return error == EINVAL || error == EOPNOTSUPP || error == ENOPROTOOPT;
}

int CUdpSocket::SendOnce(const void *data, size_t size, const struct sockaddr_in &to, int tos)
{
    if ( MarksPackets() )
    {
        if ( tos != 0 ) return SendMarked(data, size, to, tos);
        return (int)::sendto(m_Socket, data, size, 0, (const struct sockaddr *)&to, sizeof(to));
    }

    // A refused marking never holds the packet back. Unmarked voice, or in the
    // worst case marked signalling, is better than a lost packet.
    int result, error, markError = 0, restoreError = 0;
    {
        std::lock_guard<std::mutex> lock(m_TosMutex);
        SetTosIfChanged(tos);
        if ( m_iCurrentTos != tos ) markError = errno;
        result = (int)::sendto(m_Socket, data, size, 0, (const struct sockaddr *)&to, sizeof(to));
        error = errno;
        if ( tos != 0 )
        {
            SetTosIfChanged(0);
            if ( m_iCurrentTos != 0 ) restoreError = errno;
        }
    }
    if ( markError != 0 ) ReportTosError(tos, markError);
    if ( restoreError != 0 ) ReportTosError(0, restoreError);
    errno = error;
    return result;
}

int CUdpSocket::SendMarked(const void *data, size_t size, const struct sockaddr_in &to, int tos)
{
    int result = SendWithTos(m_Socket, data, size, to, tos);
    if ( result != -1 ) return result;

    // If the marking was refused, the packet has not left, so it can go
    // without marking. A wrong destination fails here again.
    const int error = errno;
    if ( !IsTosRefusal(error) ) return result;
    result = (int)::sendto(m_Socket, data, size, 0, (const struct sockaddr *)&to, sizeof(to));
    if ( result != -1 ) ReportTosError(tos, error);
    return result;
}

////////////////////////////////////////////////////////////////////////////////////////
// write — signalling (keepalives, logins, acks, disconnects).
// DSCP 0 / best-effort so the voice class gets scheduled ahead of these
// on any hop that respects DSCP.

int CUdpSocket::Send(const CBuffer &Buffer, const CIp &Ip)
{
    if ( m_Socket == -1 ) return -1;
    CIp temp(Ip);
    return SendOnce(Buffer.data(), Buffer.size(), *temp.GetSockAddr(), 0);
}

int CUdpSocket::Send(const char *Buffer, const CIp &Ip)
{
    if ( m_Socket == -1 ) return -1;
    CIp temp(Ip);
    return SendOnce(Buffer, ::strlen(Buffer), *temp.GetSockAddr(), 0);
}

int CUdpSocket::Send(const CBuffer &Buffer, const CIp &Ip, uint16 destport)
{
    if ( m_Socket == -1 ) return -1;
    CIp temp(Ip);
    temp.GetSockAddr()->sin_port = htons(destport);
    return SendOnce(Buffer.data(), Buffer.size(), *temp.GetSockAddr(), 0);
}

int CUdpSocket::Send(const char *Buffer, const CIp &Ip, uint16 destport)
{
    if ( m_Socket == -1 ) return -1;
    CIp temp(Ip);
    temp.GetSockAddr()->sin_port = htons(destport);
    return SendOnce(Buffer, ::strlen(Buffer), *temp.GetSockAddr(), 0);
}

////////////////////////////////////////////////////////////////////////////////////////
// write - voice packets with DSCP marking

// Voice TOS from xlxd.ini, read on every voice packet so a reload
// takes effect straight away. -1 means marking is off.
static int VoiceTos(void)
{
    int tos = g_Config.GetVoiceTos();
    return (tos < 0) ? 0 : tos;
}

int CUdpSocket::SendVoice(const CBuffer &Buffer, const CIp &Ip)
{
    if ( m_Socket == -1 ) return -1;
    CIp temp(Ip);
    return SendVoice(Buffer, *temp.GetSockAddr());
}

int CUdpSocket::SendVoice(const CBuffer &Buffer, const CIp &Ip, uint16 destport)
{
    if ( m_Socket == -1 ) return -1;
    CIp temp(Ip);
    temp.GetSockAddr()->sin_port = htons(destport);
    return SendVoice(Buffer, *temp.GetSockAddr());
}

int CUdpSocket::SendVoice(const CBuffer &Buffer, const struct sockaddr_in &to)
{
    const int tos = VoiceTos();     // the same value for every try of this packet
    int result;
    int retries = 0;
    do
    {
        result = SendOnce(Buffer.data(), Buffer.size(), to, tos);
        int saved_errno = errno;
        // both errors mean that nothing was sent
        if ( result == -1 && (saved_errno == EAGAIN || saved_errno == EINTR) && retries < 5 )
        {
            // 1ms backoff to let kernel flush send buffer, no lock is held here
            if ( saved_errno == EAGAIN ) usleep(1000);
            retries++;
        }
        else
        {
            break;
        }
    } while ( true );

    return result;
}

// The thread that takes guard to forbid the packet can hold the client list.
// So the wait for other senders comes first, and guard covers only the check
// and one send that can not block. The log lines come after both locks.
int CUdpSocket::SendGuardedVoice(const CBuffer &Buffer, const CIp &Ip, std::mutex &guard, const std::function<bool()> &allowed)
{
    if ( m_Socket == -1 ) return -1;
    CIp temp(Ip);
    const struct sockaddr *to = (const struct sockaddr *)temp.GetSockAddr();
    const int tos = VoiceTos();
    const bool perPacket = MarksPackets();
    int result = -1, markError = 0, restoreError = 0;

    std::unique_lock<std::mutex> lock(m_TosMutex, std::defer_lock);
    if ( !perPacket )
    {
        lock.lock();
        SetTosIfChanged(tos);
        if ( m_iCurrentTos != tos ) markError = errno;
    }
    {
        std::lock_guard<std::mutex> last(guard);
        if ( allowed() )
        {
            if ( perPacket && tos != 0 )
            {
                result = SendWithTos(m_Socket, Buffer.data(), Buffer.size(), *temp.GetSockAddr(), tos, MSG_DONTWAIT);
                if ( result == -1 && IsTosRefusal(errno) ) markError = errno;
            }
            // marked by the socket, marking off, or this system refused it
            if ( !perPacket || tos == 0 || markError != 0 )
                result = (int)::sendto(m_Socket, Buffer.data(), Buffer.size(), MSG_DONTWAIT, to, sizeof(struct sockaddr_in));
        }
    }
    if ( !perPacket )
    {
        if ( tos != 0 )
        {
            SetTosIfChanged(0);
            if ( m_iCurrentTos != 0 ) restoreError = errno;
        }
        lock.unlock();
    }
    else if ( result == -1 ) markError = 0;     // it was not the marking

    if ( markError != 0 ) ReportTosError(tos, markError);
    if ( restoreError != 0 ) ReportTosError(0, restoreError);
    return result;
}

void CUdpSocket::LogDscpStatus(void)
{
    // DSCP_VALUE is range checked when xlxd.ini is read
    int tos = g_Config.GetVoiceTos();
    if ( tos >= 0 )
    {
        std::cout << "Voice packets marked DSCP " << (tos >> 2)
                  << "; signalling packets unmarked (BE)" << std::endl;
    }
    else
    {
        std::cout << "Voice packets not marked, DSCP marking is off" << std::endl;
    }
    // DSCP_VALUE can change while xlxd runs, the method can not
    std::cout << "DSCP marking method: " << (MarksPackets() ? "per packet" :
                 "per socket, this system can not mark single packets") << std::endl;
}


