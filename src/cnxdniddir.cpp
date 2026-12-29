//
//  cnxdniddir.cpp
//  xlxd
//
//  Created for NXDN Reflector peering support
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
#include "creflector.h"
#include "cnxdniddir.h"
#include "cdirectorycache.h"

////////////////////////////////////////////////////////////////////////////////////////
// constructor & destructor

CNxdnIdDir::CNxdnIdDir()
{
    m_pThread = NULL;
}

CNxdnIdDir::~CNxdnIdDir()
{
    Close();
}


////////////////////////////////////////////////////////////////////////////////////////
// init & close

bool CNxdnIdDir::Init(void)
{
    // Load content. In download mode the start does not wait for the server,
    // the thread then downloads the list.
    if ( GetLocalPath() != NULL )
        LoadCache();
    else
        Reload();

    // start  thread;
    m_pThread = new std::thread(CNxdnIdDir::Thread, this);

    return true;
}

void CNxdnIdDir::Close(void)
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

void CNxdnIdDir::Thread(CNxdnIdDir *This)
{
    // The first download, the start did not wait for it. Each list has its own delay, so
    // that the log lines do not come at the same time as those of the start or another list.
    if ( (This->GetLocalPath() != NULL) && !This->m_Stop.Wait(std::chrono::seconds(NXDNIDDB_START_DELAY)) )
    {
        This->Reload();
    }

    while ( !This->m_Stop.Wait(std::chrono::milliseconds(NXDNIDDB_REFRESH_RATE * 60000)) )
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

bool CNxdnIdDir::Reload(void)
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
        std::cout << "NXDN directory not updated, keeping " << m_CallsignMap.size() << " entries" << std::endl;
    }
    return ok;
}

// At the start of the download mode: use the local file and the copy of the last download

bool CNxdnIdDir::LoadCache(void)
{
    CBuffer buffer;
    ReadLocalFile();
    m_LastSource = GetCachePath();
    m_bHasList = CDirectoryCache::Read(m_LastSource, &buffer) && RefreshContent(buffer);
    if ( !m_bHasList )
    {
        std::cout << "No downloaded NXDN list in " << m_LastSource << " yet" << std::endl;
    }
    Replace(!m_NewCallsignMap.empty());
    return m_bHasList;
}

// Download mode: the entries of the local file are read first. The first entry with a
// key stays, so they win over the downloaded ones. The local file is never written.

void CNxdnIdDir::ReadLocalFile(void)
{
    CBuffer buffer;
    if ( (GetLocalPath() != NULL) && CDirectoryCache::Read(GetLocalPath(), &buffer) )
    {
        // also a last line without an end counts
        buffer.back() = '\n';
        buffer.Append((uint8)0);
        const std::string source = m_LastSource;
        m_LastSource = GetLocalPath();
        RefreshContent(buffer);
        m_LastSource = source;
    }
}

// In download mode, the name of the copy comes from the local file, but is never the same

std::string CNxdnIdDir::GetCachePath(void) const
{
    return (GetLocalPath() != NULL) ? std::string(GetLocalPath()) + DIRECTORY_CACHE_SUFFIX : std::string();
}

// Takes over the list that RefreshContent() has read, if it is usable

void CNxdnIdDir::Replace(bool ok)
{
    if ( ok )
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        m_CallsignMap.swap(m_NewCallsignMap);
        m_NxdnIdMap.swap(m_NewNxdnIdMap);
    }

    // free the replaced or unusable content, again without the lock
    m_NewCallsignMap.clear();
    m_NewNxdnIdMap.clear();
}


////////////////////////////////////////////////////////////////////////////////////////
// find

const CCallsign *CNxdnIdDir::FindCallsign(uint16_t nxdnid)
{
    auto found = m_CallsignMap.find(nxdnid);
    if ( found != m_CallsignMap.end() )
    {
        return &(found->second);
    }
    return NULL;
}

uint16_t CNxdnIdDir::FindNxdnId(const CCallsign &callsign)
{
    auto found = m_NxdnIdMap.find(callsign);
    if ( found != m_NxdnIdMap.end() )
    {
        return (found->second);
    }
    return 0;
}


////////////////////////////////////////////////////////////////////////////////////////
// syntax helpers

bool CNxdnIdDir::IsValidNxdnId(const char *sz)
{
    bool ok = false;
    size_t n = ::strlen(sz);
    // NXDN IDs are 1-65535 (max 5 digits)
    if ( (n > 0) && (n <= 5) )
    {
        ok = true;
        for ( size_t i = 0; (i < n) && ok; i++ )
        {
            ok = ::isdigit(sz[i]);
        }
        // Also validate range
        if ( ok )
        {
            int val = ::atoi(sz);
            ok = (val >= 1) && (val <= 65535);
        }
    }
    return ok;
}
