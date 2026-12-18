//
//  cxmlrecord.h
//  xlxd
//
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

#ifndef cxmlrecord_h
#define cxmlrecord_h

#include "main.h"
#include "ccallsign.h"
#include <cstring>
#include <cstdint>
#include <limits>

// Value records only. No clients, links or conversion buffers survive capture.
struct CXmlCallsign
{
    char call[CALLSIGN_LEN], suffix[CALLSUFFIX_LEN], module;

    void Capture(const CCallsign &source)
    {
        std::memcpy(call, source.m_Callsign, sizeof(call));
        std::memcpy(suffix, source.m_Suffix, sizeof(suffix));
        module = source.m_Module;
    }

    friend std::ostream &operator<<(std::ostream &out, const CXmlCallsign &id)
    {
        return id.Write(out);
    }

private:
    std::ostream &Write(std::ostream &out) const
    {
        // Use the original padded representation with private scratch storage.
        CCallsign value;
        std::memcpy(value.m_Callsign, call, sizeof(call));
        std::memcpy(value.m_Suffix, suffix, sizeof(suffix));
        value.m_Module = module;
        return out << value;
    }
};

inline void WriteXmlTime(std::ostream &out, const char *tag, std::time_t when)
{
    struct tm local;
    char text[100];
    if (::localtime_r(&when, &local) && std::strftime(text, sizeof(text), "%A %c", &local))
        out << "\t<" << tag << ">" << text << "</" << tag << ">\n";
}

// Serialize the captured POSIX seconds without a second calendar conversion
// or dependence on the output stream's locale, base or integer width.
inline void WriteXmlEpoch(std::ostream &out, const char *tag, std::time_t when)
{
    if (!out) return;
    if (when < 0 || when == std::time_t(-1))
    {
        // Explicitly unavailable: do not fall back to a zone-shifted legacy value.
        out << "\t<" << tag << "></" << tag << ">\n";
        return;
    }

    std::uintmax_t value = static_cast<std::uintmax_t>(when);
    char digits[std::numeric_limits<std::uintmax_t>::digits10 + 1];
    char *end = digits + sizeof(digits);
    char *first = end;
    do
    {
        *--first = static_cast<char>('0' + value % 10);
        value /= 10;
    } while (value);

    out << "\t<" << tag << ">";
    out.write(first, end - first);
    out << "</" << tag << ">\n";
}

struct CXmlLink
{
    std::time_t connected, heard;
    struct in_addr address;
    CXmlCallsign callsign;
    char protocol[sizeof("Terminal/AP")]; // Longest current name. Never truncate.

    bool Capture(const CCallsign &id, uint32 ip, const char *name,
                 std::time_t start, std::time_t last)
    {
        const size_t length = ::strnlen(name, sizeof(protocol));
        if (length == sizeof(protocol)) return false;
        std::memcpy(protocol, name, length + 1);
        callsign.Capture(id);
        address.s_addr = ip;
        connected = start;
        heard = last;
        return true;
    }

    template<typename Module>
    void Write(std::ostream &out, const Module &module) const
    {
        char ip[INET_ADDRSTRLEN];
        if (!::inet_ntop(AF_INET, &address, ip, sizeof(ip)))
        {
            out.setstate(std::ios::failbit);
            return;
        }
        out << "\t<Callsign>" << callsign << "</Callsign>\n"
            << "\t<IP>" << ip << "</IP>\n"
            << "\t<LinkedModule>" << module << "</LinkedModule>\n"
            << "\t<Protocol>" << protocol << "</Protocol>\n";
        WriteXmlTime(out, "ConnectTime", connected);
        WriteXmlTime(out, "LastHeardTime", heard);
        WriteXmlEpoch(out, "ConnectTimeEpoch", connected);
        WriteXmlEpoch(out, "LastHeardTimeEpoch", heard);
    }
};

struct CXmlPeer : CXmlLink
{
    char modules[NB_MODULES_MAX + 1];
    void WriteXml(std::ostream &) const;
};

struct CXmlNode : CXmlLink
{
    char module;
    void WriteXml(std::ostream &) const;
};

struct CXmlStation
{
    std::time_t heard;
    CXmlCallsign my, viaNode, viaPeer;
    char module;
    void WriteXml(std::ostream &) const;
};

#endif
