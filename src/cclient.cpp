//
//  cclient.cpp
//  xlxd
//
//  Created by Jean-Luc Deltombe (LX3JL) on 31/10/2015.
//  Copyright © 2015 Jean-Luc Deltombe (LX3JL). All rights reserved.
//  Copyright 2026 Andy Taylor (MW0MWZ)
//
//  Copyright (c) 2026 Luc Engelmann (LX1IQ)
//  Maintenance and further development of XLX.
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

#include "main.h"
#include <string.h>
#include "cclient.h"
#include "cxmlrecord.h"


////////////////////////////////////////////////////////////////////////////////////////
// constructors

CClient::CClient()
{
    m_ReflectorModule = ' ';
    m_ModuleMastered = ' ';
    m_LastKeepaliveTime.Now();
    m_ConnectTime = std::time(NULL);
    m_LastHeardTime = std::time(NULL);
    // Initialize keepalive timer with random jitter to stagger outbound keepalives
    m_KeepaliveTimer.Now();
    m_NextKeepaliveTime = GetRandomJitter(KEEPALIVE_JITTER_MAX);
}

CClient::CClient(const CCallsign &callsign, const CIp &ip, char reflectorModule)
{
    m_ReflectorModule = reflectorModule;
    m_Callsign = callsign;
    m_Ip = ip;
    m_ModuleMastered = ' ';
    m_LastKeepaliveTime.Now();
    m_ConnectTime = std::time(NULL);
    m_LastHeardTime = std::time(NULL);
    // Initialize keepalive timer with random jitter to stagger outbound keepalives
    m_KeepaliveTimer.Now();
    m_NextKeepaliveTime = GetRandomJitter(KEEPALIVE_JITTER_MAX);
}

CClient::CClient(const CClient &client)
{
    m_Callsign = client.m_Callsign;
    m_Ip = client.m_Ip;
    m_ReflectorModule = client.m_ReflectorModule;
    m_ModuleMastered = client.m_ModuleMastered.load();
    m_LastKeepaliveTime = client.m_LastKeepaliveTime;
    m_ConnectTime = client.m_ConnectTime;
    m_LastHeardTime = client.m_LastHeardTime;
    m_KeepaliveTimer = client.m_KeepaliveTimer;
    m_NextKeepaliveTime = client.m_NextKeepaliveTime;
}

////////////////////////////////////////////////////////////////////////////////////////
// status

void CClient::Alive(void)
{
    m_LastKeepaliveTime.Now();;
}


////////////////////////////////////////////////////////////////////////////////////////
// operators

bool CClient::operator ==(const CClient &client) const
{
    return ((client.m_Callsign == m_Callsign) &&
            (client.m_Ip == m_Ip) &&
            (client.m_ReflectorModule == m_ReflectorModule));
}

////////////////////////////////////////////////////////////////////////////////////////
// reporting

bool CClient::CaptureXml(CXmlNode &row) const
{
    row.module = m_ReflectorModule;
    return row.Capture(m_Callsign, m_Ip.GetAddr(), GetProtocolName(),
                       m_ConnectTime, m_LastHeardTime);
}

void CXmlNode::WriteXml(std::ostream &out) const
{
    out << "<NODE>\n";
    Write(out, module);
    out << "</NODE>\n";
}

void CClient::WriteXml(std::ofstream &xmlFile)
{
    CXmlNode row;
    if (CaptureXml(row)) row.WriteXml(xmlFile);
    else xmlFile.setstate(std::ios::failbit);
}

void CClient::GetJsonObject(char *sz, size_t size)
{
    char mbstr[100];
    char cs[16];

    sz[0] = 0;
    struct tm tmv;
    if ((::localtime_r(&m_LastHeardTime, &tmv) != NULL) && std::strftime(mbstr, sizeof(mbstr), "%A %c", &tmv))
    {
        m_Callsign.GetCallsignString(cs);
        CCallsign::JsonSafe(cs);
        CCallsign::JsonSafe(mbstr);

        ::snprintf(sz, size, "{\"callsign\":\"%s\",\"module\":\"%c\",\"linkedto\":\"%c\",\"time\":\"%s\"}",
                  cs,
                  CCallsign::JsonSafe(m_Callsign.GetModule()),
                  CCallsign::JsonSafe(m_ReflectorModule),
                  mbstr);
    }
}

////////////////////////////////////////////////////////////////////////////////////////
// static helpers

double CClient::GetRandomJitter(double maxJitter)
{
    static std::random_device rd;
    static std::mt19937 gen(rd());
    static std::mutex mtx;

    std::lock_guard<std::mutex> lock(mtx);
    std::uniform_real_distribution<double> dis(0.0, maxJitter);
    return dis(gen);
}
