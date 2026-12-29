//
//  cdmriddirhttp.cpp
//  xlxd
//
//  Created by Jean-Luc Deltombe (LX3JL) on 29/12/2017.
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
#include "main.h"
#include "cconfig.h"
#include "chttpdownload.h"
#include "cdmriddirhttp.h"

#if (DMRIDDB_USE_RLX_SERVER == 1)
CDmridDirHttp g_DmridDir;
#endif




////////////////////////////////////////////////////////////////////////////////////////
// refresh

bool CDmridDirHttp::LoadContent(CBuffer *buffer)
{
    // get file from xlxapi server
    m_LastSource = "xlxapi.rlx.lu";
    return CHttpDownload("xlxapi.rlx.lu", "api/exportdmr.php", 80, "xlxd", 5, m_Stop).Get(buffer);
}

// local file with own entries, in the format of the list. They win over the downloaded ones
const char *CDmridDirHttp::GetLocalPath(void) const
{
    return g_Config.GetPath("DMRIDDB_PATH");
}

bool CDmridDirHttp::RefreshContent(const CBuffer &buffer)
{
    bool ok = false;

    // scan file
    if ( buffer.size() > 0 )
    {
        char *ptr1 = (char *)buffer.data();
        char *ptr2;
        // get next line
        while ( (ptr2 = ::strchr(ptr1, '\n')) != NULL )
        {
            *ptr2 = 0;
            // get items
            char *dmrid;
            char *callsign;
            char *next = NULL;
            if ( ((dmrid = ::strtok_r(ptr1, ";", &next)) != NULL) && IsValidDmrid(dmrid) )
            {
                if ( ((callsign = ::strtok_r(NULL, ";", &next)) != NULL) )
                {
                    // new entry
                    uint32 ui = atoi(dmrid);
                    CCallsign cs(callsign, ui);
                    if ( cs.IsValid() )
                    {
                        ok = true;
                        // an ID in the local file keeps its callsign
                        if ( m_LocalIds.find(ui) == m_LocalIds.end() )
                        {
                            m_NewCallsignMap.insert(std::pair<uint32,CCallsign>(ui, cs));
                            m_NewDmridMap.insert(std::pair<CCallsign,uint32>(cs,ui));
                        }
                    }
                }
            }
            // next line
            ptr1 = ptr2+1;
        }
    }
    
    // report
    std::cout << "Read " << m_NewDmridMap.size() << " DMR ids from " << m_LastSource << " database " << std::endl;
    
    // done
    return ok;
}
