//
//  chttpdownload.cpp
//  xlxd
//
//  Download of the DMR, YSF and NXDN lists. The code comes from cdmriddirhttp.cpp,
//  cysfnodedirhttp.cpp and cnxdniddirhttp.cpp, which had a copy each.
//
//  Original code created by Jean-Luc Deltombe (LX3JL) on 29/12/2017.
//  Copyright © 2015 Jean-Luc Deltombe (LX3JL). All rights reserved.
//
// Copyright (c) 2026 Luc Engelmann (LX1IQ)
// Maintenance and further development of XLX.
//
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

#include <string.h>
#include <strings.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <chrono>
#include "main.h"
#include "creflector.h"
#include "chttpdownload.h"

#define HTTPGET_REQUEST_SIZEMAX     (512)
#define HTTPGET_HEADER_SIZEMAX      (16*1024)
#define HTTPGET_BODY_SIZEMAX        (32*1024*1024)
#define HTTPGET_CONNECT_TIMEOUT_SEC (10)
#define HTTPGET_TOTAL_TIMEOUT_SEC   (60)
#define HTTPGET_STOP_CHECK_MSEC     (250)

////////////////////////////////////////////////////////////////////////////////////////
// Interrupted, or the socket was not ready after all: wait again

static bool TryAgain(int error)
{
    return (error == EINTR) || (error == EAGAIN) || (error == EWOULDBLOCK);
}

////////////////////////////////////////////////////////////////////////////////////////
// constructor

CHttpDownload::CHttpDownload(const char *hostname, const char *filename, int port, const char *useragent, int rwtimeout, CStopWait &stop)
    : m_Hostname(hostname), m_Filename(filename), m_UserAgent(useragent), m_Stop(stop)
{
    m_iPort = port;
    m_iRwTimeout = rwtimeout;
    m_Address.s_addr = INADDR_NONE;
    m_bHasLength = false;
    m_Length = 0;
}

////////////////////////////////////////////////////////////////////////////////////////
// get

bool CHttpDownload::Get(CBuffer *buffer)
{
    buffer->clear();

    int sock = ::socket(AF_INET, SOCK_STREAM, 0);
    if ( sock < 0 )
    {
        std::cout << "Failed to open HTTP socket" << std::endl;
        return false;
    }

    bool ok = !m_Stop.Stopping() && FindAddress() && Connect(sock) && SendRequest(sock) && Receive(sock, buffer) && CheckBody(*buffer);
    ::close(sock);

    if ( ok )
    {
        // the parsers expect a zero byte at the end
        buffer->Append((uint8)0);
    }
    else
    {
        buffer->clear();
        if ( m_Stop.Stopping() )
        {
            std::cout << "Download from host " << m_Hostname << " (" << m_Filename << ") stopped" << std::endl;
        }
    }
    return ok;
}

////////////////////////////////////////////////////////////////////////////////////////
// steps of a download

bool CHttpDownload::FindAddress(void)
{
    // Resolve hostname. gethostbyname shares its result between threads.
    // getaddrinfo has no configurable timeout; on Linux it respects
    // /etc/resolv.conf's `timeout` and `attempts` options, so a misconfigured
    // resolver can block ~15s. That is still bounded, and this runs on the
    // background refresh thread so it does not affect voice routing.
    struct addrinfo hints;
    struct addrinfo *result = NULL;
    ::memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if ( (::getaddrinfo(m_Hostname.c_str(), NULL, &hints, &result) != 0) || (result == NULL) )
    {
        std::cout << "Host " << m_Hostname << " not found" << std::endl;
        return false;
    }
    struct sockaddr_in addr;
    ::memcpy(&addr, result->ai_addr, sizeof(addr));
    ::freeaddrinfo(result);
    m_Address = addr.sin_addr;
    return true;
}

// Connects with a bounded timeout, which avoids the kernel's TCP SYN retries of up
// to 127s. Leaves the socket in non-blocking mode, so that no later call on it can
// wait longer than WaitReady().

bool CHttpDownload::Connect(int sock)
{
    struct sockaddr_in addr;
    ::memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(m_iPort);
    addr.sin_addr = m_Address;
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(HTTPGET_CONNECT_TIMEOUT_SEC);

    // non-blocking mode, also for sending and receiving
    bool ok = false;
    int flags = ::fcntl(sock, F_GETFL, 0);
    if ( (flags >= 0) && (::fcntl(sock, F_SETFL, flags | O_NONBLOCK) >= 0) )
    {
        if ( ::connect(sock, (struct sockaddr *)&addr, sizeof(addr)) == 0 )
        {
            // connected immediately (unlikely for TCP but valid)
            ok = true;
        }
        else if ( errno == EINPROGRESS )
        {
            // wait for writability with our own timeout
            if ( WaitReady(sock, POLLOUT, end) == EWait::Ready )
            {
                // check SO_ERROR to distinguish connected-successfully from async error
                int soerr = 0;
                socklen_t slen = sizeof(soerr);
                ok = (::getsockopt(sock, SOL_SOCKET, SO_ERROR, &soerr, &slen) == 0) && (soerr == 0);
            }
        }
    }
    // a connection after the time limit is too late
    ok = ok && (std::chrono::steady_clock::now() < end);
    if ( !ok && !m_Stop.Stopping() )
    {
        std::cout << "Cannot establish connection with host " << m_Hostname << std::endl;
    }
    return ok;
}

bool CHttpDownload::SendRequest(int sock)
{
    char request[HTTPGET_REQUEST_SIZEMAX];
    int len = ::snprintf(request, sizeof(request),
        "GET /%s HTTP/1.0\r\nHost: %s\r\nFrom: %s\r\nUser-Agent: %s\r\n\r\n",
        m_Filename.c_str(), m_Hostname.c_str(), g_Reflector.GetCallsign().GetText().c_str(), m_UserAgent.c_str());
    if ( (len <= 0) || (len >= (int)sizeof(request)) )
    {
        std::cout << "HTTP request is too long" << std::endl;
        return false;
    }

    // one time limit for the whole request
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(m_iRwTimeout);
    int sent = 0;
    while ( sent < len )
    {
        // no SIGPIPE, it would end the program
        const bool ready = (WaitReady(sock, POLLOUT, end) == EWait::Ready);
        ssize_t n = ready ? ::send(sock, request + sent, len - sent, MSG_NOSIGNAL) : 0;
        if ( (n < 0) && TryAgain(errno) )
        {
            continue;
        }
        if ( m_Stop.Stopping() )
        {
            return false;
        }
        // also the last part must be sent within the time limit
        if ( (n <= 0) || (std::chrono::steady_clock::now() >= end) )
        {
            std::cout << "Failed to send HTTP request to " << m_Hostname << std::endl;
            return false;
        }
        sent += (int)n;
    }
    return true;
}

// The body is complete when the announced length has arrived. Without an announced
// length, only the end of the connection shows it. A connection that the server closes
// too early can then not be told from a complete one.

bool CHttpDownload::Receive(int sock, CBuffer *body)
{
    std::string header;
    bool inBody = false;

    // wall-clock overall deadline so a peer that dribbles bytes forever cannot
    // stall us indefinitely either
    const std::chrono::seconds silence(m_iRwTimeout);
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::seconds(HTTPGET_TOTAL_TIMEOUT_SEC);
    auto silent = std::chrono::steady_clock::now() + silence;
    while ( true )
    {
        char buf[1440];
        const EWait wait = WaitReady(sock, POLLIN, std::min(deadline, silent));
        ssize_t len = (wait == EWait::Ready) ? ::read(sock, buf, sizeof(buf)) : -1;
        const int error = errno;
        if ( (wait == EWait::Stopped) || m_Stop.Stopping() )
        {
            return false;
        }
        // before any use of the data: the list must be complete within the deadline
        const auto now = std::chrono::steady_clock::now();
        if ( now >= deadline )
        {
            return Refuse("not complete after " + std::to_string(HTTPGET_TOTAL_TIMEOUT_SEC) + " seconds, " + std::to_string(body->size()) + " bytes received");
        }
        if ( (wait == EWait::TimeOver) || (now >= silent) )
        {
            return Refuse("no data for " + std::to_string(m_iRwTimeout) + " seconds, " + std::to_string(body->size()) + " bytes received");
        }
        if ( wait == EWait::Failed )
        {
            return Refuse("cannot wait for data, " + std::to_string(body->size()) + " bytes received");
        }
        if ( len < 0 )
        {
            if ( TryAgain(error) )
            {
                // nothing received, the time of silence goes on
                continue;
            }
            return Refuse("connection broken, " + std::to_string(body->size()) + " bytes received");
        }
        silent = now + silence;
        if ( len == 0 )
        {
            // the server closed the connection
            if ( !inBody )
            {
                return Refuse("no complete header");
            }
            if ( m_bHasLength )
            {
                return Refuse("only " + std::to_string(body->size()) + " of " + std::to_string(m_Length) + " bytes received");
            }
            return true;
        }

        if ( inBody )
        {
            body->Append((uint8 *)buf, (int)len);
        }
        else
        {
            // an empty line ends the header
            header.append(buf, len);
            std::size_t end = std::min(header.find("\n\r\n"), header.find("\n\n"));
            if ( std::min(end, header.size()) > HTTPGET_HEADER_SIZEMAX )
            {
                return Refuse("header too large");
            }
            if ( end == std::string::npos )
            {
                continue;
            }
            inBody = true;
            const std::size_t start = end + ((header[end+1] == '\r') ? 3 : 2);
            if ( !CheckHeader(header.substr(0, end+1)) )
            {
                return false;
            }
            if ( header.size() > start )
            {
                body->Append((uint8 *)header.data() + start, (int)(header.size() - start));
            }
        }

        // enough ?
        if ( body->size() > HTTPGET_BODY_SIZEMAX )
        {
            return Refuse("content too large");
        }
        if ( m_bHasLength && (body->size() >= m_Length) )
        {
            return (body->size() == m_Length) ? true : Refuse("more data than announced");
        }
    }
}

////////////////////////////////////////////////////////////////////////////////////////
// checks

bool CHttpDownload::CheckHeader(const std::string &header)
{
    m_bHasLength = false;
    m_Length = 0;

    // Only a 200 is a list
    int major, minor, status;
    const std::string first = header.substr(0, header.find('\n'));
    if ( ::sscanf(first.c_str(), "HTTP/%d.%d %d", &major, &minor, &status) != 3 )
    {
        return Refuse("no HTTP status");
    }
    if ( status != 200 )
    {
        std::cout << "HTTP status " << status << " from host " << m_Hostname << " (" << m_Filename << ")"
                  << (((status >= 300) && (status < 400)) ? ", redirect not followed" : "") << std::endl;
        return false;
    }

    // other lines. A line without a colon has no meaning for us
    const char *blank = " \t\r\n";
    for ( std::size_t pos = header.find('\n'); (pos != std::string::npos) && (pos+1 < header.size()); pos = header.find('\n', pos+1) )
    {
        const std::string line = header.substr(pos+1, header.find('\n', pos+1) - pos - 1);
        const std::size_t colon = line.find(':');
        if ( colon == std::string::npos )
        {
            continue;
        }
        std::string name = line.substr(0, colon);
        name.erase(name.find_last_not_of(blank) + 1);
        std::string value = line.substr(colon + 1);
        value.erase(value.find_last_not_of(blank) + 1);
        value.erase(0, value.find_first_not_of(blank));

        if ( ::strcasecmp(name.c_str(), "Content-Length") == 0 )
        {
            if ( value.empty() || (value.find_first_not_of("0123456789") != std::string::npos) )
            {
                return Refuse("invalid Content-Length");
            }
            std::size_t length = 0;
            for ( std::size_t i = 0; i < value.size(); i++ )
            {
                length = length * 10 + (value[i] - '0');
                if ( length > HTTPGET_BODY_SIZEMAX )
                {
                    return Refuse("content too large");
                }
            }
            if ( m_bHasLength && (length != m_Length) )
            {
                return Refuse("different values for Content-Length");
            }
            m_bHasLength = true;
            m_Length = length;
        }
        else if ( ::strcasecmp(name.c_str(), "Transfer-Encoding") == 0 )
        {
            return Refuse("Transfer-Encoding is not supported");
        }
        else if ( (::strcasecmp(name.c_str(), "Content-Encoding") == 0) && (::strcasecmp(value.c_str(), "identity") != 0) )
        {
            return Refuse("Content-Encoding is not supported");
        }
    }
    return true;
}

bool CHttpDownload::CheckBody(const CBuffer &body) const
{
    if ( body.empty() )
    {
        return Refuse("no content");
    }
    // the parsers would stop there without notice
    if ( ::memchr(body.data(), 0, body.size()) != NULL )
    {
        return Refuse("zero byte in the content");
    }
    return true;
}

////////////////////////////////////////////////////////////////////////////////////////
// helpers

// Waits until the socket is ready, but not longer than the given time. Waits in short
// steps so that a stop does not have to wait. An error of the socket counts as ready,
// the next call on the socket then reports it. A failed poll() does not. Ready after the
// given time is too late, poll() can return late if the program was not running.

CHttpDownload::EWait CHttpDownload::WaitReady(int sock, short events, std::chrono::steady_clock::time_point end)
{
    while ( !m_Stop.Stopping() )
    {
        const auto now = std::chrono::steady_clock::now();
        if ( now >= end )
        {
            return EWait::TimeOver;
        }
        // the last step is only as long as the time left
        const long long left = std::chrono::duration_cast<std::chrono::milliseconds>(end - now).count() + 1;
        struct pollfd pfd;
        pfd.fd = sock;
        pfd.events = events;
        pfd.revents = 0;
        int rc = ::poll(&pfd, 1, (left < HTTPGET_STOP_CHECK_MSEC) ? (int)left : HTTPGET_STOP_CHECK_MSEC);
        if ( rc > 0 )
        {
            if ( (pfd.revents & POLLNVAL) != 0 )
            {
                return EWait::Failed;
            }
            return (std::chrono::steady_clock::now() < end) ? EWait::Ready : EWait::TimeOver;
        }
        if ( (rc < 0) && (errno != EINTR) )
        {
            return EWait::Failed;
        }
    }
    return EWait::Stopped;
}

bool CHttpDownload::Refuse(const std::string &reason) const
{
    std::cout << "Answer from host " << m_Hostname << " (" << m_Filename << ") refused: " << reason << std::endl;
    return false;
}
