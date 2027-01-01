/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleDelayedFree.h

    Copyright (c) 2026, 2027 Timothy Savannah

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

    EagleDelayedFree - Methods and worker to perform delayed frees.

        ALL data in Eagle should always be available to the read process.
        If we update a record, all of the old fields must remain viable while a process
        could be accessing them.

        So EagleDelayedFree provides the means to tag and punt an object to be freed
          at a later time by a dedicated reaper thread, after it is sure to be out of use.

        Also, may be more performant to free in the background.

        In single-process mode (eagle_sql_cli), there is no delayed free queue and
          these abstractions will lead to an immediate call of the destruction method.

**********************************************************************************/
#ifndef _EAGLE_DELAYED_FREE_H
#define _EAGLE_DELAYED_FREE_H

#include <stdlib.h>
#include <stdint.h>
#include <pthread.h>

#include "EagleTypes.h"

// Process delayed free list every 10 seconds
#define EAGLE_DELAYFREE_REAPER_POLL_INTERVAL 10

struct _HashMap_Struct;

typedef typeof(void (void *)) FREE_FUNCTION;

typedef struct
{
    time_t        freeAt;

    void *item;
    FREE_FUNCTION *freeFunction;

    uint64_t fastHash;

} Eagle_DelayedFree_Item;


typedef struct
{
    struct _HashMap_Struct *delayedFreeMap;

    pthread_t reaperThread;
    bool      keepGoing;

} Eagle_DelayedFree_Queue;


Eagle_DelayedFree_Queue *eagle_delayedfree_queue_create(void);

void eagle_delayedfree_queue_destroy( Eagle_DelayedFree_Queue *delayedFreeQueue );


// Make sure we key on ptr address as fast hash, and don't allow duplicates
void eagle_delayedfree( Eagle_DelayedFree_Queue *delayedFreeQueue, void *item, FREE_FUNCTION *freeFunction, size_t delaySeconds);


void eagle_delayedfree_reaper_start( Eagle_DelayedFree_Queue **delayedFreeQueue );

void eagle_delayedfree_reaper_stop_and_join( Eagle_DelayedFree_Queue *delayedFreeQueue );


#endif
