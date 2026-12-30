/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleGlobal.c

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

    EagleGlobal - Global flags and conditions which affect the entire database.

        This should not be used unless absolutely mandatory.

        Currently used for global rw/readonly toggle and drain interface.

        One handler function may be registered to drain current writers to completion of statement,
            and will hold all write statements in a spin loop until complete. Readers continue unaware.

**********************************************************************************/

#include <stdlib.h>
#include <stdint.h>
#include <stdatomic.h>

#include "EagleTypes.h"

#include "EagleGlobal.h"

_Atomic EagleDBGlobal_Flags GLOBAL_EAGLDB_FLAGS = 0;
static pthread_mutex_t GLOBAL_WRITER_MUTEX = { 0 };
static bool            GLOBAL_WRITER_MUTEX_INITTED = false;

WRITE_DRAIN_HANDLER_FUNCTION_TYPE GLOBAL_WRITER_DRAIN_HANDLER_FUNC = NULL;

#define GLOBAL_WRITE_LOCK_SPIN_TIME_USEC 2000

void eagledb_global_spin_until_writes_allowed( void )
{
    do
    {
        EagleDBGlobal_Flags lclFlags;
        lclFlags = GLOBAL_EAGLDB_FLAGS; // Do an atomic fetch

        if ( lclFlags & EAGLEDB_GLOBAL_FLAGS_READONLY )
        {
            usleep ( GLOBAL_WRITE_LOCK_SPIN_TIME_USEC );
        }
        else
            break;
    } while ( 1 ) ;

    return;
}

void eagledb_global_set_global_readonly( void )
{
    if ( GLOBAL_WRITER_MUTEX_INITTED == false )
    {
        pthread_mutex_init( & GLOBAL_WRITER_MUTEX, NULL );
        GLOBAL_WRITER_MUTEX_INITTED = true;
    }

    pthread_mutex_lock( & GLOBAL_WRITER_MUTEX );

    GLOBAL_EAGLDB_FLAGS |= EAGLEDB_GLOBAL_FLAGS_READONLY;

    if ( GLOBAL_WRITER_DRAIN_HANDLER_FUNC != NULL )
        GLOBAL_WRITER_DRAIN_HANDLER_FUNC();

}

void eagledb_global_set_global_rw( void )
{

    if ( GLOBAL_WRITER_MUTEX_INITTED == false )
    {
        pthread_mutex_init( & GLOBAL_WRITER_MUTEX, NULL );
        GLOBAL_WRITER_MUTEX_INITTED = true;
    }


    GLOBAL_EAGLDB_FLAGS &= ~(EAGLEDB_GLOBAL_FLAGS_READONLY);

    pthread_mutex_unlock( & GLOBAL_WRITER_MUTEX );
}

void eagledb_global_set_drain_handler( WRITE_DRAIN_HANDLER_FUNCTION_TYPE  writeDrainHandlerFunc )
{
    GLOBAL_WRITER_DRAIN_HANDLER_FUNC = writeDrainHandlerFunc;
}


// vim: set ts=4 sw=4 st=4 expandtab :
