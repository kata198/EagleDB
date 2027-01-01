/********************************************************************************
    Eagle/EagleDB/EagleSQL -- HashMap.c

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

    HashMap - The original King. The first commit of EagleDB was this file.

        It's not actually a "HashMap" in the conventional sense... it's more what I call
        a one-level keyed chainmap. It stores a complex data type void * of variable size directly within itself.

        The design may look really bad to you, but believe me, I spent more time on this file than
        nearly anything else in this project. This is the result of pure performance analysis on what the CPU actually likes and what it can predict.

        This used to be used by a lot of things, but I split ChainMap for indexes because HashMap does run into some cache-trashing issues for really large datasets full of common values.
        ChainMap fixes that issue, but it is slower even when doing 1000x operations, just because it's not designed for complete out-of-order access like this hashmap.

        Everything in this hashmap is done in stages of accumulation and then use, and everything runs in L1.

        It is used as the primary Record storage. The live EagleTableRecord pointers live within a HashMap.

        It is also used by some calculations, but many have been replaced because of cache-thrashing when there are a ton of items with the same key (such as when this used to serve as the Bytes index).

        For everything else, it's A#1 in performance. 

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

#include "EaglePrint.h"

#include "eagle_opt.h"

#include "eagle_hash.h"


//#define XXH_INLINE_ALL

///////////////////////// GENERIC STUFF /////////////////////




int cmp_uint64_t (const void *p1, const void *p2 )
{
    uint64_t val1 = *((uint64_t*)p1);
    uint64_t val2 = *((uint64_t*)p2);

    if ( val1 < val2 )
        return -1;
    else if ( val1 > val2 )
        return 1;
    return 0;
}


////////////////////// HASHMAP STUFF ////////////////////////




HashItem *hashitem_create(sized_ptr_t dataPtr)
{
    HashItem *hashItem;

    size_t dataSize;
    size_t dataSizeAligned;

    dataSize = SIZED_PTR_SIZE(dataPtr);
    dataSizeAligned = align_size64(dataSize);


    hashItem = je_malloc( HASHITEM_DATA_OFFSET + dataSizeAligned );

    hashItem->dataSize = dataSize;
    // Copy data into the hash item
    memcpy(hashItem->data, SIZED_PTR_AS(dataPtr, void*), dataSizeAligned);

    uint32_t numPaddingBytes;

    numPaddingBytes = dataSizeAligned - dataSize;

    if ( numPaddingBytes > 0 )
        memset( & hashItem->data[dataSizeAligned - numPaddingBytes], 0x0, numPaddingBytes );

    hashItem->keyHash = 0;
    hashItem->next = NULL;

    return hashItem;
}

HashItem *hashitem_create_with_hashes(sized_ptr_t dataPtr, uint64_t keyHash)
{
    HashItem *hashItem;

    size_t dataSize;
    size_t dataSizeAligned;

    dataSize = SIZED_PTR_SIZE(dataPtr);
    dataSizeAligned = align_size64(dataSize);


    hashItem = je_malloc( sizeof(HashItem) + dataSizeAligned );

    hashItem->dataSize = SIZED_PTR_SIZE(dataPtr);
    memcpy(hashItem->data, SIZED_PTR_AS(dataPtr, void*), dataSizeAligned );

    hashItem->keyHash = keyHash;

    hashItem->next = NULL;

    return hashItem;
}


void hashitem_destroy(HashItem *hashItem)
{
    je_free(hashItem);
}


EagleDumpItem *hashitem_dump(HashItem *hashItem)
{

    size_t dataSizeAligned;
    size_t dataSize;

    dataSize = hashItem->dataSize;
    dataSizeAligned= align_size64(dataSize);

    size_t dumpSize = sizeof(uint64_t) + // key hashes
        sizeof(size_t) + // dataSize
        dataSizeAligned// data
    ;

    EagleDumpItem *hashItemForDump = je_malloc(EAGLEDUMP_OFFSET_BYTES + dumpSize);

    char *dumpBytesPtr = hashItemForDump->bytes;


    memcpy(dumpBytesPtr, &dataSize, sizeof(size_t));
    dumpBytesPtr += sizeof(size_t);

    memcpy(dumpBytesPtr, &hashItem->keyHash, sizeof(uint64_t));
    dumpBytesPtr += sizeof(uint64_t);

    memcpy(dumpBytesPtr, hashItem->data, dataSizeAligned);
    dumpBytesPtr += dataSizeAligned;

    hashItemForDump->numBytes = dumpSize;

    return hashItemForDump;
}


HashItem *hashitem_load(EagleDumpItem *dumpItem)
{
    //size_t dumpSize = dumpItem->numBytes;
    char *dumpItemBytesPtr = dumpItem->bytes;

    size_t dataSize;
    size_t dataSizeAligned;

    memcpy(&dataSize, dumpItemBytesPtr, sizeof(size_t));
    dumpItemBytesPtr += sizeof(size_t);

    dataSizeAligned = align_size64(dataSize);

    // Allocate our stored bytes + our skipped bytes
    HashItem *hashItem = je_malloc( HASHITEM_DATA_OFFSET + dataSizeAligned );

    hashItem->next = NULL;

    memcpy( & hashItem->keyHash, dumpItemBytesPtr, sizeof(uint64_t));

    hashItem->dataSize = dataSize;

    memcpy(hashItem->data, dumpItemBytesPtr, dataSizeAligned);

    return hashItem;
}


HashMap *hashmap_create(size_t numBuckets)
{
    HashMap *ret;

    if ( unlikely(numBuckets == 0 ) )
        return NULL;

    size_t tmpPow2 = 2; // Support 1 bucket? we could start at 1.  HashMap seems too heavy for that

    // Force numBuckets to be a power of 2
    while( tmpPow2 < numBuckets )
        tmpPow2 <<= 1;

    numBuckets = tmpPow2;

    // Allocate buckets and bucketTails into one block
    ret = je_malloc(sizeof(HashMap) + sizeof(HashItem *) * (numBuckets) +
            sizeof(HashItem*) * numBuckets);

    ret->numBuckets = numBuckets;

    // Only need to null the buckets
    memset( ret->buckets, 0x0, sizeof(HashItem *) * (numBuckets) );

    ret->bucketTails = (HashItem**) (((char*)ret) + sizeof(HashMap) + sizeof(HashItem *) * (numBuckets));

    ret->mutex = je_malloc( sizeof(pthread_mutex_t) );

    pthread_mutex_init(ret->mutex, NULL );

    return ret;
}

void hashmap_destroy(HashMap *hashMap)
{
    size_t numBuckets = hashMap->numBuckets;

    for(size_t i=0; i < numBuckets; i++ )
    {
        HashItem *curItem, *nextItem;

        curItem = hashMap->buckets[i];

        while(curItem)
        {
            nextItem = curItem->next;
            je_free(curItem);
            curItem = nextItem;
        }
    }

//    je_free(hashMap->bucketTails);

    pthread_mutex_destroy(hashMap->mutex);
    je_free(hashMap->mutex);

    je_free(hashMap);
}

void hashmap_destroy_from_ptr(void *hashMapPtr)
{
    HashMap *hashMap;

    hashMap = (HashMap*) hashMapPtr;

    hashmap_destroy(hashMap);
}

void hashmap_destroy_container_only(HashMap *hashMap)
{
//    je_free(hashMap->bucketTails);

    je_free(hashMap);
}


EagleDumpItem *hashmap_dump(HashMap *hashMap)
{

    size_t dumpSize = 0;
    EagleDumpItem *hashMapForDump;

    size_t numItems;
    HashItem **allItems;

    allItems = hashmap_get_all_items(hashMap, &numItems);

    EagleDumpItem **hashItemDumps;

    hashItemDumps = je_malloc(sizeof(EagleDumpItem *) * numItems);

    dumpSize += sizeof(size_t); // First element is the number of items

    // load all of our HashItem dumps, and calculate total size needed for our result
    for ( size_t i=0; i < numItems; i++)
    {
        EagleDumpItem *curHashDump;

        curHashDump = hashitem_dump( allItems[i] );

        hashItemDumps[i] = curHashDump;

        dumpSize += curHashDump->numBytes + sizeof(size_t);
    }

    dumpSize = align_size64(dumpSize);

    hashMapForDump = je_malloc( EAGLEDUMP_OFFSET_BYTES + dumpSize );
    hashMapForDump->numBytes = dumpSize;

    char *hashMapForDumpBytesPtr = (char*)hashMapForDump->bytes;

    // First entry in our output is the number of items
    memcpy(hashMapForDumpBytesPtr, &numItems, sizeof(size_t));
    hashMapForDumpBytesPtr += sizeof(size_t);

    // Now, write all of our items
    for( size_t i=0; i < numItems; i++)
    {
        size_t itemDumpSize = hashItemDumps[i]->numBytes;

        memcpy(hashMapForDumpBytesPtr, &itemDumpSize, sizeof(size_t));
        hashMapForDumpBytesPtr += sizeof(size_t);

        memcpy(hashMapForDumpBytesPtr, hashItemDumps[i]->bytes, itemDumpSize);
        hashMapForDumpBytesPtr += itemDumpSize;

        je_free(hashItemDumps[i]);
    }

    je_free(hashItemDumps);
    je_free(allItems);

    size_t diffBytes;

    diffBytes = hashMapForDumpBytesPtr - hashMapForDump->bytes;

    if ( diffBytes != dumpSize )
    {
        pt_print_stderr(PT_STATSTR("Size mismatch in HashMap dump! Expected "),
            PT_UINT64( dumpSize ),
            PT_STATSTR(" bytes, but got "),
            PT_UINT64( diffBytes ),
            PT_STATSTR( " bytes!\n")
        );

    }

    //printf("hashMapPtr - bytes = %lu   size=%lu\n", hashMapForDumpBytesPtr - hashMapForDump->bytes, dumpSize);

    return hashMapForDump;
}


/* take numBuckets as arg when loading so this can be configured and redone on startup */
HashMap *hashmap_load(EagleDumpItem *dumpItem, size_t numBuckets)
{
    HashMap *hashMap;

    // Alocate our result
    hashMap = hashmap_create(numBuckets);

    char *dumpItemBytesPtr = dumpItem->bytes;

    size_t numItems;

    // Extract our number of items
    memcpy(&numItems, dumpItemBytesPtr, sizeof(size_t));
    dumpItemBytesPtr += sizeof(size_t);

    HashItem *curHashItem;

    for( size_t i=0; i < numItems; i++ )
    {
        EagleDumpItem *curItemDump;

        curItemDump = (EagleDumpItem*) dumpItemBytesPtr;
        dumpItemBytesPtr += align_size64(EAGLEDUMP_OFFSET_BYTES + curItemDump->numBytes);

        curHashItem = hashitem_load(curItemDump);

        // TODO: Probably should move this into its own loop, and collect all the items in a HashItem ** for cache locality reasons
        hashmap_insert_item_nolock(hashMap, curHashItem);
    }


    return hashMap;
}


HashMap *hashmap_copy_and_expand_buckets(HashMap *oldHashMap, size_t newNumBuckets)
{
    // NOTE: Needs locked if used live
    size_t oldNumBuckets = oldHashMap->numBuckets;

    HashItem **oldBuckets = oldHashMap->buckets;

    // This will round up newNumBuckets to next pow2
    HashMap *newHashMap = hashmap_create(newNumBuckets);


    // Copy updated pow2 numBuckets to local variable
    newNumBuckets = newHashMap->numBuckets;


    for(size_t i=0; i < oldNumBuckets; i++)
    {
        //HashItem *prevItem = NULL;
        HashItem *oldItem = oldBuckets[i];

    //    // skip empty bucket
     //   if ( oldItem == NULL )
      //      continue;

        while ( oldItem != NULL )
//        for ( ; oldItem != NULL; prevItem = oldItem )
        {
            HashItem *nextItem;

            nextItem = oldItem->next;

            oldItem->next = NULL;

            // Insert the item into the new slot
            hashmap_insert_item_nolock(newHashMap, oldItem);

            oldItem = nextItem;
        }

    }

    je_free(newHashMap->mutex);
    newHashMap->mutex = oldHashMap->mutex;

    return newHashMap;
}


inline void hashmap_insert_item(HashMap *hashMap, HashItem *thisItem)
{
    size_t numBuckets;
    size_t bucketIdx;

    HashItem *bucket;

    uint64_t fastHash;


    pthread_mutex_lock(hashMap->mutex);

    thisItem->next = NULL;

    numBuckets = hashMap->numBuckets;

    fastHash = thisItem->keyHash;

    bucketIdx = hash_to_bucket_idx(numBuckets, fastHash);

    bucket = hashMap->buckets[bucketIdx];

    if ( bucket == NULL )
    {
        hashMap->buckets[bucketIdx] = thisItem;
        hashMap->bucketTails[bucketIdx] = thisItem;
    }
    else
    {
        HashItem *prevTail = hashMap->bucketTails[bucketIdx];

        prevTail->next = thisItem;
        hashMap->bucketTails[bucketIdx] = thisItem;
    }

    pthread_mutex_unlock(hashMap->mutex);

}

inline void hashmap_insert_item_nolock(HashMap *hashMap, HashItem *thisItem)
{
    size_t numBuckets;
    size_t bucketIdx;

    HashItem *bucket;

    uint64_t fastHash;

    // NOTE: We don't check of thisItem->next is NULL, which it should be prior to calling this function

    // TODO: Lock this
    thisItem->next = NULL;

    numBuckets = hashMap->numBuckets;

    fastHash = thisItem->keyHash;

    bucketIdx = hash_to_bucket_idx(numBuckets, fastHash);

    bucket = hashMap->buckets[bucketIdx];

    if ( bucket == NULL )
    {
        hashMap->buckets[bucketIdx] = thisItem;
        hashMap->bucketTails[bucketIdx] = thisItem;
    }
    else
    {
        HashItem *prevTail = hashMap->bucketTails[bucketIdx];

        prevTail->next = thisItem;
        hashMap->bucketTails[bucketIdx] = thisItem;
    }

}

HashItem *hashmap_insert(HashMap *hashMap, sized_ptr_t keyPtr, sized_ptr_t dataPtr)
{
    HashItem *thisItem;

    // TODO: Lock this

    thisItem = hashitem_create(dataPtr);
    if ( unlikely( SIZED_PTR_IS_NULL(keyPtr) ) )
    {
        printf("NOT SUPPORTED\n");
//        memcpy(&thisItem->keyHashes, &thisItem->dataHashes, sizeof(Multi64Hashes));

    }
    else
    {
        thisItem->keyHash = FAST_HASH_FUNC_SPTR(keyPtr);
    }

    // Data hashes are created in hashitem_create

    hashmap_insert_item(hashMap, thisItem);


    return thisItem;
}


HashItem* hashmap_remove_by_fasthash(HashMap *hashMap, uint64_t fastHash)
{
    size_t numBuckets;
    size_t bucketIdx;

    HashItem *bucket;

    numBuckets = hashMap->numBuckets;

    bucketIdx = hash_to_bucket_idx(numBuckets, fastHash);

    pthread_mutex_lock( hashMap->mutex );
    bucket = hashMap->buckets[bucketIdx];

    HashItem *prevBucketItem = NULL;
    HashItem *curBucketItem;


    for( curBucketItem = bucket; curBucketItem != NULL; prevBucketItem = curBucketItem , curBucketItem = curBucketItem->next )
    {
        if ( fastHash == curBucketItem->keyHash )
            break;

    }

    if ( unlikely(curBucketItem == NULL ) )
    {
        pthread_mutex_unlock( hashMap->mutex );
        return NULL;
    }

    curBucketItem->keyHash = 0; // clear the hashes so this will no longer match

    if ( curBucketItem != bucket )
    {
        // Remove this link
        prevBucketItem->next = curBucketItem->next;

        // If we had no next node, we were the tail. Update tails to previous node
        if ( hashMap->bucketTails[bucketIdx] == curBucketItem )
            hashMap->bucketTails[bucketIdx] = prevBucketItem;
    }
    else
    {
        // Start the bucket at the next node, or null
        hashMap->buckets[bucketIdx] = curBucketItem->next;

        if ( hashMap->buckets[bucketIdx] == NULL )
            hashMap->bucketTails[bucketIdx] = NULL; // Null the tail if we removed the only item in the bucket

        else if ( hashMap->bucketTails[bucketIdx] == curBucketItem )
            hashMap->bucketTails[bucketIdx] = curBucketItem->next;
    }

    //curBucketItem->next = NULL;

    pthread_mutex_unlock( hashMap->mutex );

    return curBucketItem;

}

HashItem *hashmap_find_item_by_key(HashMap *hashMap, sized_ptr_t keyPtr)
{
    size_t numBuckets;
    size_t bucketIdx;
    uint64_t fastHashValue;

    fastHashValue = FAST_HASH_FUNC_SPTR(keyPtr);

    numBuckets = hashMap->numBuckets;

    //printf("fastHash for %s is %lu\n", data, fastHashValue);

    bucketIdx = hash_to_bucket_idx(numBuckets, fastHashValue);

    //printf("Checking bucket id %d\n", bucketIdx);

    HashItem *bucket;

    bucket = hashMap->buckets[ bucketIdx ];
    if ( unlikely(bucket == NULL ) )
        return NULL;

    HashItem *curBucketItem;


    for( curBucketItem = bucket; curBucketItem != NULL; curBucketItem = curBucketItem->next )
    {
        if ( fastHashValue == curBucketItem->keyHash )
            return curBucketItem;

    }

    return NULL;
}

HashItem *hashmap_find_item_by_fast_hash(HashMap *hashMap, uint64_t fastHashValue)
{
    size_t numBuckets;
    size_t bucketIdx;

    numBuckets = hashMap->numBuckets;

    //printf("fastHash for %s is %lu\n", data, fastHashValue);

    bucketIdx = hash_to_bucket_idx(numBuckets, fastHashValue);

    //printf("Checking bucket id %d\n", bucketIdx);

    HashItem *bucket;

    bucket = hashMap->buckets[ bucketIdx ];
    if ( unlikely(bucket == NULL ) )
        return NULL;

    HashItem *curBucketItem;

    for( curBucketItem = bucket; curBucketItem != NULL; curBucketItem = curBucketItem->next )
    {
        if ( fastHashValue == curBucketItem->keyHash )
            return curBucketItem;

    }

    return NULL;
}


void *hashmap_find_value_by_fast_hash(HashMap *hashMap, uint64_t fastHashValue)
{
    size_t numBuckets;
    size_t bucketIdx;

    numBuckets = hashMap->numBuckets;

    //printf("fastHash for %s is %lu\n", data, fastHashValue);

    bucketIdx = hash_to_bucket_idx(numBuckets, fastHashValue);

    //printf("Checking bucket id %d\n", bucketIdx);

    HashItem *bucket;

    bucket = hashMap->buckets[ bucketIdx ];
    if ( unlikely(bucket == NULL ) )
        return NULL;

    HashItem *curBucketItem;

    for( curBucketItem = bucket; curBucketItem != NULL; curBucketItem = curBucketItem->next )
    {
        if ( fastHashValue == curBucketItem->keyHash )
            return curBucketItem->data;

    }

    return NULL;
}

#if 0
HashItem **hashmap_find_items_by_key(HashMap *hashMap, sized_ptr_t keyPtr, size_t *outNumFindItems)
{
    size_t numBuckets;
    size_t bucketIdx;
    uint64_t fastHashValue;

    HashItem **foundItems;
    size_t maxFoundItems = 64;
    size_t numFoundItems = 0;

    *outNumFindItems = 0;

    fastHashValue = FAST_HASH_FUNC_SPTR(keyPtr);

    numBuckets = hashMap->numBuckets;

    bucketIdx = hash_to_bucket_idx(numBuckets, fastHashValue);

    HashItem *bucket;

    bucket = hashMap->buckets[ bucketIdx ];
    if ( unlikely(bucket == NULL ) )
        return NULL;

    foundItems = je_malloc( sizeof(HashItem*) * maxFoundItems );

    HashItem *curBucketItem;

    for( curBucketItem = bucket; curBucketItem != NULL; curBucketItem = curBucketItem->next )
    {
        if ( fastHashValue == curBucketItem->keyHash )
        {

            if ( unlikely(numFoundItems + 1 >= maxFoundItems ) )
            {
                maxFoundItems *= 8;
                foundItems = je_realloc(foundItems, maxFoundItems * sizeof(HashItem*));
            }

            foundItems[numFoundItems] = curBucketItem;
            numFoundItems += 1;
        }
    }


    if ( unlikely(numFoundItems == 0 ) )
    {
        je_free(foundItems);
        foundItems = NULL;
    }
    else
    {
        foundItems = je_realloc(foundItems, numFoundItems * sizeof(HashItem*));
    }

    *outNumFindItems = numFoundItems;

    return foundItems;
}
#endif

typedef struct
{
    uint64_t keyHash;
    void *value;
} KeyValue;

void **hashmap_find_values_by_key(HashMap *hashMap, sized_ptr_t keyPtr, size_t *outNumFoundValues)
{
    size_t numBuckets;
    size_t bucketIdx;
    uint64_t fastHashValue;

    void **foundValues;
    size_t maxFoundValues = 128;
    size_t numFoundValues = 0;

    *outNumFoundValues = 0;

    fastHashValue = FAST_HASH_FUNC_SPTR(keyPtr);

    numBuckets = hashMap->numBuckets;

    bucketIdx = hash_to_bucket_idx(numBuckets, fastHashValue);

    HashItem *bucket;

    bucket = hashMap->buckets[ bucketIdx ];
    if ( unlikely( bucket == NULL ) )
        return NULL;

    foundValues = je_malloc( sizeof(void*) * maxFoundValues );

    size_t maxKeyValues = 128;
    KeyValue *keyValues = je_malloc( sizeof(KeyValue) * maxFoundValues );

    HashItem *curBucketItem;

    size_t keyValuesIdx = 0;

    for( curBucketItem = bucket; curBucketItem != NULL; curBucketItem = curBucketItem->next )
    {
        KeyValue thisKeyValue = { .keyHash = curBucketItem->keyHash, .value = curBucketItem->data };
        keyValues[keyValuesIdx++] = thisKeyValue;

        if ( unlikely(keyValuesIdx >= maxKeyValues - 1 ) )
        {
            maxKeyValues *= 8;
            keyValues = je_realloc(keyValues, sizeof(KeyValue) * maxKeyValues);
        }
    }
    size_t numKeyValues = keyValuesIdx;

    for ( keyValuesIdx =0; keyValuesIdx < numKeyValues; keyValuesIdx++)
    {
        KeyValue thisKeyValue = keyValues[ keyValuesIdx ];

        if ( fastHashValue == thisKeyValue.keyHash  )
        {
            numFoundValues += 1;

            if ( unlikely( numFoundValues >= maxFoundValues ) )
            {
                maxFoundValues *= 8;
                foundValues = je_realloc(foundValues, maxFoundValues * sizeof(HashItem*));
            }

            foundValues[numFoundValues - 1] = thisKeyValue.value;
        }
    }


    je_free(keyValues);

    if ( unlikely( numFoundValues == 0 ) )
    {
        je_free(foundValues);
        foundValues = NULL;
    }
    else
    {
        foundValues = je_realloc(foundValues, numFoundValues * sizeof(HashItem*));
    }

    *outNumFoundValues = numFoundValues;

    return foundValues;
}

HashItem **hashmap_get_all_items(HashMap *hashMap, size_t *outNumItems)
{
    size_t maxItems = 16;
    size_t numItems = 0;

    HashItem **ret;

    ret = je_malloc( sizeof(HashItem*) * maxItems);


    for(size_t i=0; i < hashMap->numBuckets; i++)
    {
        HashItem *thisItem = hashMap->buckets[i];
        if ( thisItem == NULL )
            continue;

        do {

            if ( unlikely( numItems + 1 > maxItems ) )
            {
                maxItems <<= 2;
                ret = je_realloc(ret, sizeof(HashItem *) * maxItems );
            }

            ret[numItems] = thisItem;
            numItems += 1;

            thisItem = thisItem->next;

        } while(thisItem != NULL );
    }

    // If we will save more than 5% of memory, realloc
    if ( maxItems >= numItems*.95 )
        ret = je_realloc(ret, sizeof(HashItem*) * numItems);

    *outNumItems = numItems;

    return ret;
}

void **hashmap_get_all_values(HashMap *hashMap, size_t *outNumItems)
{
    size_t maxItems = 16;
    size_t numItems = 0;

    void **ret;

    ret = je_malloc( sizeof(void*) * maxItems);


    for(size_t i=0; i < hashMap->numBuckets; i++)
    {
        HashItem *thisItem = hashMap->buckets[i];
        if ( thisItem == NULL )
            continue;

        do {

            if ( unlikely( numItems + 1 > maxItems ) )
            {
                maxItems <<= 2;
                ret = je_realloc(ret, sizeof(void*) * maxItems );
            }

            ret[numItems] = thisItem->data;
            numItems += 1;

            thisItem = thisItem->next;

        } while(thisItem != NULL );
    }

    // If we will save more than 5% of memory, realloc
    if ( maxItems >= numItems*.95 )
        ret = je_realloc(ret, sizeof(HashItem*) * numItems);

    *outNumItems = numItems;

    return ret;
}

void *hashmap_get_all_derefed_values(HashMap *hashMap, size_t *outNumItems)
{
    size_t maxItems = 16;
    size_t numItems = 0;

    void **ret;

    ret = je_malloc( sizeof(void*) * maxItems);


    for(size_t i=0; i < hashMap->numBuckets; i++)
    {
        HashItem *thisItem = hashMap->buckets[i];
        if ( thisItem == NULL )
            continue;

        do {

            if ( unlikely( numItems + 1 > maxItems ) )
            {
                maxItems <<= 2;
                ret = je_realloc(ret, sizeof(void*) * maxItems );
            }

            ret[numItems] = *((void**)thisItem->data);
            numItems += 1;

            thisItem = thisItem->next;

        } while(thisItem != NULL );
    }

    // If we will save more than 5% of memory, realloc
    if ( maxItems >= numItems*.95 )
        ret = je_realloc(ret, sizeof(HashItem*) * numItems);

    *outNumItems = numItems;

    return ret;
}

uint64_t *hashmap_get_all_fasthashes(HashMap *hashMap, size_t *outNumFastHashes)
{
    size_t maxItems = 16;
    size_t numItems = 0;

    uint64_t *ret;

    ret = je_malloc( sizeof(uint64_t) * maxItems);


    for(size_t i=0; i < hashMap->numBuckets; i++)
    {
        HashItem *thisItem = hashMap->buckets[i];
        if ( thisItem == NULL )
            continue;

        do {

            if ( unlikely( numItems + 1 > maxItems ) )
            {
                maxItems <<= 2;
                ret = je_realloc(ret, sizeof(uint64_t) * maxItems );
            }

            ret[numItems] = thisItem->keyHash;
            numItems += 1;

            thisItem = thisItem->next;

        } while(thisItem != NULL );
    }

    // If we will save more than 5% of memory, realloc
    if ( maxItems >= numItems*.95 )
        ret = je_realloc(ret, sizeof(uint64_t) * numItems);

    *outNumFastHashes = numItems;

    return ret;
}

HashItem *hashmap_swap_item_by_fasthash(HashMap *hashMap, uint64_t fastHashValue, HashItem *newItem)
{
    size_t numBuckets;
    size_t bucketIdx;

    numBuckets = hashMap->numBuckets;

    //printf("fastHash for %s is %lu\n", data, fastHashValue);

    bucketIdx = hash_to_bucket_idx(numBuckets, fastHashValue);

    //printf("Checking bucket id %d\n", bucketIdx);

    HashItem *bucket;

    pthread_mutex_lock( hashMap->mutex );
    bucket = hashMap->buckets[ bucketIdx ];
    if ( unlikely(bucket == NULL ) )
    {
        pthread_mutex_unlock( hashMap->mutex );
        return NULL;
    }

    HashItem *prevBucketItem = NULL;
    HashItem *curBucketItem;

    for( curBucketItem = bucket; curBucketItem != NULL; prevBucketItem = curBucketItem , curBucketItem = curBucketItem->next )
    {
        if ( fastHashValue == curBucketItem->keyHash )
            break;

    }

    if ( unlikely(curBucketItem == NULL ) )
    {
        pthread_mutex_unlock( hashMap->mutex );
        return NULL;
    }

    curBucketItem->keyHash = 0;

    if ( curBucketItem != bucket )
    {
        // Copy old link

        newItem->next = curBucketItem->next;
        //curBucketItem->next = NULL;

        prevBucketItem->next = newItem;

        // If we had no next node, we were the tail. Update tails to previous node
        if ( hashMap->bucketTails[bucketIdx] == curBucketItem )
            hashMap->bucketTails[bucketIdx] = newItem;
    }
    else
    {
        // Start the bucket at the next node, or null

        newItem->next = curBucketItem->next;
        //curBucketItem->next = NULL;

        hashMap->buckets[bucketIdx] = newItem;

        // If old tail was the item we swapped, make it our new item
        if ( hashMap->bucketTails[bucketIdx] == curBucketItem )
            hashMap->bucketTails[bucketIdx] = newItem;

    }

    pthread_mutex_unlock( hashMap->mutex );

    return curBucketItem;

}

bool hashmap_swap_item_by_olditem(HashMap *hashMap, HashItem *oldItem, HashItem *newItem)
{
    size_t numBuckets;
    size_t bucketIdx;

    numBuckets = hashMap->numBuckets;

    //printf("fastHash for %s is %lu\n", data, fastHashValue);

    bucketIdx = hash_to_bucket_idx(numBuckets, oldItem->keyHash);

    //printf("Checking bucket id %d\n", bucketIdx);

    HashItem *bucket;

    pthread_mutex_lock( hashMap->mutex );

    bucket = hashMap->buckets[ bucketIdx ];
    if ( unlikely(bucket == NULL ) )
    {
        pthread_mutex_unlock( hashMap->mutex );
        return false;
    }

    HashItem *prevBucketItem = NULL;
    HashItem *curBucketItem;

    for( curBucketItem = bucket; curBucketItem != NULL; prevBucketItem = curBucketItem , curBucketItem = curBucketItem->next )
    {
        if ( curBucketItem == oldItem )
            break;

    }

    if ( unlikely(curBucketItem == NULL ) )
    {
        pthread_mutex_unlock( hashMap->mutex );
        return false;
    }

    // Zero the old item's keyhash so it no longer matches
    curBucketItem->keyHash = 0;

    if ( curBucketItem != bucket )
    {
        // Copy old link

        newItem->next = curBucketItem->next;
        //curBucketItem->next = NULL;

        prevBucketItem->next = newItem;

        // If we had no next node, we were the tail. Update tails to previous node
        if ( hashMap->bucketTails[bucketIdx] == curBucketItem )
            hashMap->bucketTails[bucketIdx] = newItem;
    }
    else
    {
        // Start the bucket at the next node, or null

        newItem->next = curBucketItem->next;
        //curBucketItem->next = NULL;

        hashMap->buckets[bucketIdx] = newItem;

        // If old tail was the item we swapped, make it our new item
        if ( hashMap->bucketTails[bucketIdx] == curBucketItem )
            hashMap->bucketTails[bucketIdx] = newItem;

    }

    pthread_mutex_unlock( hashMap->mutex );

    return true;

}

#if 0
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
#endif

// vim: set ts=4 st=4 sw=4 expandtab
