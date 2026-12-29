//
//  cdirectorycache.cpp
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

#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/stat.h>
#include "main.h"
#include "cdirectorycache.h"

#define DIRECTORYCACHE_SIZEMAX      (32*1024*1024)      // as for the download

////////////////////////////////////////////////////////////////////////////////////////
// constructor & destructor

CDirectoryCache::CDirectoryCache(const std::string &path)
    : m_Path(path), m_TempPath(path + ".tmp")
{
    // the temporary file is in the same folder, so that rename() can replace the copy in one step
    m_bTemp = false;
}

CDirectoryCache::~CDirectoryCache()
{
    if ( m_bTemp )
    {
        ::unlink(m_TempPath.c_str());
    }
}

////////////////////////////////////////////////////////////////////////////////////////
// operations

bool CDirectoryCache::Store(CBuffer *buffer)
{
    if ( m_Path.empty() )
    {
        return true;
    }

    int fd = ::open(m_TempPath.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644);
    if ( fd < 0 )
    {
        return Failed("open", m_TempPath);
    }
    m_bTemp = true;

    // without the zero byte at the end, which only the parsers need
    const std::size_t size = buffer->size() - 1;
    std::size_t done = 0;
    bool ok = true;
    while ( ok && (done < size) )
    {
        ssize_t n = ::write(fd, buffer->data() + done, size - done);
        if ( n > 0 )
        {
            done += (std::size_t)n;
        }
        else if ( (n == 0) || (errno != EINTR) )
        {
            ok = Failed("write", m_TempPath);
        }
    }
    // on the disk before the local copy is replaced, also for a sudden power loss
    if ( ok && (::fsync(fd) != 0) )
    {
        ok = Failed("write", m_TempPath);
    }
    if ( (::close(fd) != 0) && ok )
    {
        ok = Failed("write", m_TempPath);
    }

    CBuffer stored;
    if ( ok && (!Read(m_TempPath, &stored) || (stored.size() != buffer->size())) )
    {
        errno = EIO;
        ok = Failed("read", m_TempPath);
    }
    if ( ok )
    {
        buffer->swap(stored);
    }
    return ok;
}

bool CDirectoryCache::Commit(void)
{
    if ( m_Path.empty() )
    {
        return true;
    }
    if ( !m_bTemp || (::rename(m_TempPath.c_str(), m_Path.c_str()) != 0) )
    {
        return Failed("replace", m_Path);
    }
    m_bTemp = false;
    return true;
}

////////////////////////////////////////////////////////////////////////////////////////
// helpers

bool CDirectoryCache::Read(const std::string &path, CBuffer *buffer)
{
    buffer->clear();
    int fd = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if ( fd < 0 )
    {
        // a missing file is normal
        return (errno == ENOENT) ? false : Failed("open", path);
    }

    struct stat info;
    bool ok = (::fstat(fd, &info) == 0) && S_ISREG(info.st_mode) &&
              (info.st_size > 0) && (info.st_size <= DIRECTORYCACHE_SIZEMAX);
    if ( ok )
    {
        // the parsers expect a zero byte at the end
        const std::size_t size = (std::size_t)info.st_size;
        buffer->resize(size + 1, 0);
        std::size_t done = 0;
        while ( ok && (done < size) )
        {
            ssize_t n = ::read(fd, buffer->data() + done, size - done);
            if ( n > 0 )
            {
                done += (std::size_t)n;
            }
            else
            {
                ok = (n < 0) && (errno == EINTR);
            }
        }
        // and would stop at another one without notice
        ok = ok && (::memchr(buffer->data(), 0, size) == NULL);
    }
    ::close(fd);

    if ( !ok )
    {
        buffer->clear();
        std::cout << "No usable content in " << path << std::endl;
    }
    return ok;
}

bool CDirectoryCache::Failed(const char *what, const std::string &path)
{
    std::cout << "Cannot " << what << " " << path << ": " << ::strerror(errno) << std::endl;
    return false;
}
