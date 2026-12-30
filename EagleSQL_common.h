/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleSQL_common.h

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

    EagleSQL_common - The common core of the Eagle SQL engine.

        This handles all the parsing of SQL into types that Eagle can use, many of the rules of validation, printing results, etc.

        It is used both by the combined client eagle_sql_cli and EagleServer.

        SQL-stuff should go here, and anything client-side parsing should go here (even though we parse server side)


        Much of this code could use a rewrite, a lot of it is copied-and-pasted around, and a lot of it has changed or been partially refactored throughout development.
        
        It is efficient and performs fine, doesn't show up in profiling at all... but is a bit of a pain to maintain. Uses a ton of gotos and long methods, and weird unpredictable methods.

        Coding style is kinda mixed in this file as well, just because I was so used to camel case function names like parseSomething(). 

        But it does the job very well! Commands are parsed and a common execute**Prefix** command is issued. 

        
      Eventually I plan on designing and implemnting a semi programming language as an extension of SQL, which will be referenced here... something that can do basic determinstic actions off results returned,
        so drivers can be automated instead of a servlet doing "fetch values.... update values....... do this... do that..." just do it all within the engine.


    Used by EagleServer.c and eagle_sql_cli.c and probably by proxy on other EagleServer* and EagleSQL* functions

**********************************************************************************/
#ifndef _EAGLE_SQL_COMMON_H
#define _EAGLE_SQL_COMMON_H

#include <stddef.h>

#include "EagleTypes.h"
#include "EaglePrint.h"

#include "HashMap.h"

#include "EagleDB.h"


#define MAX_NUM_FIELDS 32
#define OUTPUT_LIKE_SQLITE3 1


extern char *LOADED_DB_FILENAME;

extern bool DID_ANY_WRITES;

extern HashMap *clientOptionsFieldDisplayMap;

sized_ptr_t read_file(char *filename);
void * big_buffer_alloc(char **bigBufferPtr, size_t size);

int executeCommand(EagleDB *db, sized_ptr_t cmd, char **bigBuffer);
sized_ptr_t getNextCommand(char **nextLoadedContentsPtr, char *endPtr);

void eaglesql_drain_writers( void );

extern bool PRINT_NUM_ROWS_RETURNED;

#endif
