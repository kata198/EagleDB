/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleDatabaseStore.h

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

    EagleDatabaseStore - Methods handling the on-disk persistence of EagleDB.

        Loads EagleDump.c items to/from database file, validates disk format, etc.

**********************************************************************************/

#ifndef _EAGLE_DATABASE_STORE_H
#define _EAGLE_DATABASE_STORE_H

#include "EagleTypes.h"

#include "EagleDB.h"

// This can be split into major.minor if we need to, 32 bytes for each.
#define EAGLE_DATABASE_STORE_FORMAT_VERSION 1ULL

EagleDB *eagle_database_store_load(sized_ptr_t dbFileContents);

void eagle_database_store_save(EagleDB *eagleDB, const char *filename);
EagleDumpItem * eagle_database_store_save_and_return(EagleDB *eagleDB, const char *filename);

#endif
