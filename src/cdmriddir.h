//
//  cdmriddir.h
//  xlxd
//
//  Created by Jean-Luc Deltombe (LX3JL) on 08/10/2016.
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

#ifndef cdmriddir_h
#define cdmriddir_h

#include "cstopwait.h"
#include <set>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netdb.h>
#include "cbuffer.h"
#include "ccallsign.h"

// compare function for std::map::find

struct CDmridDirCallsignCompare
{
    bool operator() (const CCallsign &cs1, const CCallsign &cs2) const
    { return cs1.HasLowerCallsign(cs2);}
};


////////////////////////////////////////////////////////////////////////////////////////

class CDmridDir
{
public:
    // constructor
    CDmridDir();
    
    // destructor
    virtual ~CDmridDir();
    
    // init & close
    virtual bool Init(void);
    virtual void Close(void);
    void RequestStop() { m_Stop.RequestStop(); }
    
    // locks
    void Lock(void)                                 { m_Mutex.lock(); }
    void Unlock(void)                               { m_Mutex.unlock(); }
    
    // refresh
    virtual bool LoadContent(CBuffer *)             { return false; }
    virtual bool RefreshContent(const CBuffer &)    { return false; }
    
    // find
    const CCallsign *FindCallsign(uint32);
    uint32 FindDmrid(const CCallsign &);
    
protected:
    // thread
    static void Thread(CDmridDir *);

    // reload helpers
    bool Reload(void);
    bool LoadCache(void);
    void Replace(bool);
    void ReadLocalFile(void);
    std::string GetCachePath(void) const;
    virtual const char *GetLocalPath(void) const     { return NULL; }    // only in download mode: local file with own entries
    virtual bool NeedReload(void)                    { return false; }
    bool IsValidDmrid(const char *);
    
protected:
	// data
    std::map <uint32, CCallsign> m_CallsignMap;
    std::map <CCallsign, uint32, CDmridDirCallsignCompare> m_DmridMap;

    // content being read. Only the thread that runs Reload() uses it, so it needs no lock
    std::map <uint32, CCallsign> m_NewCallsignMap;
    std::map <CCallsign, uint32, CDmridDirCallsignCompare> m_NewDmridMap;
    std::set<uint32> m_LocalIds;    // IDs of the local file, in download mode
    std::string m_LastSource;
    bool m_bHasList = false;        // the content in use comes from a complete list, not only from the local file
    
    // Lock()
    std::mutex          m_Mutex;
           
    // thread
    CStopWait          m_Stop;
    std::thread         *m_pThread;

};

////////////////////////////////////////////////////////////////////////////////////////
#endif /* cdmriddir_h */
