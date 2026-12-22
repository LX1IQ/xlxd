//
//  cprotocols.cpp
//  xlxd
//
//  Created by Jean-Luc Deltombe (LX3JL) on 01/11/2015.
//  Copyright © 2015 Jean-Luc Deltombe (LX3JL). All rights reserved.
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
#include "cdextraprotocol.h"
#include "cdplusprotocol.h"
#include "cdcsprotocol.h"
#include "cxlxprotocol.h"
#include "cdmrplusprotocol.h"
#include "cdmrmmdvmprotocol.h"
#include "cysfprotocol.h"
#include "cg3protocol.h"
#include "cimrsprotocol.h"
#include "cm17protocol.h"
#include "cnxdnprotocol.h"
#include "cp25protocol.h"
#include "cprotocols.h"


////////////////////////////////////////////////////////////////////////////////////////
// constructor

CProtocols::CProtocols()
{
    for ( int i = 0; i < m_Protocols.size(); i++ )
    {
        m_Protocols[i] = NULL;
    }
}

////////////////////////////////////////////////////////////////////////////////////////
// destructor

CProtocols::~CProtocols()
{
    m_Mutex.lock();
    {
        for ( int i = 0; i < m_Protocols.size(); i++ )
        {
           delete m_Protocols[i];
        }
    }
    m_Mutex.unlock();
}

////////////////////////////////////////////////////////////////////////////////////////
// initialization

bool CProtocols::Init(void)
{
    bool ok = true;
    
    std::lock_guard<std::mutex> lock(m_Mutex);
    {
        // create and initialize DEXTRA
        delete m_Protocols[0];
        m_Protocols[0] = new CDextraProtocol;
        ok &= m_Protocols[0]->Init();
        
        // create and initialize DPLUS
        delete m_Protocols[1];
        m_Protocols[1] = new CDplusProtocol;
        ok &= m_Protocols[1]->Init();
        
        // create and initialize DCS
        delete m_Protocols[2];
        m_Protocols[2] = new CDcsProtocol;
        ok &= m_Protocols[2]->Init();
        
        // create and initialize XLX - interlink
        delete m_Protocols[3];
        m_Protocols[3] = new CXlxProtocol;
        ok &= m_Protocols[3]->Init();
        
        // create and initialize DMRPLUS
        delete m_Protocols[4];
        m_Protocols[4] = new CDmrplusProtocol;
        ok &= m_Protocols[4]->Init();
        
        // create and initialize DMRMMDVM
        delete m_Protocols[5];
        m_Protocols[5] = new CDmrmmdvmProtocol;
        ok &= m_Protocols[5]->Init();
        
        // create and initialize YSF
        delete m_Protocols[6];
        m_Protocols[6] = new CYsfProtocol;
        ok &= m_Protocols[6]->Init();

        // create and initialize G3
        delete m_Protocols[7];
        m_Protocols[7] = new CG3Protocol;
        ok &= m_Protocols[7]->Init();

        // create and initialize IMRS
        delete m_Protocols[8];
        m_Protocols[8] = new CImrsProtocol;
        ok &= m_Protocols[8]->Init();

        // create and initialize M17
        delete m_Protocols[9];
        m_Protocols[9] = new CM17Protocol;
        ok &= m_Protocols[9]->Init();

        // create and initialize NXDN (peer-only)
        delete m_Protocols[10];
        m_Protocols[10] = new CNxdnProtocol;
        ok &= m_Protocols[10]->Init();

        // create and initialize P25 (peer-only)
        delete m_Protocols[11];
        m_Protocols[11] = new CP25Protocol;
        ok &= m_Protocols[11]->Init();

        // no protocol thread runs before all are ready, and none if one failed
        for ( size_t i = 0; ok && (i < m_Protocols.size()); i++ )
        {
            m_Protocols[i]->StartThreads();
        }
    }

   
    // done
    return ok;
}

void CProtocols::Close(void)
{
    // Single coordinator, after Init has unwound and routers have joined.
    // The collection is stable through Close. Never hold its lock over joins.
    std::exception_ptr failure;
    for ( auto *protocol : m_Protocols )
    {
        if ( !protocol ) continue;
        try
        {
            protocol->Close();
        }
        catch (...)
        {
            // Other handlers still own independent ordinary close work.
            if ( !failure ) failure = std::current_exception();
        }
    }
    if ( failure ) std::rethrow_exception(failure);
}
