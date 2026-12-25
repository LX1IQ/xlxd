//
//  ccallsign.h
//  xlxd
//
//  Created by Jean-Luc Deltombe (LX3JL) on 31/10/2015.
//  Copyright © 2015 Jean-Luc Deltombe (LX3JL). All rights reserved.
//  Copyright 2026 Andy Taylor (MW0MWZ)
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

#ifndef ccallsign_h
#define ccallsign_h

#include <iosfwd>

////////////////////////////////////////////////////////////////////////////////////////
// define

#define CALLSIGN_LEN        8
#define CALLSUFFIX_LEN      4


////////////////////////////////////////////////////////////////////////////////////////
// display text

// Text of one callsign, owned by the caller. The pointer from c_str() is valid
// as long as this object. All bytes after the text are zero, so fixed-width
// protocol fields can be copied from it.
class CCallsignText
{
public:
    const char *c_str(void) const             { return m_sz; }

private:
    friend class CCallsign;
    CCallsignText() : m_sz() {}

    // callsign, module, separator, suffix and terminator
    char    m_sz[CALLSIGN_LEN+1+3+CALLSUFFIX_LEN+1];
};

////////////////////////////////////////////////////////////////////////////////////////
// class

class CCallsign
{
    // XML needs all eight bytes even when GetCallsign replaces the last with a module.
    friend struct CXmlCallsign;
public:
    // contructors
    CCallsign();
    CCallsign(const char *, uint32 = 0);
    CCallsign(const CCallsign &);
    
    // destructor
    virtual ~CCallsign() {};
    
    // status
    bool IsValid(void) const;
    bool HasNumber(void) const;
    bool HasSuffix(void) const;
    bool HasModule(void) const                { return m_Module != ' '; }
    
    // set
    void SetCallsign(const char *, bool = true);
    void SetCallsign(const uint8 *, int, bool = true);
    void SetYsfCallsign(const char *);
    void SetNxdnCallsign(const char *);
    void SetP25Callsign(const char *);
    void SetDmrid(uint32, bool = true);
    void SetDmrid(const uint8 *, bool = true);
    void SetModule(char);
    void SetSuffix(const char *);
    void SetSuffix(const uint8 *, int);
    
    // modify
    void PatchCallsign(int, const uint8 *, int);
    
    // get
    void GetCallsign(uint8 *) const;
    void GetCallsignString(char *) const;
    // display text, never stored in the callsign: threads may format and copy
    // the same callsign at the same time
    CCallsignText GetText(void) const;
    // text and characters made safe to put inside a JSON string
    static void JsonSafe(char *);
    static char JsonSafe(char);
    uint32 GetDmrid(void) const             { return m_uiDmrid; }
    void GetSuffix(uint8 *) const;
    char GetModule(void) const              { return m_Module; }
    
    // compare
    bool HasSameCallsign(const CCallsign &) const;
    bool HasSameCallsignWithWildcard(const CCallsign &) const;
    bool HasLowerCallsign(const CCallsign &) const;
    bool HasSameModule(const CCallsign &) const;
   
    // operators
    CCallsign &operator =(const CCallsign &) = default;
    bool operator ==(const CCallsign &) const;
    bool operator <(const CCallsign &) const;
    friend std::ostream &operator <<(std::ostream &, const CCallsign &);
    
protected:
    // helper
    bool IsNumber(char) const;
    bool IsLetter(char) const;
    bool IsSpace(char) const;
    
protected:
    // data
    char    m_Callsign[CALLSIGN_LEN];
    char    m_Suffix[CALLSUFFIX_LEN];
    char    m_Module;
    uint32  m_uiDmrid;
};

////////////////////////////////////////////////////////////////////////////////////////
#endif /* ccallsign_h */
