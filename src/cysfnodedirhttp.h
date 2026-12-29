//
//  cysfnodedirhttp.h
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

#ifndef cysfnodedirhttp_h
#define cysfnodedirhttp_h


#include "cysfnodedir.h"

////////////////////////////////////////////////////////////////////////////////////////

class CYsfNodeDirHttp : public CYsfNodeDir
{
public:
    // constructor
    CYsfNodeDirHttp() {}
    
    // destructor
    ~CYsfNodeDirHttp() {}
    
    // refresh
    bool LoadContent(CBuffer *);
    bool RefreshContent(const CBuffer &);
    
protected:
    // reload helpers
    bool NeedReload(void)  { return true; }
    const char *GetLocalPath(void) const;
};

////////////////////////////////////////////////////////////////////////////////////////
#endif /* cysfnodedirhttp_h */
