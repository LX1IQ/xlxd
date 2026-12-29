//
//  cysfnodedir.cpp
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
#include "creflector.h"
#include "cysfnodedir.h"
#include "cdirectorycache.h"


////////////////////////////////////////////////////////////////////////////////////////
// constructor & destructor

CYsfNodeDir::CYsfNodeDir()
{
    m_pThread = NULL;
}

CYsfNodeDir::~CYsfNodeDir()
{
    Close();
}


////////////////////////////////////////////////////////////////////////////////////////
// init & close

bool CYsfNodeDir::Init(void)
{
    // Load content. In download mode the start does not wait for the server,
    // the thread then downloads the list.
    if ( GetLocalPath() != NULL )
        LoadCache();
    else
        Reload();

    // start  thread;
    m_pThread = new std::thread(CYsfNodeDir::Thread, this);

    return true;
}

void CYsfNodeDir::Close(void)
{
    RequestStop();
    if ( m_pThread != NULL )
    {
        m_pThread->join();
        delete m_pThread;
        m_pThread = NULL;
    }
}

////////////////////////////////////////////////////////////////////////////////////////
// thread

void CYsfNodeDir::Thread(CYsfNodeDir *This)
{
    // The first download, the start did not wait for it. Each list has its own delay, so
    // that the log lines do not come at the same time as those of the start or another list.
    if ( (This->GetLocalPath() != NULL) && !This->m_Stop.Wait(std::chrono::seconds(YSFNODEDB_START_DELAY)) )
    {
        This->Reload();
    }

    while ( !This->m_Stop.Wait(std::chrono::milliseconds(YSFNODEDB_REFRESH_RATE * 60000)) )
    {

        // have lists files changed ?
        if ( This->NeedReload() && !This->m_Stop.Stopping() )
        {
               This->Reload();
        }
     }
}

////////////////////////////////////////////////////////////////////////////////////////
// Reload

// The only place that changes the content in use, together with LoadCache(). Download,
// files and reading the lists take long, so all this is done without the lock.
// If one step fails, the copy of the last download and the content in use stay as they are.

bool CYsfNodeDir::Reload(void)
{
    CBuffer buffer;
    CDirectoryCache cache(GetCachePath());
    bool ok = LoadContent(&buffer);
    if ( ok )
    {
        // only without any list so far, a new one is also used if it cannot be stored
        const bool stored = cache.Store(&buffer);
        if ( (ok = stored || !m_bHasList) )
        {
            ReadLocalFile();
            ok = RefreshContent(buffer) && ((stored && cache.Commit()) || !m_bHasList);
        }
    }
    Replace(ok);
    m_bHasList = m_bHasList || ok;
    if ( !ok )
    {
        std::cout << "YSF directory not updated, keeping " << size() << " entries" << std::endl;
    }
    return ok;
}

// At the start of the download mode: use the local file and the copy of the last download

bool CYsfNodeDir::LoadCache(void)
{
    CBuffer buffer;
    ReadLocalFile();
    m_LastSource = GetCachePath();
    m_bHasList = CDirectoryCache::Read(m_LastSource, &buffer) && RefreshContent(buffer);
    if ( !m_bHasList )
    {
        std::cout << "No downloaded YSF list in " << m_LastSource << " yet" << std::endl;
    }
    Replace(!m_NewNodes.empty());
    return m_bHasList;
}

// Download mode: the entries of the local file are read first. The first entry with a
// key stays, so they win over the downloaded ones. The local file is never written.

void CYsfNodeDir::ReadLocalFile(void)
{
    CBuffer buffer;
    if ( (GetLocalPath() != NULL) && CDirectoryCache::Read(GetLocalPath(), &buffer) )
    {
        // also a last line without an end counts
        buffer.back() = '\n';
        buffer.Append((uint8)0);
        const std::string source = m_LastSource;
        m_LastSource = GetLocalPath();
        m_bLocalFile = true;
        RefreshContent(buffer);
        m_bLocalFile = false;
        m_LastSource = source;
    }
}

// In download mode, the name of the copy comes from the local file, but is never the same

std::string CYsfNodeDir::GetCachePath(void) const
{
    return (GetLocalPath() != NULL) ? std::string(GetLocalPath()) + DIRECTORY_CACHE_SUFFIX : std::string();
}

// Takes over the list that RefreshContent() has read, if it is usable

void CYsfNodeDir::Replace(bool ok)
{
    if ( ok )
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        swap(m_NewNodes);
    }

    // free the replaced or unusable content, again without the lock
    m_NewNodes.clear();
}

////////////////////////////////////////////////////////////////////////////////////////
// find

bool CYsfNodeDir::FindFrequencies(const CCallsign &callsign, uint32 *txfreq, uint32 *rxfreq)
{
    auto found = find(callsign);
    if ( found != end() )
    {
        *txfreq = found->second.GetTxFrequency();
        *rxfreq = found->second.GetRxFrequency();
        return true;
    }
    else
    {
        *txfreq = g_Config.GetYsfNodeTxFreq();
        *rxfreq = g_Config.GetYsfNodeRxFreq();
        return false;
    }
}
