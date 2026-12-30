/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleServer_common.h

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

    EagleServer_common - Common flags between all the server/client components.

        This is only used for toggling unix socket, and can probably go away when that is refactored.

**********************************************************************************/

#ifndef _EAGLE_SERVER_COMMON_H
#define _EAGLE_SERVER_COMMON_H

// Use unix socket, if defined will use /tmp/eagle.sock otherwise will use port 1776
// TODO: PUT THIS IN A BETTER PLACE
//#define USE_UNIX_SOCKET 1


#endif
