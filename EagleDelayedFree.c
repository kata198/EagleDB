/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleDelayedFree.c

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

#include <stdlib.h>
#include <stdint.h>
#include <unistd.h>
#include <time.h>

#include "eagle_opt.h"

#include "EagleTypes.h"

#include "EagleDelayedFree.h"

#include "jemalloc_or_slow.h"

#include "HashMap.h"

#define DEFAULT_BUCKETS_DELAYED_FREE 4096

#define USEC_TO_SEC 1000000

// Wake up every second
#define EAGLE_DELAYFREE_REAPER_SLEEP_INTERVAL (USEC_TO_SEC * .5)


Eagle_DelayedFree_Queue *eagle_delayedfree_queue_create(void)
{
    Eagle_DelayedFree_Queue *ret;

    ret = je_malloc( sizeof(Eagle_DelayedFree_Queue) );

    ret->delayedFreeMap = hashmap_create( DEFAULT_BUCKETS_DELAYED_FREE );

    ret->keepGoing = true;

    return ret;

}

void eagle_delayedfree_queue_destroy( Eagle_DelayedFree_Queue *delayedFreeQueue )
{
    if ( delayedFreeQueue == NULL )
        return;

    if ( delayedFreeQueue->reaperThread != 0 )
    {
        eagle_delayedfree_reaper_stop_and_join( delayedFreeQueue );
    }
    hashmap_destroy( delayedFreeQueue->delayedFreeMap );

    je_free(delayedFreeQueue);

}


// Make sure we key on ptr address as fast hash, and don't allow duplicates
void eagle_delayedfree( Eagle_DelayedFree_Queue *delayedFreeQueue, void *item, FREE_FUNCTION *freeFunction, size_t delaySeconds)
{
    HashItem *delayedFreeItem;

    HashMap *delayedFreeMap;

    // If we have no delayed free queue (never initted), then just call the free function now. We should be single process
    if ( unlikely(delayedFreeQueue == NULL ) )
    {
        freeFunction(item);
        return;
    }

    delayedFreeMap = delayedFreeQueue->delayedFreeMap;


#if 0
    delayedFreeItem = hashmap_find_item_by_fast_hash( delayedFreeMap, (uint64_t) FAST_HASH_FUNC((void*)&item, sizeof(void*)) );

    // Do not allow a double free
    if ( delayedFreeItem )
        return;
#endif

    Eagle_DelayedFree_Item newItem;
    Multi64Hashes          newItemHashes;

    uint64_t fastHash;

    fastHash = FAST_HASH_FUNC((void*)&item, sizeof(void*));

    newItem = (Eagle_DelayedFree_Item) { .freeAt = time(NULL) + delaySeconds, .item=item, .freeFunction=freeFunction, .fastHash=fastHash };

    newItemHashes = (Multi64Hashes) { .fastHash = fastHash, .xxHash = { .low64=0, .high64=0 }, .sourceSize=sizeof(Eagle_DelayedFree_Item)};

    delayedFreeItem = hashitem_create_with_hashes( sized_ptr_t_create( &newItem, sizeof(Eagle_DelayedFree_Item) ), newItemHashes );

    hashmap_insert_item( delayedFreeMap, delayedFreeItem );

}


void _eagle_delayedfree_free_all_items( HashMap *delayedFreeMap )
{
    Eagle_DelayedFree_Item **allItems;
    size_t numItems;

    allItems = (Eagle_DelayedFree_Item **) hashmap_get_all_values( delayedFreeMap, &numItems);

    for ( size_t i=0; i < numItems; i++ )
    {
        Eagle_DelayedFree_Item *thisItem;

        thisItem = allItems[i];

        thisItem->freeFunction( thisItem->item );

        HashItem *oldItem;

        oldItem = hashmap_remove_by_fasthash( delayedFreeMap, thisItem->fastHash );

        je_free(oldItem);

    }

    je_free(allItems);

}

void *_eagle_delayedfree_reaper_target( void *arg )
{
    Eagle_DelayedFree_Queue *delayedFreeQueue;

    delayedFreeQueue = (Eagle_DelayedFree_Queue *)arg;

    time_t intervalStart;

    time( & intervalStart );

    HashMap *delayedFreeMap;

    delayedFreeMap = delayedFreeQueue->delayedFreeMap;

    size_t numSleeps = (EAGLE_DELAYFREE_REAPER_POLL_INTERVAL * USEC_TO_SEC ) / EAGLE_DELAYFREE_REAPER_SLEEP_INTERVAL;

    while ( 1 )
    {
        time_t now;


        for ( size_t i=0; i < numSleeps; i++ )
        {
            usleep( EAGLE_DELAYFREE_REAPER_SLEEP_INTERVAL );

            if ( delayedFreeQueue->keepGoing == false )
            {
                // Free all members
                _eagle_delayedfree_free_all_items( delayedFreeMap );

                goto __end;
            }
        }


        time(&now);


        if ( unlikely( now - intervalStart >= EAGLE_DELAYFREE_REAPER_POLL_INTERVAL ) )
        {
//            __after_time_now:
            Eagle_DelayedFree_Item **allItems;
            size_t numItems;

            allItems = (Eagle_DelayedFree_Item **) hashmap_get_all_values( delayedFreeMap, &numItems);

            for ( size_t i=0; i < numItems; i++ )
            {
                Eagle_DelayedFree_Item *thisItem;

                thisItem = allItems[i];

                if ( thisItem->freeAt <= now )
                {
                    thisItem->freeFunction( thisItem->item );

                    HashItem *oldItem;

                    oldItem = hashmap_remove_by_fasthash( delayedFreeMap, thisItem->fastHash );

                    je_free(oldItem);

                }

            }

            je_free(allItems);


            time( &intervalStart );
        }
        else
            continue;

    }

__end:

    delayedFreeQueue->reaperThread = 0;
    return NULL;

}

void eagle_delayedfree_reaper_start( Eagle_DelayedFree_Queue **delayedFreeQueue )
{

    if ( unlikely(delayedFreeQueue == NULL ) )
        return;

    pthread_attr_t threadAttr;

    pthread_attr_init( &threadAttr );

    // Do we care about this return? Maybe we should die if we cannot launch it, maybe we should NULL the delayed free queue
    if ( pthread_create( & delayedFreeQueue[0]->reaperThread, &threadAttr, & _eagle_delayedfree_reaper_target, *delayedFreeQueue ) != 0 )
    {

        eagle_delayedfree_queue_destroy( *delayedFreeQueue );

        *delayedFreeQueue = NULL; // TODO: This won't propigate
        return;
    }

    pthread_attr_destroy( & threadAttr );

}

void eagle_delayedfree_reaper_stop_and_join( Eagle_DelayedFree_Queue *delayedFreeQueue )
{
    if ( unlikely( delayedFreeQueue == NULL || delayedFreeQueue->reaperThread == 0) )
        return;

    delayedFreeQueue->keepGoing = false;
    pthread_join( delayedFreeQueue->reaperThread, NULL );
}


// vim: set ts=4 st=4 sw=4 expandtab :
