/********************************************************************************
    Eagle/EagleDB/EagleSQL -- eagle_time.h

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

    eagle_time - Helper functions to gather timing information

**********************************************************************************/

#ifndef _EAGLE_TIME_H
#define _EAGLE_TIME_H

#include <stdint.h>
#include <time.h>

#define get_time_ms( _storeInto) do { struct timespec _ts; timespec_get(&_ts, TIME_UTC); _storeInto = (int64_t) _ts.tv_sec * 1000LL + (_ts.tv_nsec / 1000000L); } while(0)

#define get_time_100ns(_storeInto) do { \
    struct timespec _ts; \
    timespec_get(&_ts, TIME_UTC); \
    _storeInto = (int64_t)_ts.tv_sec * 10000000LL + (_ts.tv_nsec / 100L); \
} while(0)

#define accumulate_time_100ns(_accum, _start) do { \
    int64_t _now; \
    get_time_100ns(_now); \
    _accum += (_now - _start); \
    _start = _now; \
} while(0)

#if 0
inline int64_t time_ms(void) 
{
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);

    long long ms = (long long)ts.tv_sec * 1000LL + (ts.tv_nsec / 1000000L);
}
#endif

#endif
