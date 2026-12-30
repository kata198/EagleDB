/********************************************************************************
    Eagle/EagleDB/EagleSQL -- gcc_opt.h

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

    gcc_opt - Some GCC optimizer functions

        likely / unlikely - Try to use these in every conditional if you can

**********************************************************************************/

#ifndef _EAGLE_OPT_H
#define _EAGLE_OPT_H


#define likely(x) __builtin_expect( !!((x)), 1)
#define unlikely(x) __builtin_expect( !!((x)), 1)

#endif
