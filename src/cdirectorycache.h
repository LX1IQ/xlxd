//
//  cdirectorycache.h
//  xlxd
//
//  Local copies of the downloaded DMR, YSF and NXDN lists. A download goes into a
//  temporary file first. This file replaces the copy only after its content was checked.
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

#ifndef cdirectorycache_h
#define cdirectorycache_h

#include <string>
#include "cbuffer.h"

////////////////////////////////////////////////////////////////////////////////////////

class CDirectoryCache
{
public:
    // constructor. With an empty path there is no local copy, Store() and Commit() then do nothing
    CDirectoryCache(const std::string &path);

    // destructor. Removes the temporary file if Commit() did not use it
    virtual ~CDirectoryCache();

    // Read a whole file. On success the buffer holds the content, followed by a zero byte.
    static bool Read(const std::string &path, CBuffer *);

    // Write the downloaded list to the temporary file and read it back from there.
    // The buffer keeps the download if this fails.
    bool Store(CBuffer *);

    // Replace the local copy by the temporary file, in one step
    bool Commit(void);

protected:
    // helpers
    static bool Failed(const char *, const std::string &);

protected:
    // data
    std::string     m_Path;
    std::string     m_TempPath;
    bool            m_bTemp;
};

////////////////////////////////////////////////////////////////////////////////////////
#endif /* cdirectorycache_h */
