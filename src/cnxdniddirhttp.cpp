//
//  cnxdniddirhttp.cpp
//  xlxd
//
//  Created for NXDN Reflector peering support
//  XLX API source and parser rework by Luc (LX1IQ)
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
// ----------------------------------------------------------------------------

#include <string.h>
#include <stdlib.h>
#include <ctype.h>

#include "main.h"
#include "cconfig.h"
#include "chttpdownload.h"
#include "cnxdniddirhttp.h"

#if (NXDNIDDB_USE_RLX_SERVER == 1)
CNxdnIdDirHttp g_NxdnIdDir;
#endif

////////////////////////////////////////////////////////////////////////////////////////
// Helpers

static char *NxdnTrim(char *str)
{
    if ( str == NULL )
        return NULL;

    while ( *str && isspace((unsigned char)*str) )
        ++str;

    char *end = str + strlen(str);

    while ( end > str && isspace((unsigned char)*(end - 1)) )
        --end;

    *end = '\0';

    return str;
}

////////////////////////////////////////////////////////////////////////////////////////
// Load database

// User-Agent as described in the README
bool CNxdnIdDirHttp::Download(const char *hostname, const char *filename, CBuffer *buffer)
{
    const std::string useragent = "XLX " + std::to_string(VERSION_MAJOR) + "." + std::to_string(VERSION_MINOR) +
                                  "." + std::to_string(VERSION_REVISION) + " NXDN Client Updater";
    return CHttpDownload(hostname, filename, 80, useragent.c_str(), 10, m_Stop).Get(buffer);
}

bool CNxdnIdDirHttp::LoadContent(CBuffer *buffer)
{
    // Primary source: XLX API server
    if ( Download("xlxapi.rlx.lu", "api/exportnxdn.php", buffer) )
    {
        m_LastSource = "xlxapi.rlx.lu";
        std::cout << "NXDN database source: XLX API server" << std::endl;
        return true;
    }

    // Fallback: radioid.net
    std::cout << "XLX API NXDN database failed, trying radioid.net..."
              << std::endl;

    if ( Download("database.radioid.net", "static/nxdn.csv", buffer) )
    {
        m_LastSource = "radioid.net";
        std::cout << "NXDN database source: radioid.net" << std::endl;
        return true;
    }

    std::cout << "ERROR: All NXDN database sources failed" << std::endl;
    return false;
}

// local file with own entries, in the format of the list. They win over the downloaded ones
const char *CNxdnIdDirHttp::GetLocalPath(void) const
{
    return g_Config.GetPath("NXDNIDDB_PATH");
}

////////////////////////////////////////////////////////////////////////////////////////
// Parse database
//
// Supported formats:
//
// XLX API:
//   2;W2FLY;
//   3;WB2OOM;
//
// CSV:
//   RADIO_ID,CALLSIGN,FIRST_NAME,LAST_NAME,CITY,STATE,COUNTRY
//   1234567,AB1CD,First,Last,City,State,Country
//
// Both formats are parsed using comma and semicolon delimiters.

bool CNxdnIdDirHttp::RefreshContent(const CBuffer &buffer)
{
    if ( buffer.size() == 0 )
    {
        std::cout << "ERROR: Empty NXDN database received from "
                  << m_LastSource << std::endl;
        return false;
    }

    // Create a writable copy. CBuffer may contain a terminating zero.
    char *workbuf = new char[buffer.size() + 1];

    ::memcpy(workbuf, buffer.data(), buffer.size());
    workbuf[buffer.size()] = '\0';

    // Build temporary maps. Reload() keeps the existing database if parsing fails.
    unsigned int count = 0;
    bool ok = false;
    char *line = workbuf;

    while ( *line != '\0' )
    {
        // Find the end of this line.
        char *nextLine = ::strchr(line, '\n');

        if ( nextLine != NULL )
        {
            *nextLine = '\0';
            ++nextLine;
        }

        // Remove whitespace and carriage returns.
        char *record = NxdnTrim(line);

        if ( *record != '\0' )
        {
            // Both the XLX API and CSV use the ID as the first field
            // and the callsign as the second field.
            char *next = NULL;
            char *idStr = ::strtok_r(record, ";,", &next);
            char *callsignStr = ::strtok_r(NULL, ";,", &next);

            idStr = NxdnTrim(idStr);
            callsignStr = NxdnTrim(callsignStr);

            // CSV header lines are ignored because RADIO_ID is not
            // a valid numeric NXDN ID.
            if ( idStr != NULL &&
                 callsignStr != NULL &&
                 IsValidNxdnId(idStr) )
            {
                char *endptr = NULL;
                long parsedId = ::strtol(idStr, &endptr, 10);

                if ( endptr != idStr &&
                     *endptr == '\0' &&
                     parsedId > 0 &&
                     parsedId <= 65535 )
                {
                    uint16_t nxdnid = (uint16_t)parsedId;
                    // The DMR ID stays 0, CNxdnProtocol::RxTask looks it up when a call
                    // starts: a lookup for each row would keep the voice threads waiting
                    // for the DMR list
                    CCallsign cs;
                    cs.SetCallsign(callsignStr, false);

                    if ( cs.IsValid() )
                    {
                        ok = true;
                        // Every ID gets its callsign, the first row wins for a
                        // duplicate ID. A callsign with several IDs (one per
                        // radio) maps back to the first of them.
                        auto idResult = m_NewCallsignMap.insert(
                            std::pair<uint16_t, CCallsign>(nxdnid, cs));

                        if ( idResult.second )
                        {
                            m_NewNxdnIdMap.insert(
                                std::pair<CCallsign, uint16_t>(cs, nxdnid));

                            ++count;
                        }
                    }
                }
            }
        }

        if ( nextLine == NULL )
            break;

        line = nextLine;
    }

    delete[] workbuf;

    // Do not replace the current database with an empty or invalid result.
    if ( !ok )
    {
        std::cout << "ERROR: No valid NXDN IDs found in database from "
                  << m_LastSource << std::endl;
        return false;
    }

    std::cout << "Read " << count << " NXDN IDs from "
              << m_LastSource << " database" << std::endl;

    return true;
}
