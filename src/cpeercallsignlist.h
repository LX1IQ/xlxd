//
//  cpeercallsignlist.h
//  xlxd
//
//  Created by Jean-Luc Deltombe (LX3JL) on 31/01/2016.
//  Copyright © 2015 Jean-Luc Deltombe (LX3JL). All rights reserved.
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


#ifndef cpeercallsignlist_h
#define cpeercallsignlist_h


#include "main.h"
#include "ccallsignlist.h"

////////////////////////////////////////////////////////////////////////////////////////
// class

class CPeerCallsignList : public CCallsignList
{
public:
    // constructor
    CPeerCallsignList() {};

    // destructor
    virtual ~CPeerCallsignList() {};

    // file io
    bool LoadFromFile(const char *);

    // find by IP
    CCallsignListItem *FindListItemByIp(const CIp &);

    // native XLX entry with this callsign and address
    const CCallsignListItem *FindNativePeer(const CCallsign &, const CIp &) const;

    // store an address resolved without the list lock
    void UpdateIp(const CCallsignListItem &);

protected:
    // external entries that lead to a native XLX peer
    void CheckSecondPaths(void);
};


////////////////////////////////////////////////////////////////////////////////////////
#endif /* cpeercallsignlist_h */
