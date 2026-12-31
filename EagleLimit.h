/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleLimit.h

    Copyright (c) 2026 Timothy Savannah

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; version 2 of the License only.

    This program is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with this program as LICENSE; if not, see <https://www.gnu.org/licenses/>

SPDX-License-Identifier: GPL-2.0-only

    EagleLimit - Contain the data types and related methods to describing a LIMIT and an OFFSET

**********************************************************************************/
#ifndef _EAGLE_LIMIT_H
#define _EAGLE_LIMIT_H

#include "EagleTypes.h"


typedef struct
{
    size_t limitNumRecords;
    size_t offsetResultsBy;

} EagleLimit_Info;

#define eagle_limitinfo_create( _limitNumRecords, _offsetResultsBy ) ( (EagleLimit_Info) { .limitNumRecords = (_limitNumRecords), .offsetResultsBy=(_offsetResultsBy) } )

#define EAGLE_LIMIT_INFO_NULL ( (EagleLimit_Info) { 0 } )

#endif
