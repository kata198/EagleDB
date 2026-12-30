/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleFortunes.h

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

    EagleFortunes - fortune support for eagle!

Birthday present for EagleDB (one month, 279 commits).

commit dca44549ba68aa783254213e786f4bb20021d85e
Author: Tim Savannah <kata198@gmail.com>
Date:   Thu Jul 30 03:01:18 2026 -0400

    Happy 1 month birthday, EagleDB!
    
    Fortunes are added
    Endless Possibilities
    When Eagles Are Free

**********************************************************************************/
/* EagleFortunes.h
 *
 * Birthday present for EagleDB (one month, 279 commits).
 */

#ifndef _EAGLE_FORTUNES_H
#define _EAGLE_FORTUNES_H

extern const char **EAGLE_FORTUNES_CURRENT;

// Can be used without an external load
const char *eagle_fortunes_get_random(void);


bool eagle_fortunes_load_from_filename(char *filename);
void eagle_fortunes_restore_default(void);

#endif

// vim: set ts=4 sw=4 ts=4 expandtab :
