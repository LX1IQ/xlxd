//
//  cuser.cpp
//  xlxd
//
//  Created by Jean-Luc Deltombe (LX3JL) on 13/11/2015.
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
#include "cuser.h"
#include "cxmlrecord.h"


////////////////////////////////////////////////////////////////////////////////////////
// constructors

CUser::CUser()
{
    m_LastHeardTime = std::time(NULL);
}

CUser::CUser(const CCallsign &my, const CCallsign &rpt1, const CCallsign &rpt2, const CCallsign &xlx)
{
    m_My = my;
    m_Rpt1 = rpt1;
    m_Rpt2 = rpt2;
    m_Xlx = xlx;
    m_LastHeardTime = std::time(NULL);
}

CUser::CUser(const CUser &user)
{
    m_My = user.m_My;
    m_Rpt1 = user.m_Rpt1;
    m_Rpt2 = user.m_Rpt2;
    m_Xlx = user.m_Xlx;
    m_LastHeardTime = user.m_LastHeardTime;
}

////////////////////////////////////////////////////////////////////////////////////////
// operators

bool CUser::operator ==(const CUser &user) const
{
    return ((user.m_My == m_My) && (user.m_Rpt1 == m_Rpt1) && (user.m_Rpt2 == m_Rpt2)  && (user.m_Xlx == m_Xlx));
}


bool CUser::operator <(const CUser &user) const
{
    // smallest is youngest
    return (std::difftime(m_LastHeardTime, user.m_LastHeardTime) > 0);
}

////////////////////////////////////////////////////////////////////////////////////////
// reporting

bool CUser::CaptureXml(CXmlStation &row) const
{
    row.my.Capture(m_My);
    row.viaNode.Capture(m_Rpt1);
    row.viaPeer.Capture(m_Xlx);
    row.module = m_Rpt2.GetModule();
    row.heard = m_LastHeardTime;
    return true;
}

void CXmlStation::WriteXml(std::ostream &out) const
{
    out << "<STATION>\n";
    out << "\t<Callsign>" << my << "</Callsign>\n"
        << "\t<Via node>" << viaNode << "</Via node>\n"
        << "\t<On module>" << module << "</On module>\n"
        << "\t<Via peer>" << viaPeer << "</Via peer>\n";
    WriteXmlTime(out, "LastHeardTime", heard);
    WriteXmlEpoch(out, "LastHeardTimeEpoch", heard);
    out << "</STATION>\n";
}

void CUser::WriteXml(std::ofstream &xmlFile)
{
    CXmlStation row;
    if (CaptureXml(row)) row.WriteXml(xmlFile);
    else xmlFile.setstate(std::ios::failbit);
}

void CUser::GetJsonObject(char *sz, size_t size)
{
    char mbstr[100];
    char my[16];
    char rpt1[16];

    sz[0] = 0;
    struct tm tmv;
    if ((::localtime_r(&m_LastHeardTime, &tmv) != NULL) && std::strftime(mbstr, sizeof(mbstr), "%A %c", &tmv))
    {
        m_My.GetCallsignString(my);
        m_Rpt1.GetCallsignString(rpt1);
        CCallsign::JsonSafe(my);
        CCallsign::JsonSafe(rpt1);
        CCallsign::JsonSafe(mbstr);
        
        ::snprintf(sz, size, "{\"callsign\":\"%s\",\"node\":\"%s\",\"module\":\"%c\",\"time\":\"%s\"}",
              my,
              rpt1,
              CCallsign::JsonSafe(m_Rpt1.GetModule()),
              mbstr);
    }
}
