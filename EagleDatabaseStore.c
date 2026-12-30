/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleDatabaseStore.c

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

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>

#include "EagleDatabaseStore.h"

#include "EagleDB.h"
#include "EagleTypes.h"
#include "EagleDump.h"

#include "EaglePrint.h"

#include "jemalloc_or_slow.h"

static const char MAGIC_INTRO[] = "EAGLETBS";

// MAGIC_INTRO is 8 bytes, then 8 byte version
#define TOTAL_HEADER_SIZE 16

EagleDB *eagle_database_store_load(sized_ptr_t dbFileContents)
{
    char  *dbFileContentsData;
    size_t dbFileContentsSize;


    dbFileContentsSize = SIZED_PTR_SIZE(dbFileContents);

    if ( dbFileContentsSize < TOTAL_HEADER_SIZE )
    {
        pt_print_stderr(PT_STATSTR("Database size "), PT_UINT64( dbFileContentsSize ) , PT_STATSTR(" is too small to be an Eagle DB!\n"));
        return NULL;
    }

    if ( SIZED_PTR_AS( dbFileContents, uint64_t* )[0] != ((uint64_t*)MAGIC_INTRO)[0] )
    {
        pt_print_stderr(PT_STATSTR("Database file is not magical enough to be an Eagle DB!\n"));
        return NULL;
    }

    if ( SIZED_PTR_AS( dbFileContents, uint64_t* )[1] != EAGLE_DATABASE_STORE_FORMAT_VERSION )
    {
        pt_print_stderrln(PT_STATSTR("Database file has a mismatched version. Expected: "),
            PT_UINT64( EAGLE_DATABASE_STORE_FORMAT_VERSION ), PT_STATSTR(" but database is version: "), PT_UINT64( SIZED_PTR_AS( dbFileContents, uint64_t* )[1] )
        );
        return NULL;
    }

    EagleDumpItem *dbDump;

    dbDump = je_malloc( SIZED_PTR_SIZE(dbFileContents) - TOTAL_HEADER_SIZE  );

    memcpy(dbDump, & SIZED_PTR_AS(dbFileContents, char*) [ TOTAL_HEADER_SIZE ], SIZED_PTR_SIZE(dbFileContents) - TOTAL_HEADER_SIZE);

    EagleDB *ret;

    ret = eagledb_load(dbDump);

    je_free(dbDump);

    return ret;

}

void eagle_database_store_save(EagleDB *eagleDB, const char *filename)
{
    EagleDumpItem *dbDump;

    static const unsigned long long int version = EAGLE_DATABASE_STORE_FORMAT_VERSION;

    dbDump = eagledb_dump(eagleDB);

    FILE *outputFile = fopen(filename, "wb");
    fwrite(MAGIC_INTRO, 8, 1, outputFile);
    fwrite( & version, sizeof( unsigned long long int ), 1, outputFile ); // long long long long long long long
    fwrite(dbDump, sizeof(char), dbDump->numBytes + EAGLEDUMP_OFFSET_BYTES, outputFile);
    fclose(outputFile);

    je_free(dbDump);

}

EagleDumpItem * eagle_database_store_save_and_return(EagleDB *eagleDB, const char *filename)
{
    EagleDumpItem *dbDump;

    static const unsigned long long int version = EAGLE_DATABASE_STORE_FORMAT_VERSION;

    dbDump = eagledb_dump(eagleDB);

    FILE *outputFile = fopen(filename, "wb");
    fwrite(MAGIC_INTRO, 8, 1, outputFile);
    fwrite( & version, sizeof( unsigned long long int ), 1, outputFile );
    fwrite(dbDump, sizeof(char), dbDump->numBytes + EAGLEDUMP_OFFSET_BYTES, outputFile);
    fclose(outputFile);

    return dbDump;

}
