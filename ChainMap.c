/********************************************************************************
    Eagle/EagleDB/EagleSQL -- ChainMap.c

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

    ChainMap - An implementation of a two-level ChainMap where each bucket contains
                a list of HEAD nodes matching a given hash.

                Every member of the chain shares the same value/hash, so everything
                  is naturally grouped by value.

                This is heavier than the HashMap chainmap in all the fast cases and does not perform
                out of order nearly as well, but generally does a lot less work in
                the process, so results are better for some work types.

                Used for bytes indexes and various calculations throughout the db

**********************************************************************************/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stddef.h>
#include <fcntl.h>
#include <unistd.h>
#include <pthread.h>

#include "EagleTypes.h"

#include "jemalloc_or_slow.h"

#include "EagleDump.h"

#include "HashMap.h"

#include "ChainMap.h"

#include "EaglePrint.h"

#include "eagle_opt.h"

#include "eagle_hash.h"



static void *NULL_PTR_PTR[1] = { NULL };

/* HashMap but instead of buckets full of items with hashes we compare, we have buckets that match each hash */

static bool multi64_hashes_is_same2(const Multi64Hashes firstHash, const Multi64Hashes otherHash)
{
    // memcmp will check the entire structure, including the sourceSize.
    //   So effectively we need fastHash to match, xxHash128 to match, and the source size to be the same.
    //   This will never mismatch.
    return !!(memcmp(&firstHash, &otherHash, sizeof(Multi64Hashes)) == 0);
#if 0
    if ( firstHash.fastHash != otherHash.fastHash )
        return 0;

    if ( ! XXH128_isEqual(firstHash.xxHash, otherHash.xxHash ) )
        return 0;

    return 1;
#endif
}

ChainMap *chainmap_create(size_t numBuckets)
{
    ChainMap *ret;

    if ( unlikely(numBuckets == 0 ) )
        return NULL;

    size_t tmpPow2 = 2; // Support 1 bucket? we could start at 1.  ChainMap seems too heavy for that

    // Force numBuckets to be a power of 2
    while( tmpPow2 < numBuckets )
        tmpPow2 <<= 1;

    numBuckets = tmpPow2;

    // Allocate buckets and bucketTails into one block
    ret = je_malloc(sizeof(ChainMap) + sizeof(ChainMap_ChainStart *) * (numBuckets));

    ret->numBuckets = numBuckets;

    ret->totalNumItems = 0;

    // Only need to null the buckets
    memzero64( ret->buckets, sizeof(ChainMap_ChainStart *) * (numBuckets) );

    ret->mutex = je_malloc( sizeof(pthread_mutex_t) );

    pthread_mutex_init(ret->mutex, NULL );

    return ret;
}

void chainmap_destroy(ChainMap *chainMap)
{
    size_t numBuckets = chainMap->numBuckets;

    for(size_t i=0; i < numBuckets; i++ )
    {
        ChainMap_ChainStart *curHead, *nextHead;

        curHead = chainMap->buckets[i];

        while ( curHead )
        {
            ChainItem *curNode, *nextNode;

            curNode = curHead->head;

            while( curNode )
            {
                nextNode = curNode->next;
                je_free(curNode);
                curNode = nextNode;
            }

            nextHead = curHead->next;

            je_free(curHead);
            curHead = nextHead;
        }
    }


//    je_free(chainMap->bucketTails);

    pthread_mutex_destroy(chainMap->mutex);
    je_free(chainMap->mutex);

    je_free(chainMap);
}

void chainmap_destroy_from_ptr(void *chainMapPtr)
{
    ChainMap *chainMap;

    chainMap = (ChainMap*) chainMapPtr;

    chainmap_destroy(chainMap);
}

void chainmap_destroy_container_only(ChainMap *chainMap)
{
//    je_free(chainMap->bucketTails);

    je_free(chainMap);
}

ChainItem *chainitem_create(sized_ptr_t dataPtr)
{
    ChainItem *chainItem;

    size_t dataSize;
    size_t dataSizeAligned;

    dataSize = SIZED_PTR_SIZE(dataPtr);
    dataSizeAligned = align_size64(dataSize);


    chainItem = je_malloc( sizeof(ChainItem) + dataSizeAligned );

    chainItem->dataSize = dataSize;
    // Copy data into the chain item
    memcpy(chainItem->data, SIZED_PTR_AS(dataPtr, void*), dataSizeAligned);

    uint32_t numPaddingBytes;

    numPaddingBytes = dataSizeAligned - dataSize;

    if ( numPaddingBytes > 0 )
        memset( & chainItem->data[dataSizeAligned - numPaddingBytes], 0x0, numPaddingBytes );

    chainItem->next = NULL;

    return chainItem;
}

void chainitem_destroy(ChainItem *chainItem)
{
    je_free(chainItem);
}

EagleDumpItem *chainitem_dump(ChainItem *chainItem)
{

    size_t dataSizeAligned;
    size_t dataSize;

    dataSize = chainItem->dataSize;
    dataSizeAligned= align_size64(dataSize);

    size_t dumpSize = sizeof(size_t) + // dataSize
        dataSizeAligned// data
    ;

    EagleDumpItem *chainItemForDump = je_malloc(EAGLEDUMP_OFFSET_BYTES + dumpSize);

    char *dumpBytesPtr = chainItemForDump->bytes;


    memcpy(dumpBytesPtr, &dataSize, sizeof(size_t));
    dumpBytesPtr += sizeof(size_t);

    memcpy(dumpBytesPtr, chainItem->data, dataSizeAligned);
    dumpBytesPtr += dataSizeAligned;

    chainItemForDump->numBytes = dumpSize;

    return chainItemForDump;
}

ChainItem *chainitem_load(EagleDumpItem *dumpItem)
{
    //size_t dumpSize = dumpItem->numBytes;
    char *dumpItemBytesPtr = dumpItem->bytes;

    size_t dataSize;
    size_t dataSizeAligned;

    memcpy(&dataSize, dumpItemBytesPtr, sizeof(size_t));
    dumpItemBytesPtr += sizeof(size_t);

    dataSizeAligned = align_size64(dataSize);

    // Allocate our stored bytes + our skipped bytes
    ChainItem *chainItem = je_malloc( sizeof(ChainItem) + dataSizeAligned );

    chainItem->next = NULL;

    chainItem->dataSize = dataSize;

    memcpy(chainItem->data, dumpItemBytesPtr, dataSizeAligned);

    return chainItem;
}

EagleDumpItem *chainmap_dump(ChainMap *chainMap)
{

    size_t dumpSize = 0;
    EagleDumpItem *chainMapForDump;

    size_t numChains;

    ChainMap_ChainStart **allChains;

    allChains = chainmap_get_all_chains(chainMap, &numChains);

    EagleDumpItem ***chainItemDumpsByChain;
    size_t numChainItemDumps = 0;

    chainItemDumpsByChain = je_malloc(sizeof(EagleDumpItem **) * (numChains + 1 ));

    Multi64Hashes *allChainHashes;

    allChainHashes = je_malloc( sizeof(Multi64Hashes ) * (numChains + 1));

    size_t *numItemsInChains;

    numItemsInChains = je_calloc( numChains + 1, sizeof(size_t));


    dumpSize += sizeof(size_t); // First element is the number of items

    // load all of our ChainItem dumps, and calculate total size needed for our result
    for ( size_t chainNum=0; chainNum < numChains; chainNum++)
    {
        ChainMap_ChainStart *thisChainStart;
        size_t numItemsInThisChain;

        thisChainStart = allChains[ chainNum ];

        allChainHashes[ chainNum ] = thisChainStart->keyHashes;

        numItemsInThisChain = thisChainStart->numItemsInChain;
        numItemsInChains[ chainNum ] = numItemsInThisChain;


        dumpSize += sizeof(Multi64Hashes) + sizeof(size_t); // Hash, then number of elements

        ChainItem *thisItem;


        chainItemDumpsByChain[ chainNum ] = je_malloc( sizeof(EagleDumpItem *) * numItemsInThisChain );


        thisItem = thisChainStart->head;

        size_t dumpIdx = 0;

        do
        {
            EagleDumpItem *curChainItemDump;

            curChainItemDump = chainitem_dump( thisItem );

            chainItemDumpsByChain [ chainNum ] [  dumpIdx++ ] = curChainItemDump;

            dumpSize += curChainItemDump->numBytes + sizeof(size_t);

            thisItem = thisItem->next;

        }  while ( thisItem != NULL );

    }

    dumpSize = align_size64(dumpSize);

    chainMapForDump = je_malloc( EAGLEDUMP_OFFSET_BYTES + dumpSize );
    chainMapForDump->numBytes = dumpSize;

    char *chainMapForDumpBytesPtr = (char*)chainMapForDump->bytes;

    // First entry in our output is the number of chains
    memcpy(chainMapForDumpBytesPtr, &numChains, sizeof(size_t));
    chainMapForDumpBytesPtr += sizeof(size_t);

    // Now, write all of our chains
    for( size_t chainNum=0; chainNum < numChains; chainNum++)
    {
        size_t numItemsInThisChain = numItemsInChains[ chainNum];
        Multi64Hashes hashForThisChain = allChainHashes[ chainNum];

        memcpy(chainMapForDumpBytesPtr, &hashForThisChain, sizeof(Multi64Hashes) );
        chainMapForDumpBytesPtr += sizeof(Multi64Hashes);

        memcpy(chainMapForDumpBytesPtr, &numItemsInThisChain, sizeof(size_t) );
        chainMapForDumpBytesPtr += sizeof(size_t);

        EagleDumpItem **chainItemDumpsAtThisChain;

        chainItemDumpsAtThisChain = chainItemDumpsByChain[ chainNum];

        for ( size_t chainItemIdx = 0; chainItemIdx < numItemsInThisChain; chainItemIdx++ )
        {
            EagleDumpItem *thisChainItemDump;

            thisChainItemDump = chainItemDumpsAtThisChain[ chainItemIdx ];

            size_t itemDumpSize = thisChainItemDump->numBytes;

            memcpy(chainMapForDumpBytesPtr, &itemDumpSize, sizeof(size_t));
            chainMapForDumpBytesPtr += sizeof(size_t);

            memcpy(chainMapForDumpBytesPtr, thisChainItemDump->bytes, itemDumpSize);
            chainMapForDumpBytesPtr += itemDumpSize;

            je_free( thisChainItemDump );
        }
        je_free( chainItemDumpsAtThisChain);
    }

    je_free(chainItemDumpsByChain);
    je_free(allChainHashes);
    je_free(numItemsInChains);
    je_free(allChains);

    size_t diffBytes;

    diffBytes = chainMapForDumpBytesPtr - chainMapForDump->bytes;

    if ( diffBytes != dumpSize )
    {
        pt_print_stderr(PT_STATSTR("Size mismatch in ChainMap dump! Expected "),
            PT_UINT64( dumpSize ),
            PT_STATSTR(" bytes, but got "),
            PT_UINT64( diffBytes ),
            PT_STATSTR( " bytes!\n")
        );

    }

    //printf("chainMapPtr - bytes = %lu   size=%lu\n", chainMapForDumpBytesPtr - chainMapForDump->bytes, dumpSize);

    return chainMapForDump;
}


/* take numBuckets as arg when loading so this can be configured and redone on startup */
ChainMap *chainmap_load(EagleDumpItem *dumpItem, size_t numBuckets)
{
    ChainMap *chainMap;

    // Alocate our result
    chainMap = chainmap_create(numBuckets);

    char *dumpItemBytesPtr = dumpItem->bytes;

    size_t numChains;

    // Extract our number of items
    memcpy(&numChains, dumpItemBytesPtr, sizeof(size_t));
    dumpItemBytesPtr += sizeof(size_t);

    ChainItem **chainItemGroup = NULL;
    size_t      chainItemGroupSize = 0;

//    chainItemGroup = je_malloc( sizeof(ChainItem *) * chainItemGroupSize );


    for( size_t chainNum=0; chainNum < numChains; chainNum++ )
    {

        Multi64Hashes thisChainHashes;
        size_t        numItemsInThisChain;

        memcpy( &thisChainHashes, dumpItemBytesPtr, sizeof(Multi64Hashes) );
        dumpItemBytesPtr += sizeof(Multi64Hashes);

        memcpy( &numItemsInThisChain, dumpItemBytesPtr, sizeof(size_t) );
        dumpItemBytesPtr += sizeof(size_t);

        if ( unlikely(numItemsInThisChain > chainItemGroupSize ) )
        {
            chainItemGroupSize = numItemsInThisChain * 1.25;
            je_free(chainItemGroup); // Don't realloc, we don't need to copy the data
            chainItemGroup = je_malloc( sizeof(ChainItem *) * chainItemGroupSize );
        }

        EagleDumpItem *curItemDump;
        ChainItem *curChainItem;

        for ( size_t itemInChainNum=0; itemInChainNum < numItemsInThisChain; itemInChainNum++ )
        {

            curItemDump = (EagleDumpItem*) dumpItemBytesPtr;
            dumpItemBytesPtr += align_size64(EAGLEDUMP_OFFSET_BYTES + curItemDump->numBytes);

            curChainItem = chainitem_load(curItemDump);
            chainItemGroup[ itemInChainNum ] = curChainItem;
        }

        chainmap_insert_items_nolock( chainMap, chainItemGroup, numItemsInThisChain, thisChainHashes );

    }

    je_free(chainItemGroup);


    return chainMap;
}


#if 0 // unused
ChainMap *chainmap_copy_and_expand_buckets(ChainMap *oldChainMap, size_t newNumBuckets)
{
    return oldChainMap;
#if 0
    size_t oldNumBuckets = oldChainMap->numBuckets;

    ChainItem **oldBuckets = oldChainMap->buckets;

    // This will round up newNumBuckets to next pow2
    ChainMap *newChainMap = chainmap_create(newNumBuckets);


    // Copy updated pow2 numBuckets to local variable
    newNumBuckets = newChainMap->numBuckets;


    for(size_t i=0; i < oldNumBuckets; i++)
    {
        //ChainItem *prevItem = NULL;
        ChainItem *oldItem = oldBuckets[i];

    //    // skip empty bucket
     //   if ( oldItem == NULL )
      //      continue;

        while ( oldItem != NULL )
//        for ( ; oldItem != NULL; prevItem = oldItem )
        {
            ChainItem *nextItem;

            nextItem = oldItem->next;

            oldItem->next = NULL;

            // Insert the item into the new slot
            chainmap_insert_item_nolock(newChainMap, oldItem);

            oldItem = nextItem;
        }

    }

    je_free(newChainMap->mutex);
    newChainMap->mutex = oldChainMap->mutex;

    return newChainMap;
#endif
}
#endif

static ChainMap_ChainStart * chainmap_chainstart_find_match(ChainMap_ChainStart *bucket, Multi64Hashes keyHashes)
{
    ChainMap_ChainStart *ret;

    ret = bucket;

    while ( ret )
    {
        if ( multi64_hashes_is_same2( keyHashes, ret->keyHashes ) )
            return ret;

        ret = ret->next;
    }

    return NULL;
}

// bucket must not be null
static ChainMap_ChainStart * chainmap_chainstart_find_match_for_insert(ChainMap_ChainStart *bucket, Multi64Hashes keyHashes, ChainMap_ChainStart ***nextFreePtr)
{
    ChainMap_ChainStart *ret;
    ChainMap_ChainStart **nextAddr;

    ret = bucket;

    do
    {
        if ( multi64_hashes_is_same2( keyHashes, ret->keyHashes ) )
            return ret;

        nextAddr = & ret->next;
        ret = *nextAddr;
    } while ( ret );

    *nextFreePtr = nextAddr;

    return NULL;
}

static ChainMap_ChainStart * chainmap_chainstart_find_match_for_remove(ChainMap_ChainStart *bucket, Multi64Hashes keyHashes, ChainMap_ChainStart **prevChainStart)
{
    ChainMap_ChainStart *ret;
    ChainMap_ChainStart *prev = NULL;

    ret = bucket;

    do
    {
        if ( multi64_hashes_is_same2( keyHashes, ret->keyHashes ) )
        {
            *prevChainStart = prev;
            return ret;
        }

        prev = ret;
        ret = ret->next;
    } while ( ret );

    *prevChainStart = NULL;

    return NULL;
}

static ChainMap_ChainStart * chainmap_chainstart_find_match_for_remove_by_fasthash(ChainMap_ChainStart *bucket, uint64_t fastHash, ChainMap_ChainStart **prevChainStart)
{
    ChainMap_ChainStart *ret;
    ChainMap_ChainStart *prev = NULL;

    ret = bucket;

    do
    {
        if ( fastHash == ret->keyHashes.fastHash )
        {
            *prevChainStart = prev;
            return ret;
        }

        prev = ret;
        ret = ret->next;
    } while ( ret );

    *prevChainStart = NULL;

    return NULL;
}

static ChainMap_ChainStart *chainmap_chainstart_find_match_by_fasthash(ChainMap_ChainStart *bucket, uint64_t fastHash)
{
    ChainMap_ChainStart *ret;

    ret = bucket;

    while ( ret )
    {
        if ( fastHash == ret->keyHashes.fastHash )
            return ret;

        ret = ret->next;
    }

    return NULL;
}

static ChainMap_ChainStart *chainmap_chainstart_create_from_chainitem( ChainItem *thisItem, Multi64Hashes theseHashes )
{
    ChainMap_ChainStart *ret;

    ret = je_malloc( sizeof(ChainMap_ChainStart) );
    ret->keyHashes = theseHashes;
    ret->head = ret->tail = thisItem;
    ret->next = NULL;

    ret->numItemsInChain = 1;

    return ret;
}



inline void chainmap_insert_item(ChainMap *chainMap, ChainItem *thisItem, Multi64Hashes keyHashes)
{
    size_t numBuckets;
    size_t bucketIdx;

    ChainMap_ChainStart *bucket;

    uint64_t fastHash;


    thisItem->next = NULL;

    numBuckets = chainMap->numBuckets;

    fastHash = keyHashes.fastHash;

    bucketIdx = hash_to_bucket_idx(numBuckets, fastHash);

    ChainMap_ChainStart *matchedChainStart;
    ChainMap_ChainStart **nextChainStartSlot = NULL;

    pthread_mutex_lock(chainMap->mutex);

    bucket = chainMap->buckets[bucketIdx];

    if ( unlikely(bucket == NULL) )
    {
        matchedChainStart = chainmap_chainstart_create_from_chainitem( thisItem, keyHashes );

        chainMap->buckets[bucketIdx] = matchedChainStart;

    }
    else
    {
        matchedChainStart = chainmap_chainstart_find_match_for_insert( bucket, keyHashes, &nextChainStartSlot);

        if ( likely(matchedChainStart != NULL ))
        {
            ChainItem *prevTail = matchedChainStart->tail;

            prevTail->next = thisItem;
            matchedChainStart->tail = thisItem;

            matchedChainStart->numItemsInChain += 1; // Doesn't need to be atomic so long as all interactions are within a lock

        }
        else
        {
            matchedChainStart = chainmap_chainstart_create_from_chainitem( thisItem, keyHashes );

            *nextChainStartSlot = matchedChainStart;

        }
    }
    chainMap->totalNumItems += 1;

    pthread_mutex_unlock(chainMap->mutex);

}

inline void chainmap_insert_item_nolock(ChainMap *chainMap, ChainItem *thisItem, Multi64Hashes keyHashes)
{
    size_t numBuckets;
    size_t bucketIdx;

    ChainMap_ChainStart *bucket;

    uint64_t fastHash;

    thisItem->next = NULL;

    numBuckets = chainMap->numBuckets;

    fastHash = keyHashes.fastHash;

    bucketIdx = hash_to_bucket_idx(numBuckets, fastHash);

    ChainMap_ChainStart *matchedChainStart;
    ChainMap_ChainStart **nextChainStartSlot = NULL;

    bucket = chainMap->buckets[bucketIdx];

    if ( unlikely(bucket == NULL) )
    {
        matchedChainStart = chainmap_chainstart_create_from_chainitem( thisItem, keyHashes );

        chainMap->buckets[bucketIdx] = matchedChainStart;

    }
    else
    {
        matchedChainStart = chainmap_chainstart_find_match_for_insert( bucket, keyHashes, &nextChainStartSlot);

        if ( likely(matchedChainStart != NULL ))
        {
            ChainItem *prevTail = matchedChainStart->tail;

            prevTail->next = thisItem;
            matchedChainStart->tail = thisItem;

            matchedChainStart->numItemsInChain += 1;
        }
        else
        {
            matchedChainStart = chainmap_chainstart_create_from_chainitem( thisItem, keyHashes );

            *nextChainStartSlot = matchedChainStart;
        }
    }

    chainMap->totalNumItems += 1;

}

inline void chainmap_insert_items_nolock(ChainMap *chainMap, ChainItem **theseItems, size_t numItems, Multi64Hashes keyHashes)
{
    size_t numBuckets;
    size_t bucketIdx;

    ChainMap_ChainStart *bucket;

    uint64_t fastHash;

    numBuckets = chainMap->numBuckets;

    fastHash = keyHashes.fastHash;

    bucketIdx = hash_to_bucket_idx(numBuckets, fastHash);

    ChainMap_ChainStart *matchedChainStart;
    ChainMap_ChainStart **nextChainStartSlot = NULL;

    bucket = chainMap->buckets[bucketIdx];

    // Do a first-pass on the first item to find or create the correct start bucket
    ChainItem *thisItem;


    thisItem = theseItems[0];
    thisItem->next = NULL;

    if ( unlikely(bucket == NULL) )
    {
        matchedChainStart = chainmap_chainstart_create_from_chainitem( thisItem, keyHashes );

        chainMap->buckets[bucketIdx] = matchedChainStart;

    }
    else
    {
        matchedChainStart = chainmap_chainstart_find_match_for_insert( bucket, keyHashes, &nextChainStartSlot);

        if ( likely(matchedChainStart != NULL ))
        {
            ChainItem *prevTail = matchedChainStart->tail;

            prevTail->next = thisItem;
            matchedChainStart->tail = thisItem;

            matchedChainStart->numItemsInChain += 1;
        }
        else
        {
            matchedChainStart = chainmap_chainstart_create_from_chainitem( thisItem, keyHashes );

            *nextChainStartSlot = matchedChainStart;
        }
    }


    ChainItem *prevItem;

    prevItem = thisItem;

    for ( size_t itemNum = 1; itemNum < numItems; itemNum++ )
    {
        thisItem = theseItems[ itemNum ];

        prevItem->next = thisItem;

        prevItem = thisItem;
    }

    prevItem->next = NULL;
    matchedChainStart->tail = prevItem;
    matchedChainStart->numItemsInChain += (numItems - 1);


    chainMap->totalNumItems += numItems;

}

#if 0 //unused
ChainItem *chainmap_insert(ChainMap *chainMap, sized_ptr_t keyPtr, sized_ptr_t dataPtr)
{
    ChainItem *thisItem;

    thisItem = hashitem_create(dataPtr);
    if ( unlikely( SIZED_PTR_IS_NULL(keyPtr) ) )
    {
        printf("NOT SUPPORTED\n");
//        memcpy(&thisItem->keyHashes, &thisItem->dataHashes, sizeof(Multi64Hashes));

    }
    else
    {
        calculate_multi_hashes(keyPtr, &thisItem->keyHashes);
    }

    // Data hashes are created in hashitem_create

    chainmap_insert_item(chainMap, thisItem);


    return thisItem;
}
#endif

ChainItem* chainmap_remove_by_hashes_and_uint_value(ChainMap *chainMap, Multi64Hashes keyHashes, uint64_t dataValue)
{
    size_t numBuckets;
    size_t bucketIdx;

    ChainMap_ChainStart *chainStart;
    ChainMap_ChainStart *prevChainStart;

    uint64_t fastHash;

    numBuckets = chainMap->numBuckets;

    fastHash = keyHashes.fastHash;

    bucketIdx = hash_to_bucket_idx(numBuckets, fastHash);

    pthread_mutex_lock(chainMap->mutex);

    chainStart = chainMap->buckets[bucketIdx];

    chainStart = chainmap_chainstart_find_match_for_remove(chainStart, keyHashes, &prevChainStart);

    if ( ! chainStart )
    {
        pthread_mutex_unlock(chainMap->mutex);
        return NULL;
    }

    ChainItem *prevBucketItem = NULL;
    ChainItem *curBucketItem;

    for( curBucketItem = chainStart->head; curBucketItem != NULL; prevBucketItem = curBucketItem , curBucketItem = curBucketItem->next )
    {
        uint64_t * uintData;

        uintData = (uint64_t*)curBucketItem->data;

        if ( *uintData == dataValue )
        {
            break;
        }

    }

    if ( unlikely(curBucketItem == NULL ) )
    {
        pthread_mutex_unlock( chainMap->mutex);
        return NULL;
    }

    memcpy(curBucketItem->data, NULL_PTR_PTR, sizeof(void*)); // Clear the data, so anyone fetching only dereferences a 0.

    if ( likely(curBucketItem != chainStart->head ) )
    {
        // Remove this link
        prevBucketItem->next = curBucketItem->next;

        // If we had no next node, we were the tail. Update tails to previous node

        if ( chainStart->tail == curBucketItem )
            chainStart->tail = prevBucketItem;

        chainStart->numItemsInChain -= 1;
        chainMap->totalNumItems -= 1;

    }
    else
    {
        // Start the bucket at the next node, or null

        ChainItem *newHead;

        newHead = curBucketItem->next;

        if ( likely(newHead != NULL ) )
        {
            chainStart->head = newHead;


            // If we were both the head and the tail (one member), then we wouldn't be here because newHead is NULL
            if ( unlikely(chainStart->tail == curBucketItem ) )
                chainStart->tail = newHead;

            chainStart->numItemsInChain -= 1;
        }
        else
        {
            // We have cleared all entries in this bucket, remove the bucket
            if ( prevChainStart == NULL )
            {
                // We are removing the head of the buckets
                chainMap->buckets[ bucketIdx ] = chainStart->next;
            }
            else
            {
                prevChainStart->next = chainStart->next;
            }

      /*      if ( prevChainStart == NULL )
            {
                // We are removing the head of the buckets
                chainMap->buckets[ bucketIdx ] = chainStart->next;
            }
*/


        }

        chainMap->totalNumItems -= 1;
    }

    //curBucketItem->next = NULL;
    pthread_mutex_unlock( chainMap->mutex);

    return curBucketItem;

}

#if 0 //unused
ChainItem* chainmap_remove_by_fasthash(ChainMap *chainMap, uint64_t fastHash)
{
    size_t numBuckets;
    size_t bucketIdx;

    ChainMap_ChainStart *chainStart;
    ChainMap_ChainStart *prevChainStart;

    numBuckets = chainMap->numBuckets;

    bucketIdx = hash_to_bucket_idx(numBuckets, fastHash);

    pthread_mutex_lock(chainMap->mutex);

    chainStart = chainMap->buckets[bucketIdx];

    chainStart = chainmap_chainstart_find_match_for_remove_by_fasthash(chainStart, fastHash, &prevChainStart);

    if ( ! chainStart )
    {
        pthread_mutex_unlock(chainMap->mutex);
        return NULL;
    }

    ChainItem *prevBucketItem = NULL;
    ChainItem *curBucketItem;

    for( curBucketItem = chainStart->head; curBucketItem != NULL; prevBucketItem = curBucketItem , curBucketItem = curBucketItem->next )
    {
        if ( curBucketItem->keyHashes.fastHash == fastHash )
        {
//            if ( multi64_hashes_is_same( valueHashes, curBucketItem->dataHashes ) )
                break;
        }

    }

    if ( unlikely(curBucketItem == NULL ) )
    {
        pthread_mutex_unlock( chainMap->mutex);
        return NULL;
    }

    memcpy(curBucketItem->data, NULL_PTR_PTR, sizeof(void*)); // Clear the data, so anyone fetching only dereferences a 0.

    if ( likely(curBucketItem != chainStart->head ) )
    {
        // Remove this link
        prevBucketItem->next = curBucketItem->next;

        // If we had no next node, we were the tail. Update tails to previous node

        if ( chainStart->tail == curBucketItem )
            chainStart->tail = prevBucketItem;

        chainStart->numItemsInChain -= 1;
        chainMap->totalNumItems -= 1;
    }
    else
    {
        // Start the chainStart at the next node, or null

        ChainItem *newHead;

        newHead = curBucketItem->next;

        if ( likely(newHead != NULL ) )
        {
            chainStart->head = newHead;


            // If we were both the head and the tail (one member), then we wouldn't be here because newHead is NULL
            if ( unlikely(chainStart->tail == curBucketItem ) )
                chainStart->tail = newHead;
        }
        else
        {
            // We have cleared all entries in this chainStart, remove the chainStart

            if ( prevChainStart == NULL )
            {
                // We are removing the head of the buckets
                chainMap->buckets[ bucketIdx ] = chainStart->next;
            }


        }

        chainStart->numItemsInChain -= 1;
        chainMap->totalNumItems -= 1;
    }

    //curBucketItem->next = NULL;
    pthread_mutex_unlock( chainMap->mutex);

    return curBucketItem;

}
#endif

// TODO: This shape is now wrong with ChainMap additions, needs to be refactored at the source
ChainItem** chainmap_remove_by_many_hashes_and_uint64_values(ChainMap *chainMap, size_t bucketIdx, Multi64Hashes *keyHashes, size_t numKeyHashes, uint64_t_list uint64Values, size_t *outNumFoundChains, size_t **outItemsPerChain)
{
    ChainMap_ChainStart *headBucket;

    *outNumFoundChains = 0;

    pthread_mutex_lock( chainMap->mutex );

    headBucket = chainMap->buckets[bucketIdx];

    if ( headBucket == NULL )
    {
        fprintf(stderr, "ERROR: TRIED TO REMOVE A NULL BUCKET\n");
        pthread_mutex_unlock( chainMap->mutex);
        return NULL;
    }


    ChainItem *deleteChainStart = NULL;
    ChainItem *deleteChainPrev  = NULL;

    ChainItem *prevBucketItem = NULL;
    ChainItem *curBucketItem;

    size_t numFoundChains = 0;
    size_t foundChainsSize = 8;

    size_t *itemsPerChain;

    ChainItem **foundChains;

    foundChains = je_malloc( sizeof(ChainItem*) * foundChainsSize );

    itemsPerChain = je_malloc( sizeof(size_t) * foundChainsSize );

    //printf("Chaining %lu record id deletes across %lu unique former values\n", U64_LIST_SIZE(uint64Values), numKeyHashes);

    qsort( U64_LIST_ALL( uint64Values ), U64_LIST_SIZE(uint64Values), sizeof(uint64_t), cmp_uint64_t );

    ChainMap_ChainStart *prevChainStart = NULL;
    ChainMap_ChainStart *curChainStart = NULL;
    ChainMap_ChainStart *lastValidPrevChainStart = NULL;

    for ( curChainStart = headBucket; curChainStart != NULL; )
    {

        size_t numItemsInThisDeleteChain = 0;


        if ( ! multi64_in_list( curChainStart->keyHashes, keyHashes, numKeyHashes ) ) // Check if this chain matches one of our key hashes
        {
            prevChainStart = curChainStart;
            lastValidPrevChainStart = prevChainStart;
            curChainStart = curChainStart->next;
            continue;
        }

        for( curBucketItem = curChainStart->head; curBucketItem != NULL; prevBucketItem = curBucketItem , curBucketItem = curBucketItem->next )
        {

            if (  bsearch( (uint64_t*)curBucketItem->data, U64_LIST_ALL(uint64Values), U64_LIST_SIZE(uint64Values), sizeof(uint64_t), cmp_uint64_t) != NULL )
            {
                // This item is a match
                numItemsInThisDeleteChain += 1;

                memcpy(curBucketItem->data, NULL_PTR_PTR, sizeof(void*)); // Clear the data, so anyone fetching only dereferences a 0.

                if ( deleteChainStart != NULL )
                    continue; // continue building the chain
                else
                {
                    // Otherwise, start a new chain
                    deleteChainStart = curBucketItem;
                    deleteChainPrev = prevBucketItem;
                }
            }
            else
            {
                // Not a match, check if we have to end our chain
                if ( deleteChainStart == NULL )
                    continue; // No chain running, just skip

                if ( unlikely(deleteChainStart == curChainStart->head) ) // No previous item, new head is on this bucket
                {
                    // Only have to check single-item bucket case for tails, because we are at least prior to or are the tail otherwise
                    if ( curChainStart->tail == curChainStart->head )
                    {
                        curChainStart->head = curChainStart->tail = curBucketItem;
                    }
                    else
                    {
                        curChainStart->head = curBucketItem;
                    }
                }
                else
                {
                    // We are not the start, so just remove the link
                    deleteChainPrev->next = curBucketItem;


                    // Don't worry about tails, we at worst we are already the tail
                }

/*                if ( prevBucketItem )
                    prevBucketItem->next = NULL; // Detatch the chain for our return
*/

                if ( numFoundChains + 1 >= foundChainsSize )
                {
                    foundChainsSize <<= 1;
                    itemsPerChain = je_realloc( itemsPerChain, sizeof(size_t) * foundChainsSize);
                    foundChains = je_realloc( foundChains, sizeof(ChainItem*) * foundChainsSize);
                }


                itemsPerChain[numFoundChains] = numItemsInThisDeleteChain;
                foundChains[numFoundChains++] = deleteChainStart;


                // Chain is over
                deleteChainStart = deleteChainPrev = NULL;

                curChainStart->numItemsInChain -= numItemsInThisDeleteChain;
                chainMap->totalNumItems -= numItemsInThisDeleteChain;

                numItemsInThisDeleteChain = 0;

            }

        } // End loop finding and unlinking chains

        bool movedCurChainStart = false;

        // Check if we ended running the list with an active chain
        if ( deleteChainStart != NULL )
        {
            if ( deleteChainPrev == NULL )
            {
                // We have removed the entire bucket's chain start

                if ( likely(curChainStart != chainMap->buckets[bucketIdx] ) )
                {
                    // We are not the head, so just unlink this chain start
                    lastValidPrevChainStart->next = curChainStart->next;

                    prevChainStart = lastValidPrevChainStart;

                    // TODO: USE DELAYED FREE QUEUE FOR ALL DELETES, KEEP THE CHAIN INTACT SO SELECTS JUST CONTINUE TO WALK DELETED CHAIN AND RETURN TO NORMAL CHAIN OR END
                    je_free(curChainStart);
                    curChainStart = prevChainStart->next; // Set it up so we can continue

                    movedCurChainStart = true;

                }
                else
                {
                    // We are the head

                    ChainMap_ChainStart *newHead;

                    newHead = curChainStart->next;

                    chainMap->buckets[ bucketIdx ] = newHead;

                    je_free( curChainStart );

                    prevChainStart = lastValidPrevChainStart = NULL;
                    curChainStart = newHead;
                    movedCurChainStart = true;

                    // If we nulled the bucket here, it is okay.


                }
            }
            else
            {
                deleteChainPrev->next = NULL; // Unlink everything after the node previous to the chain

                // Set the new tail
                curChainStart->tail = deleteChainPrev;
            }
            if ( numFoundChains + 1 >= foundChainsSize )
            {
                foundChainsSize += 1;
                itemsPerChain = je_realloc( itemsPerChain, sizeof(size_t) * foundChainsSize);
                foundChains = je_realloc( foundChains, sizeof(ChainItem*) * foundChainsSize);
            }

            itemsPerChain[numFoundChains] = numItemsInThisDeleteChain;
            foundChains[numFoundChains++] = deleteChainStart;

            if ( ! movedCurChainStart )
            {
                curChainStart->numItemsInChain -= numItemsInThisDeleteChain;
                prevChainStart = lastValidPrevChainStart = curChainStart;
                curChainStart = curChainStart->next;
            }

            chainMap->totalNumItems -= numItemsInThisDeleteChain;
            numItemsInThisDeleteChain = 0; // for clarity
        }
        else
        {
            // No acctive chain at the end, just increment the pointers
            prevChainStart = lastValidPrevChainStart = curChainStart;
            curChainStart = curChainStart->next;

        }
    }


    *outNumFoundChains = numFoundChains;
    *outItemsPerChain = itemsPerChain;

    pthread_mutex_unlock( chainMap->mutex);

    if ( unlikely(numFoundChains == 0 ))
    {
        je_free(itemsPerChain);
        je_free(foundChains);
        return NULL;
    }

    foundChains = je_realloc(foundChains, sizeof(ChainItem *) * numFoundChains );


    return foundChains;

}

#if 0 //unused
ChainItem* chainmap_remove(ChainMap *chainMap, sized_ptr_t keyPtr, bytes_t *dataPtr)
{
    Multi64Hashes keyHashes;

    calculate_multi_hashes(keyPtr, &keyHashes);

    return chainmap_remove_by_hashes_and_value(chainMap, keyHashes, dataPtr);
}
#endif

#if 0 //unused
ChainItem *chainmap_find_item_by_key(ChainMap *chainMap, sized_ptr_t keyPtr)
{
    size_t numBuckets;
    size_t bucketIdx;
    uint64_t fastHashValue;

    Multi64Hashes keyHashes;

    calculate_multi_hashes( keyPtr, &keyHashes);
    fastHashValue = keyHashes.fastHash;

    numBuckets = chainMap->numBuckets;

    //printf("fastHash for %s is %lu\n", data, fastHashValue);

    bucketIdx = hash_to_bucket_idx(numBuckets, fastHashValue);

    //printf("Checking bucket id %d\n", bucketIdx);

    ChainMap_ChainStart *bucket;

    bucket = chainMap->buckets[ bucketIdx ];

    bucket = chainmap_chainstart_find_match( bucket, keyHashes );

    if ( unlikely(bucket == NULL ) )
        return NULL;

    return bucket->head; // Return first match

}

ChainItem *chainmap_find_item_by_keyhashes(ChainMap *chainMap, Multi64Hashes keyHashes)
{
    size_t numBuckets;
    size_t bucketIdx;
    uint64_t fastHashValue;

    fastHashValue = keyHashes.fastHash;

    numBuckets = chainMap->numBuckets;

    //printf("fastHash for %s is %lu\n", data, fastHashValue);

    bucketIdx = hash_to_bucket_idx(numBuckets, fastHashValue);

    //printf("Checking bucket id %d\n", bucketIdx);

    ChainMap_ChainStart *chainStart;

    chainStart = chainMap->buckets[ bucketIdx ];

    chainStart = chainmap_chainstart_find_match(chainStart, keyHashes);

    if ( unlikely(chainStart == NULL ) )
        return NULL;


    return chainStart->head;

}

ChainItem *chainmap_find_item_by_fast_hash(ChainMap *chainMap, uint64_t fastHashValue)
{
    size_t numBuckets;
    size_t bucketIdx;

    numBuckets = chainMap->numBuckets;

    //printf("fastHash for %s is %lu\n", data, fastHashValue);

    bucketIdx = hash_to_bucket_idx(numBuckets, fastHashValue);

    //printf("Checking bucket id %d\n", bucketIdx);

    ChainMap_ChainStart *chainStart;

    chainStart = chainMap->buckets[ bucketIdx ];

    chainStart = chainmap_chainstart_find_match_by_fasthash( chainStart, fastHashValue );

    if ( unlikely(chainStart == NULL ) )
        return NULL;

    return chainStart->head;
}


void *chainmap_find_value_by_key(ChainMap *chainMap, sized_ptr_t keyPtr)
{
    size_t numBuckets;
    size_t bucketIdx;
    uint64_t fastHashValue;

    Multi64Hashes keyHashes;

    calculate_multi_hashes(keyPtr, &keyHashes);
    fastHashValue = keyHashes.fastHash;

    numBuckets = chainMap->numBuckets;

    //printf("fastHash for %s is %lu\n", data, fastHashValue);

    bucketIdx = hash_to_bucket_idx(numBuckets, fastHashValue);

    //printf("Checking bucket id %d\n", bucketIdx);

    ChainMap_ChainStart *chainStart;

    chainStart = chainMap->buckets[ bucketIdx ];

    chainStart = chainmap_chainstart_find_match( chainStart, keyHashes );

    if ( unlikely(chainStart == NULL ) )
        return NULL;

    ChainItem *curBucketItem;

    curBucketItem = chainStart->head;

    return curBucketItem->data;

}


void *chainmap_find_value_by_fast_hash(ChainMap *chainMap, uint64_t fastHashValue)
{
    size_t numBuckets;
    size_t bucketIdx;

    numBuckets = chainMap->numBuckets;

    //printf("fastHash for %s is %lu\n", data, fastHashValue);

    bucketIdx = hash_to_bucket_idx(numBuckets, fastHashValue);

    //printf("Checking bucket id %d\n", bucketIdx);

    ChainMap_ChainStart *chainStart;

    chainStart = chainMap->buckets[ bucketIdx ];

    if ( unlikely(chainStart == NULL ) )
        return NULL;

    while ( chainStart->keyHashes.fastHash != fastHashValue )
        chainStart = chainStart->next;

    if ( unlikely(chainStart == NULL ) )
        return NULL;

    return chainStart->head->data;

}

typedef struct
{
    Multi64Hashes keyHashes;
    void *value;
} KeyValue;

void **chainmap_find_values_by_key(ChainMap *chainMap, sized_ptr_t keyPtr, size_t *outNumFoundValues)
{
    size_t numBuckets;
    size_t bucketIdx;
    uint64_t fastHashValue;

    Multi64Hashes keyHashes;

    void **foundValues;
    size_t numFoundValues = 0;

    calculate_multi_hashes(keyPtr, &keyHashes);
    fastHashValue = keyHashes.fastHash;

    numBuckets = chainMap->numBuckets;

    bucketIdx = hash_to_bucket_idx(numBuckets, fastHashValue);

    ChainMap_ChainStart *chainStart;

    chainStart = chainMap->buckets[ bucketIdx ];
    chainStart = chainmap_chainstart_find_match( chainStart, keyHashes );

    if ( unlikely( chainStart == NULL ) )
    {
        *outNumFoundValues = 0;
        return NULL;
    }

    foundValues = je_malloc( sizeof(void*) * chainStart->numItemsInChain );

    ChainItem *curBucketItem;

    for( curBucketItem = chainStart->head; curBucketItem != NULL; curBucketItem = curBucketItem->next )
    {
        foundValues[ numFoundValues++ ] = curBucketItem->data;
    }

    *outNumFoundValues = numFoundValues;

    return foundValues;
}
#endif

void **chainmap_find_derefed_values_by_key(ChainMap *chainMap, sized_ptr_t keyPtr, size_t *outNumFoundValues)
{
    size_t numBuckets;
    size_t bucketIdx;
    uint64_t fastHashValue;

    Multi64Hashes keyHashes;

    void **foundValues;
    size_t numFoundValues = 0;

    calculate_multi_hashes(keyPtr, &keyHashes);
    fastHashValue = keyHashes.fastHash;

    numBuckets = chainMap->numBuckets;

    bucketIdx = hash_to_bucket_idx(numBuckets, fastHashValue);

    ChainMap_ChainStart *chainStart;

    chainStart = chainMap->buckets[ bucketIdx ];
    chainStart = chainmap_chainstart_find_match( chainStart, keyHashes );

    if ( unlikely( chainStart == NULL ) )
    {
        *outNumFoundValues = 0;
        return NULL;
    }

    // Only collect up to the number of records when we started this chain. If there are inserts, ignore them.
    size_t numRemaining = chainStart->numItemsInChain;

    ChainItem *curBucketItem;

    curBucketItem = chainStart->head;

    if ( unlikely( curBucketItem == NULL ) )
    {
        // Chain removed during query, try again
        return chainmap_find_derefed_values_by_keyhashes( chainMap, keyHashes, outNumFoundValues );
    }

    foundValues = je_malloc( sizeof(void*) * numRemaining );


    for( ; numRemaining > 0 && curBucketItem; curBucketItem = curBucketItem->next , numRemaining-- )
    {
        foundValues[ numFoundValues++ ] = *((void**)curBucketItem->data);
    }

    *outNumFoundValues = numFoundValues;

    return foundValues;
}


void **chainmap_find_derefed_values_by_keyhashes(ChainMap *chainMap, Multi64Hashes keyHashes, size_t *outNumFoundValues)
{
    size_t numBuckets;
    size_t bucketIdx;
    uint64_t fastHashValue;

    void **foundValues;
    size_t numFoundValues = 0;

    fastHashValue = keyHashes.fastHash;

    numBuckets = chainMap->numBuckets;

    bucketIdx = hash_to_bucket_idx(numBuckets, fastHashValue);

    ChainMap_ChainStart *chainStart;

    chainStart = chainMap->buckets[ bucketIdx ];
    chainStart = chainmap_chainstart_find_match( chainStart, keyHashes );

    if ( unlikely( chainStart == NULL ) )
    {
        *outNumFoundValues = 0;
        return NULL;
    }

    size_t numRemaining = chainStart->numItemsInChain;

    foundValues = je_malloc( sizeof(void*) * numRemaining );

    ChainItem *curBucketItem;

    curBucketItem = chainStart->head;

    if ( unlikely(curBucketItem == NULL ) )
    {
        // Chain removed during query, try again
        return chainmap_find_derefed_values_by_keyhashes( chainMap, keyHashes, outNumFoundValues );
    }

    for( ; numRemaining > 0 && curBucketItem != NULL; curBucketItem = curBucketItem->next , numRemaining-- )
    {
        foundValues[ numFoundValues++ ] = *((void**)curBucketItem->data);
    }

    *outNumFoundValues = numFoundValues;

    return foundValues;
}

void **chainmap_find_values_by_keyhashes(ChainMap *chainMap, Multi64Hashes keyHashes, size_t *outNumFoundValues)
{
    size_t numBuckets;
    size_t bucketIdx;
    uint64_t fastHashValue;

    void **foundValues;
    size_t numFoundValues = 0;

    fastHashValue = keyHashes.fastHash;

    numBuckets = chainMap->numBuckets;

    bucketIdx = hash_to_bucket_idx(numBuckets, fastHashValue);

    ChainMap_ChainStart *chainStart;

    chainStart = chainMap->buckets[ bucketIdx ];
    chainStart = chainmap_chainstart_find_match( chainStart, keyHashes );

    if ( unlikely( chainStart == NULL ) )
    {
        *outNumFoundValues = 0;
        return NULL;
    }

    foundValues = je_malloc( sizeof(void*) * chainStart->numItemsInChain );

    ChainItem *curBucketItem;

    for( curBucketItem = chainStart->head; curBucketItem != NULL; curBucketItem = curBucketItem->next )
    {
        foundValues[ numFoundValues++ ] = curBucketItem->data;
    }

    *outNumFoundValues = numFoundValues;

    return foundValues;
}

ChainItem **chainmap_get_all_items(ChainMap *chainMap, size_t *outNumItems)
{
    size_t maxItems = chainMap->totalNumItems;
    size_t numItems = 0;

    ChainItem **ret;

    *outNumItems = maxItems;

    if ( unlikely(maxItems == 0 ) )
    {
        return NULL;
    }

    ret = je_malloc( sizeof(ChainItem*) * maxItems);


    for(size_t i=0; i < chainMap->numBuckets; i++)
    {
        ChainMap_ChainStart *thisChainStart = chainMap->buckets[i];

        while ( thisChainStart != NULL )
        {
            ChainItem *curItemInChain;

            for( curItemInChain = thisChainStart->head; curItemInChain; curItemInChain = curItemInChain->next )
            {
                ret[numItems++] = curItemInChain;
            }

            thisChainStart = thisChainStart->next;
        }
    }

/*
    if ( numItems != maxItems )
    {
        fprintf(stderr, "Size mismatch on chainmap_get_all_items! Expected %lu but only found %lu !\n", maxItems, numItems );
    }
*/

    return ret;
}

ChainMap_ChainStart **chainmap_get_all_chains(ChainMap *chainMap, size_t *outNumItems)
{
    size_t maxItems = chainMap->totalNumItems / 4;
    size_t numItems = 0;

    ChainMap_ChainStart **ret;

    *outNumItems = maxItems;

    if ( unlikely(maxItems == 0 ) )
    {
        return NULL;
    }

    ret = je_malloc( sizeof(ChainMap_ChainStart*) * maxItems);


    for(size_t i=0; i < chainMap->numBuckets; i++)
    {
        ChainMap_ChainStart *thisChainStart = chainMap->buckets[i];

        while ( thisChainStart != NULL )
        {
            if ( numItems + 1 > maxItems )
            {
                maxItems <<= 1;
                ret = je_realloc(ret, sizeof(ChainMap_ChainStart*) * maxItems );
            }
            ret[ numItems++ ] = thisChainStart;

            thisChainStart = thisChainStart->next;
        }
    }

    *outNumItems = numItems;

    ret = je_realloc(ret, sizeof(ChainMap_ChainStart*) * numItems );


/*
    if ( numItems != maxItems )
    {
        fprintf(stderr, "Size mismatch on chainmap_get_all_items! Expected %lu but only found %lu !\n", maxItems, numItems );
    }
*/

    return ret;
}

#if 0 //unused
void **chainmap_get_all_values(ChainMap *chainMap, size_t *outNumItems)
{
    size_t maxItems = chainMap->totalNumItems;
    size_t numItems = 0;

    void **ret;

    *outNumItems = maxItems;

    if ( unlikely(maxItems == 0 ) )
    {
        return NULL;
    }

    ret = je_malloc( sizeof(void*) * maxItems);


    for(size_t i=0; i < chainMap->numBuckets; i++)
    {
        ChainMap_ChainStart *thisChainStart = chainMap->buckets[i];

        while ( thisChainStart != NULL )
        {
            ChainItem *curItemInChain;

            for( curItemInChain = thisChainStart->head; curItemInChain; curItemInChain = curItemInChain->next )
            {
                ret[numItems++] = curItemInChain->data;
            }

            thisChainStart = thisChainStart->next;
        }
    }

    if ( numItems != maxItems )
    {
        fprintf(stderr, "Size mismatch on chainmap_get_all_values! Expected %lu but only found %lu !\n", maxItems, numItems );
    }

    return ret;
}
#endif

void *chainmap_get_all_derefed_values(ChainMap *chainMap, size_t *outNumItems)
{
    size_t maxItems = chainMap->totalNumItems;
    size_t numItems = 0;

    void **ret;

    *outNumItems = maxItems;

    if ( unlikely(maxItems == 0 ) )
    {
        return NULL;
    }

    ret = je_malloc( sizeof(void*) * maxItems);


    for(size_t i=0; i < chainMap->numBuckets; i++)
    {
        ChainMap_ChainStart *thisChainStart = chainMap->buckets[i];

        while ( thisChainStart != NULL )
        {
            ChainItem *curItemInChain;

            for( curItemInChain = thisChainStart->head; curItemInChain; curItemInChain = curItemInChain->next )
            {
                ret[numItems++] = *((void**)curItemInChain->data);
            }

            thisChainStart = thisChainStart->next;
        }
    }

    if ( numItems != maxItems )
    {
        fprintf(stderr, "Size mismatch on chainmap_get_all_derefed_values! Expected %lu but only found %lu !\n", maxItems, numItems );
    }

    return ret;
}

#if 0 //unused
Multi64Hashes **chainmap_get_all_keyhashes(ChainMap *chainMap, size_t *outNumKeyHashes)
{
    size_t maxItems = chainMap->totalNumItems;
    size_t numItems = 0;

    Multi64Hashes **ret;

    *outNumKeyHashes = maxItems;

    if ( unlikely(maxItems == 0 ) )
    {
        return NULL;
    }

    ret = je_malloc( sizeof(void*) * maxItems);


    for(size_t i=0; i < chainMap->numBuckets; i++)
    {
        ChainMap_ChainStart *thisChainStart = chainMap->buckets[i];

        while ( thisChainStart != NULL )
        {
            ChainItem *curItemInChain;

            for( curItemInChain = thisChainStart->head; curItemInChain; curItemInChain = curItemInChain->next )
            {
                ret[numItems++] = & curItemInChain->keyHashes;
            }

            thisChainStart = thisChainStart->next;
        }
    }

    if ( numItems != maxItems )
    {
        fprintf(stderr, "Size mismatch on chainmap_get_all_keyhashes! Expected %lu but only found %lu !\n", maxItems, numItems );
    }

    return ret;
}

uint64_t *chainmap_get_all_fasthashes(ChainMap *chainMap, size_t *outNumFastHashes)
{
    size_t maxItems = chainMap->totalNumItems;
    size_t numItems = 0;

    uint64_t *ret;

    *outNumFastHashes = maxItems;

    if ( unlikely(maxItems == 0 ) )
    {
        return NULL;
    }

    ret = je_malloc( sizeof(uint64_t) * maxItems);


    for(size_t i=0; i < chainMap->numBuckets; i++)
    {
        ChainMap_ChainStart *thisChainStart = chainMap->buckets[i];

        while ( thisChainStart != NULL )
        {
            ChainItem *curItemInChain;

            for( curItemInChain = thisChainStart->head; curItemInChain; curItemInChain = curItemInChain->next )
            {
                ret[numItems++] = curItemInChain->keyHashes.fastHash;
            }

            thisChainStart = thisChainStart->next;
        }
    }

    if ( numItems != maxItems )
    {
        fprintf(stderr, "Size mismatch on chainmap_get_all_fasthashes! Expected %lu but only found %lu !\n", maxItems, numItems );
    }

    return ret;
}
#endif


#if 0 // unused
// Returns the old item for late free
ChainItem *chainmap_swap_item_by_keyhashes(ChainMap *chainMap, Multi64Hashes keyHashes, ChainItem *newItem)
{
    size_t numBuckets;
    size_t bucketIdx;
    uint64_t fastHashValue;

    fastHashValue = keyHashes.fastHash;

    numBuckets = chainMap->numBuckets;

    //printf("fastHash for %s is %lu\n", data, fastHashValue);

    bucketIdx = hash_to_bucket_idx(numBuckets, fastHashValue);

    //printf("Checking bucket id %d\n", bucketIdx);

    pthread_mutex_lock( chainMap->mutex );

    ChainMap_ChainStart *chainStart;

    chainStart = chainMap->buckets[ bucketIdx ];
    chainStart = chainmap_chainstart_find_match( chainStart, keyHashes );
    if ( unlikely(chainStart == NULL ) )
    {
        pthread_mutex_unlock( chainMap->mutex );
        return NULL;
    }

    ChainItem *prevItem;

    prevItem = chainStart->head;


    newItem->next = prevItem->next;

    if ( likely(prevItem == chainStart->tail ) ) // It better be, or we are using this function on a many-value per key when it is applicable to a one-value usage
    {
        chainStart->tail = newItem;
    }

    chainStart->head = newItem;

    pthread_mutex_unlock( chainMap->mutex );

    return prevItem;
}

ChainItem *chainmap_swap_item_by_fasthash(ChainMap *chainMap, uint64_t fastHashValue, ChainItem *newItem)
{
    size_t numBuckets;
    size_t bucketIdx;

    numBuckets = chainMap->numBuckets;

    //printf("fastHash for %s is %lu\n", data, fastHashValue);

    bucketIdx = hash_to_bucket_idx(numBuckets, fastHashValue);

    //printf("Checking bucket id %d\n", bucketIdx);

    pthread_mutex_lock( chainMap->mutex );

    ChainMap_ChainStart *chainStart;

    chainStart = chainMap->buckets[ bucketIdx ];
    chainStart = chainmap_chainstart_find_match_by_fasthash( chainStart, fastHashValue );
    if ( unlikely(chainStart == NULL ) )
    {
        pthread_mutex_unlock( chainMap->mutex );
        return NULL;
    }

    ChainItem *prevItem;

    prevItem = chainStart->head;


    newItem->next = prevItem->next;

    if ( likely(prevItem == chainStart->tail ) ) // It better be, or we are using this function on a many-value per key when it is applicable to a one-value usage
    {
        chainStart->tail = newItem;
    }

    chainStart->head = newItem;

    pthread_mutex_unlock( chainMap->mutex );

    return prevItem;
}
#endif

static size_t find_uint64_in_list3(uint64_t needle, uint64_t *haystack, size_t numItems, bool *outDidFind)
{
    for ( size_t idx=0 ; idx < numItems; idx++ )
    {
        if ( haystack[idx] == needle )
        {
            *outDidFind = true;
            return idx;
        }
    }

    *outDidFind = false;

    return 0;
}

// TODO: Split buckets is the wrong shape since ChainMap expansion, need to rewrite the calling functions

Multi64Hashes_SplitBuckets * chainmap_splitbuckets_create( ChainMap *chainMap, Multi64Hashes *allKeyHashes, size_t numKeyHashes)
{
    size_t numBuckets;

    numBuckets = chainMap->numBuckets;

    Multi64Hashes_SplitBuckets *ret;

    ret = je_malloc( sizeof(Multi64Hashes_SplitBuckets) );

    size_t numSplitBuckets = 0;
    size_t maxHashesByBuckets = numKeyHashes > HASHMAP_MULTI64_SPLITHASHES_DEFAULT_MAX_BUCKETS ? HASHMAP_MULTI64_SPLITHASHES_DEFAULT_MAX_BUCKETS : numKeyHashes;


    ret->byBuckets = je_malloc( sizeof( Multi64Hashes_ByBucket) * maxHashesByBuckets);

    ret->numSplitBuckets = 0;


    size_t *bucketIdxToHashesByBucketIdx;

    bucketIdxToHashesByBucketIdx = je_malloc( sizeof(size_t) * maxHashesByBuckets );


    for ( size_t i=0; i < numKeyHashes; i++ )
    {
        uint64_t bucketIdx;

        Multi64Hashes theseHashes;

        theseHashes = allKeyHashes[i];

        bucketIdx = hash_to_bucket_idx(numBuckets, theseHashes.fastHash);

        bool foundIt = false;
        size_t existingHashesByBucketIdx;

        existingHashesByBucketIdx = find_uint64_in_list3(bucketIdx, bucketIdxToHashesByBucketIdx, numSplitBuckets, & foundIt);

        if ( !foundIt )
        {
            if ( numSplitBuckets + 1 >= maxHashesByBuckets )
            {
                maxHashesByBuckets <<= 2;

                ret->byBuckets = je_realloc( ret->byBuckets, sizeof(Multi64Hashes_ByBucket) * maxHashesByBuckets);
                bucketIdxToHashesByBucketIdx = je_realloc( bucketIdxToHashesByBucketIdx, sizeof(size_t) * maxHashesByBuckets);

            }

            Multi64Hashes_ByBucket *newBucket;

            newBucket = &  ret->byBuckets [ numSplitBuckets ];

            newBucket->numHashes = 1;
            newBucket->maxHashes = HASHMAP_MULTI64_DEFAULT_MAX_IN_BUCKET;
            newBucket->bucketIdx = bucketIdx;

            newBucket->hashes    = je_malloc( sizeof(Multi64Hashes) * HASHMAP_MULTI64_DEFAULT_MAX_IN_BUCKET );

            newBucket->hashes[0] = theseHashes;

            bucketIdxToHashesByBucketIdx[ numSplitBuckets ] = bucketIdx;

            numSplitBuckets++;

        }

        else
        {
            Multi64Hashes_ByBucket *existingBucket;

            existingBucket = & ret->byBuckets[ existingHashesByBucketIdx ];

            size_t existingNumHashes;

            existingNumHashes = existingBucket->numHashes;

            if ( existingNumHashes + 1 >= existingBucket->maxHashes )
            {
                size_t newMaxHashes;

                newMaxHashes = existingBucket->maxHashes << 2;

                existingBucket->maxHashes = newMaxHashes;
                existingBucket->hashes    = je_realloc( existingBucket->hashes, sizeof(Multi64Hashes) * newMaxHashes );

            }

            existingBucket->hashes[ existingNumHashes ] = theseHashes;

            existingBucket->numHashes++;

        }

    } // for each keyhash

    je_free( bucketIdxToHashesByBucketIdx );

    ret->numSplitBuckets = numSplitBuckets;

    return ret;
}

void chainmap_splitbuckets_destroy( Multi64Hashes_SplitBuckets *splitBuckets )
{
    size_t numSplitBuckets = splitBuckets->numSplitBuckets;

    for ( size_t i=0; i < numSplitBuckets; i++ )
    {
        Multi64Hashes_ByBucket *thisBucket;

        thisBucket = & splitBuckets->byBuckets[i];

        je_free(thisBucket->hashes);
    }

    je_free( splitBuckets->byBuckets );

    je_free( splitBuckets );

}

// TODO: Write a version of this method / operation that retains the original order, so it can be used for join alignment

// TODO: Don't do the above todo, get rid of this shit instead

void **chainmap_splitbuckets_find_derefed_values_by_keyhashes(ChainMap *chainMap, Multi64Hashes_SplitBuckets *splitBuckets, size_t *outNumFoundValues)
{

    size_t numSplitBuckets;
    size_t bucketIdx;

    void **foundValues = NULL;
    size_t maxFoundValuesSize;

    size_t numFoundValues = 0;
    size_t maxFoundValues = 128;

    foundValues = je_malloc( sizeof(void*) * maxFoundValues );

    numSplitBuckets = splitBuckets->numSplitBuckets;

    Multi64Hashes_ByBucket *hashesByBuckets;

    hashesByBuckets = splitBuckets->byBuckets;


    for ( size_t byBucketIdx = 0; byBucketIdx < numSplitBuckets; byBucketIdx++ )
    {

        Multi64Hashes_ByBucket hashesByThisBucket = hashesByBuckets[ byBucketIdx ];


        bucketIdx = hashesByThisBucket.bucketIdx;

        ChainMap_ChainStart *chainStart;

        chainStart = chainMap->buckets[ bucketIdx ];

        while ( chainStart )
        {
            size_t numItemsInChain;

            numItemsInChain = chainStart->numItemsInChain;

            if ( unlikely( numFoundValues + numItemsInChain >= maxFoundValues ) )
            {
                maxFoundValues = ( numFoundValues + numItemsInChain ) << 2;
                foundValues = je_realloc( foundValues, sizeof(void*) * maxFoundValues );
            }

            for( ChainItem *curBucketItem = chainStart->head; curBucketItem != NULL; curBucketItem = curBucketItem->next )
            {
                foundValues[ numFoundValues++ ] = *( (void**) curBucketItem->data );
            }

            chainStart = chainStart->next;
        }

    }


    if ( unlikely( numFoundValues == 0 ) )
    {
        je_free(foundValues);
        foundValues = NULL;
    }
    else
    {
        foundValues = je_realloc(foundValues, numFoundValues * sizeof(void*));
    }

    *outNumFoundValues = numFoundValues;

    return foundValues;
}

// vim: set ts=4 st=4 sw=4 expandtab
