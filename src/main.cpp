//
//  main.cpp
//  xlxd
//
//  Created by Jean-Luc Deltombe (LX3JL) on 31/10/2015.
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

#include "main.h"
#include "creflector.h"
#include "cudpsocket.h"
#include "cconfig.h"
#include "ctranscoder.h"

#include "csyslog.h"
#include <sys/stat.h>
#include <sys/file.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <fcntl.h>
#include <unistd.h>
#include <signal.h>
#include <pthread.h>
#include <limits.h>
#include <cerrno>
#include <cstdio>
#include <cstring>


////////////////////////////////////////////////////////////////////////////////////////
// global objects

CReflector  g_Reflector;

////////////////////////////////////////////////////////////////////////////////////////
// function declaration

#include "cusers.h"

namespace
{
// Block before fork and worker creation. Only the main thread unmasks
// these signals, atomically with sleeping, so no wakeup can be lost.
volatile sig_atomic_t stopRequested = 0;
sigset_t waitMask;

void RequestStop(int)
{
    stopRequested = 1;
}

bool PrepareSignals()
{
    sigset_t stops;
    sigemptyset(&stops);
    sigaddset(&stops, SIGTERM);
#ifndef RUN_AS_DAEMON
    sigaddset(&stops, SIGINT);
#endif
    if ( pthread_sigmask(SIG_BLOCK, &stops, &waitMask) != 0 ) return false;
    struct sigaction action = {};
    action.sa_handler = RequestStop;
    sigemptyset(&action.sa_mask);
    sigdelset(&waitMask, SIGTERM);
    if ( sigaction(SIGTERM, &action, nullptr) != 0 ) return false;
#ifndef RUN_AS_DAEMON
    sigdelset(&waitMask, SIGINT);
    if ( sigaction(SIGINT, &action, nullptr) != 0 ) return false;
#endif
    return true;
}

bool Stopping()
{
    sigset_t pending;
    if ( stopRequested || sigpending(&pending) != 0 ) return true;
#ifndef RUN_AS_DAEMON
    if ( sigismember(&pending, SIGINT) ) return true;
#endif
    return sigismember(&pending, SIGTERM);
}

bool RunUntilStop()
{
    using namespace std::chrono;
    while ( !Stopping() )
    {
        const auto due = steady_clock::now() + seconds(CONFIG_RELOAD_PERIOD);
        while ( !stopRequested )
        {
            const auto left = duration_cast<nanoseconds>(due - steady_clock::now()).count();
            if ( left <= 0 ) break;
            timespec timeout = { time_t(left / 1000000000), long(left % 1000000000) };
            if ( pselect(0, nullptr, nullptr, nullptr, &timeout, &waitMask) < 0 && errno != EINTR )
                return false;
        }
        if ( Stopping() ) break;
        g_Config.Reload();
        g_Transcoder.SetServer(g_Config.GetTranscoderHost());
#if !defined(RUN_AS_DAEMON) && defined(DEBUG_DUMPFILE)
        g_Reflector.m_DebugFile.close();
#endif
    }
    return true;
}

// Keep the lock until exit. A replaced path or changed PID belongs to
// somebody else. The configured PID directory must be administrator-owned.
class PidFile
{
    const char *path;
    int fd = -1;
    char record[32];
    int length = 0;

public:
    explicit PidFile(const char *name) : path(name) {}
    bool Publish()
    {
        fd = open(path, O_RDWR | O_CREAT | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0644);
        struct stat st;
        if ( fd < 0 || fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_nlink != 1 ||
             flock(fd, LOCK_EX | LOCK_NB) || ftruncate(fd, 0) )
            return false;
        length = snprintf(record, sizeof(record), "%ld\n", long(getpid()));
        return write(fd, record, length) == length && Matches();
    }
    bool Matches() const
    {
        struct stat opened, current;
        char data[sizeof(record)];
        return length && !fstat(fd, &opened) && !lstat(path, &current) &&
               opened.st_dev == current.st_dev && opened.st_ino == current.st_ino &&
               pread(fd, data, sizeof(data), 0) == length && !memcmp(data, record, length);
    }
    ~PidFile()
    {
        if ( fd < 0 ) return;
        if ( Matches() && unlink(path) ) std::cerr << "Cannot remove owned PID file" << std::endl;
        close(fd);
    }
};

#ifdef RUN_AS_DAEMON
// Acknowledge the child's readiness before the forking parent exits.
// EOF in either direction is a failed startup, including parent loss.
bool ReceiveReady(int fd)
{
    if ( fd >= FD_SETSIZE ) return false;
    while ( !Stopping() )
    {
        fd_set readSet;
        FD_ZERO(&readSet);
        FD_SET(fd, &readSet);
        if ( pselect(fd + 1, &readSet, nullptr, nullptr, nullptr, &waitMask) < 0 )
        {
            if ( errno == EINTR ) continue;
            return false;
        }
        char byte;
        return read(fd, &byte, 1) == 1 && byte == 'R' && !Stopping();
    }
    return false;
}

bool SendReady(int fd)
{
    return !Stopping() && send(fd, "R", 1, MSG_NOSIGNAL) == 1;
}
#endif
}

int main(int argc, const char * argv[])
{
#ifdef RUN_AS_DAEMON
    
    // redirect cout, cerr and clog to syslog
    syslogns::redirect cout_redir(std::cout);
    syslogns::redirect cerr_redir(std::cerr);
    syslogns::redirect clog_redir(std::clog);
#endif

    // check arguments, the callsign and IPs used to be arguments and are now in xlxd.ini
    if ( argc != 2 )
    {
        std::cout << "Usage: xlxd xlxd.ini" << std::endl;
        std::cout << "example: xlxd /xlxd/xlxd.ini" << std::endl;
        std::cout << "The callsign, listen IP and transcoder IP are now set in xlxd.ini" << std::endl;
        return 1;
    }

    // load the settings
    if ( !g_Config.Load(argv[1]) )
    {
        std::cout << "Error loading " << argv[1] << ", xlxd not started" << std::endl;
        return 1;
    }

    if ( !PrepareSignals() )
    {
        std::cerr << "Cannot establish shutdown signal ownership" << std::endl;
        return EXIT_FAILURE;
    }
    std::string path = g_Config.GetPath("PID_PATH");
    if ( path.empty() ) return EXIT_FAILURE;

#ifdef RUN_AS_DAEMON
    // Resolve a relative PID path before the daemon changes directory.
    if ( path[0] != '/' )
    {
        char cwd[PATH_MAX];
        if ( !getcwd(cwd, sizeof(cwd)) ) return EXIT_FAILURE;
        path = std::string(cwd) + "/" + path;
    }
    // Keep the handshake and runtime descriptors out of the stdio slots,
    // even if the launcher left some descriptors closed.
    for ( int fd = 0; fd <= STDERR_FILENO; ++fd )
        if ( fcntl(fd, F_GETFD) < 0 && open("/dev/null", O_RDWR) != fd )
            return EXIT_FAILURE;
    int channel[2];
    if ( socketpair(AF_UNIX, SOCK_STREAM, 0, channel) ) return EXIT_FAILURE;
    pid_t pid = fork();
    if ( pid < 0 ) return EXIT_FAILURE;
    if ( pid > 0 )
    {
        close(channel[1]);
        const bool ready = ReceiveReady(channel[0]) && SendReady(channel[0]);
        close(channel[0]);
        if ( !ready ) std::cerr << "Daemon startup not confirmed" << std::endl;
        return ready ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    close(channel[0]);
    umask(0);
    if ( setsid() < 0 || chdir("/") < 0 ) return EXIT_FAILURE;
    const int sink = open("/dev/null", O_RDWR);
    if ( sink < 0 ) return EXIT_FAILURE;
    for ( int fd = 0; fd <= STDERR_FILENO; ++fd )
        if ( dup2(sink, fd) < 0 ) return EXIT_FAILURE;
    close(sink);
#endif

    PidFile pidFile(path.c_str());
    bool started = false, ok = false;
    try
    {
        std::cout << "Starting xlxd " << XLXD_RELEASE_VERSION << std::endl << std::endl;
        g_Reflector.SetCallsign(g_Config.GetCallsign());
        g_Reflector.SetListenIp(CIp(g_Config.GetListenIp()));
        g_Transcoder.SetServer(g_Config.GetTranscoderHost());
        started = !Stopping() && g_Reflector.Start();
        bool ready = started && !Stopping() && pidFile.Publish();
#ifdef RUN_AS_DAEMON
        ready = ready && SendReady(channel[1]) && ReceiveReady(channel[1]);
        close(channel[1]);
#endif
        if ( ready )
        {
            std::cout << "Reflector " << g_Reflector.GetCallsign()
                      << " started and listening on " << g_Reflector.GetListenIp() << std::endl;
            CUdpSocket::LogDscpStatus();
            ok = RunUntilStop();
        }
        else
            std::cerr << "Startup, PID publication or readiness handshake failed" << std::endl;
    }
    catch (...)
    {
        std::cerr << "Reflector startup or reload failed" << std::endl;
    }
    if ( started )
    {
        if ( g_Reflector.Stop() != CReflector::State::Stopped ) return EXIT_FAILURE;
        std::cout << "Reflector stopped" << std::endl;
    }
    return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
