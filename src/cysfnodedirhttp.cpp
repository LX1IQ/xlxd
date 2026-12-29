//
//  cysfnodedirhttp.cpp
//  xlxd
//
//  Created by Jean-Luc Deltombe (LX3JL) on 08/10/2019.
//  Copyright © 2019 Jean-Luc Deltombe (LX3JL). All rights reserved.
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
#include "cysfnodedirhttp.h"

#if (YSFNODEDB_USE_RLX_SERVER == 1)
CYsfNodeDirHttp g_YsfNodeDir;
#endif


////////////////////////////////////////////////////////////////////////////////////////
// refresh

bool CYsfNodeDirHttp::LoadContent(CBuffer *buffer)
{
    // get file from xlxapi server
    m_LastSource = "xlxapi.rlx.lu";
    return CHttpDownload("xlxapi.rlx.lu", "api/exportysfrepeaters.php", 80, "xlxd", 5, m_Stop).Get(buffer);
}

// local file with own entries, in the format of the list. They win over the downloaded ones
const char *CYsfNodeDirHttp::GetLocalPath(void) const
{
    return g_Config.GetPath("YSFNODEDB_PATH");
}

bool CYsfNodeDirHttp::RefreshContent(const CBuffer &buffer)
{
    bool ok = false;

    // scan buffer
    if ( buffer.size() > 0 )
    {
        // crack it
        char *ptr1 = (char *)buffer.data();
        char *ptr2;
        
        // get next line
        while ( (ptr2 = ::strchr(ptr1, '\n')) != NULL )
        {
            *ptr2 = 0;
            // get items
            char *callsign;
            char *txfreq;
            char *rxfreq;
            char *next = NULL;
            if ( ((callsign = ::strtok_r(ptr1, ";", &next)) != NULL) )
            {
                if ( ((txfreq = ::strtok_r(NULL, ";", &next)) != NULL) )
                {
                    if ( ((rxfreq = ::strtok_r(NULL, ";", &next)) != NULL) )
                    {
                        // new entry. Its DMR ID is not used and stays 0: a lookup for each
                        // row would keep the voice threads waiting for the DMR list
                        CCallsign cs;
                        cs.SetCallsign(callsign, false);
                        CYsfNode node(cs, atoi(txfreq), atoi(rxfreq));
                        // CYsfNode checks only the callsign. An entry of the local file replaces
                        // a downloaded one, so it must have both frequencies
                        const bool usable = !m_bLocalFile || ((atoi(txfreq) > 0) && (atoi(rxfreq) > 0));
                        if ( cs.IsValid() && node.IsValid() && usable )
                        {
                            ok = true;
                            m_NewNodes.insert(std::pair<CCallsign, CYsfNode>(cs, node));
                        }
                    }
                }
            }
            // next line
            ptr1 = ptr2+1;
        }
    }
    
    // report
    std::cout << "Read " << m_NewNodes.size() << " YSF nodes from " << m_LastSource << " database " << std::endl;
    
    // done
    return ok;
}
