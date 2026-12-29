//
//  chttpdownload.h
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

#ifndef chttpdownload_h
#define chttpdownload_h

#include <netinet/in.h>
#include <chrono>
#include <string>
#include "cbuffer.h"
#include "cstopwait.h"

////////////////////////////////////////////////////////////////////////////////////////

class CHttpDownload
{
public:
    // constructor
    CHttpDownload(const char *hostname, const char *filename, int port, const char *useragent, int rwtimeout, CStopWait &stop);

    // destructor
    virtual ~CHttpDownload() {}

    // Get the file. On success the buffer holds only the body, followed by a zero byte.
    // Otherwise the buffer is empty and the reason is in the log. A stop ends the download.
    bool Get(CBuffer *);

protected:
    // result of waiting for the socket
    enum class EWait { Ready, TimeOver, Stopped, Failed };

    // steps of a download
    bool FindAddress(void);
    bool Connect(int);
    bool SendRequest(int);
    bool Receive(int, CBuffer *);

    // checks
    bool CheckHeader(const std::string &);
    bool CheckBody(const CBuffer &) const;

    // helpers
    EWait WaitReady(int, short, std::chrono::steady_clock::time_point);
    bool Refuse(const std::string &) const;

protected:
    // data
    std::string     m_Hostname;
    std::string     m_Filename;
    std::string     m_UserAgent;
    int             m_iPort;
    int             m_iRwTimeout;       // in seconds, for sending the request and for silence of the server
    CStopWait       &m_Stop;
    struct in_addr  m_Address;

    // from the header of the answer
    bool            m_bHasLength;
    std::size_t     m_Length;
};

////////////////////////////////////////////////////////////////////////////////////////
#endif /* chttpdownload_h */
