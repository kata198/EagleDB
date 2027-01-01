/********************************************************************************
    Eagle/EagleDB/EagleSQL -- HashMap.c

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


/**********************************************
 *  ATTENTION:
 *
 *      Do NOT try to refactor this model.
 *
 *      It is already hand-tuned by experimental data,
 *      and has probably had the most hands-on time
 *      refining and optimizing of any part of this project.
 *
 *      Yes: Two different shapes and types of storage are used.
 *      Yes: Data is generic char[] and void* even when we are storing
 *             base types like record_id_t (uint64_t).
 *      Yes: It looks kinda ugly, and a lot of the functions seem
 *             like they could be rewritten a lot simpler.
 *           They cannot. The complexity is intentional.
 *           The means of access is intentional.
 *
 *      The forms of the data in char[] and void*
 *         prevents the compiler from being "too helpful" and
 *         optimizing away from the model itself.
 *
 *      This is about LOCALITY and reducing pressure on the MMU, *out of order execution*,
 *        and reducing page faults. THAT is where the speed is, not in code cleanliness or
 *        on-paper efficency.
 *
 *      Even things like records only using the first field of Multi64Hashes is IMPORTANT
 *      The zeros following are IMPORTANT. They are NOT wasted space.
 *      The CPU learns on our use of this model across the board, and becomes a cache riding MACHINE.
 *
 *      11.6x speed of sqlite3 at time of writing. You do not need to "fix" anything here.
 *      Inserts are Instant.
 *      Record access is instant.
 *
 *      Leave it alone.
 */

//#define XXH_INLINE_ALL

///////////////////////// GENERIC STUFF /////////////////////

#define FNV_OFFSET_BASIS_64 14695981039346656037ULL
#define FNV_PRIME_64 1099511628211ULL

uint64_t fnv1a_64(const void *data, size_t length)
{
    const unsigned char *byte_ptr = (const unsigned char *)data;
    uint64_t hash = FNV_OFFSET_BASIS_64;

    for (size_t i = 0; i < length; i++) {
        hash ^= byte_ptr[i];
        hash *= FNV_PRIME_64;
    }

    return hash;
}

uint64_t fnv1a_64_sptr(sized_ptr_t dataPtr)
{
    size_t length = SIZED_PTR_SIZE(dataPtr);
    const unsigned char *byte_ptr = SIZED_PTR_AS(dataPtr, const unsigned char *);
    uint64_t hash = FNV_OFFSET_BASIS_64;

    for (size_t i = 0; i < length; i++) {
        hash ^= byte_ptr[i];
        hash *= FNV_PRIME_64;
    }

    return hash;
}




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


bool multi64_in_list(Multi64Hashes needle, Multi64Hashes *haystack, size_t numHaystackItems)
{
    for ( size_t i=0; i < numHaystackItems; i++ )
    {
        if ( memcmp( & needle, & haystack[i], sizeof(Multi64Hashes) ) == 0 )
            return true;
    }
    return false;

}

size_t find_multi64_in_list(Multi64Hashes needle, Multi64Hashes *haystack, size_t numHaystackItems, bool *outFoundIt)
{
    for ( size_t i=0; i < numHaystackItems; i++ )
    {
        if ( memcmp( & needle, & haystack[i], sizeof(Multi64Hashes) ) == 0 )
        {
            *outFoundIt = true;
            return i;
        }
    }

    *outFoundIt = false;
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

    memset(&hashItem->keyHashes, 0x0, sizeof(Multi64Hashes));

    hashItem->next = NULL;

    return hashItem;
}

HashItem *hashitem_create_with_hashes(sized_ptr_t dataPtr, const Multi64Hashes keyHashes)
{
    HashItem *hashItem;

    size_t dataSize;
    size_t dataSizeAligned;

    dataSize = SIZED_PTR_SIZE(dataPtr);
    dataSizeAligned = align_size64(dataSize);


    hashItem = je_malloc( sizeof(HashItem) + dataSizeAligned );

    hashItem->dataSize = SIZED_PTR_SIZE(dataPtr);
    memcpy(hashItem->data, SIZED_PTR_AS(dataPtr, void*), dataSizeAligned );

    memcpy(&hashItem->keyHashes, &keyHashes, sizeof(Multi64Hashes));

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

    size_t dumpSize = sizeof(Multi64Hashes) + // key hashes
        sizeof(size_t) + // dataSize
        dataSizeAligned// data
    ;

    EagleDumpItem *hashItemForDump = je_malloc(EAGLEDUMP_OFFSET_BYTES + dumpSize);

    char *dumpBytesPtr = hashItemForDump->bytes;


    memcpy(dumpBytesPtr, &dataSize, sizeof(size_t));
    dumpBytesPtr += sizeof(size_t);

    memcpy(dumpBytesPtr, &hashItem->keyHashes, sizeof(Multi64Hashes));
    dumpBytesPtr += sizeof(Multi64Hashes);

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


    memcpy(&hashItem->keyHashes, dumpItemBytesPtr, sizeof(Multi64Hashes));
    dumpItemBytesPtr += sizeof(Multi64Hashes);

    // TODO: Align the memcpy by always allocating and reading 64-bit aligned data
    hashItem->dataSize = dataSize;

    memcpy(hashItem->data, dumpItemBytesPtr, dataSizeAligned);

    return hashItem;
}


void calculate_multi_hashes(sized_ptr_t dataPtr, Multi64Hashes *out)
{
    out->fastHash = fnv1a_64_sptr( dataPtr );

    out->xxHash = XXH3_128bits( SIZED_PTR_AS(dataPtr, char*),SIZED_PTR_SIZE(dataPtr));

    out->sourceSize = SIZED_PTR_SIZE(dataPtr);
    //MurmurHash3_x64_128(data, dataSize, MURMUR3_HASH_SEED, &out->murmur3_1);

}

static bool multi64_hashes_is_same(const Multi64Hashes firstHash, const Multi64Hashes otherHash)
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
    // TODO: Needs locked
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

    // NOTE: We don't check of thisItem->next is NULL, which it should be prior to calling this function

    // TODO: Lock this
    thisItem->next = NULL;

    numBuckets = hashMap->numBuckets;

    fastHash = thisItem->keyHashes.fastHash;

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

    fastHash = thisItem->keyHashes.fastHash;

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
        calculate_multi_hashes(keyPtr, &thisItem->keyHashes);
    }

    // Data hashes are created in hashitem_create

    hashmap_insert_item(hashMap, thisItem);


    return thisItem;
}


HashItem* hashmap_remove_by_hashes_and_value(HashMap *hashMap, Multi64Hashes keyHashes, bytes_t *dataValue)
{
    size_t numBuckets;
    size_t bucketIdx;

    HashItem *bucket;

    uint64_t fastHash;

    numBuckets = hashMap->numBuckets;

    fastHash = keyHashes.fastHash;

    bucketIdx = hash_to_bucket_idx(numBuckets, fastHash);

    pthread_mutex_lock( hashMap->mutex );

    bucket = hashMap->buckets[bucketIdx];

    HashItem *prevBucketItem = NULL;
    HashItem *curBucketItem;


    size_t dataValueSize = sizeof(size_t) + dataValue->numBytes;

    for( curBucketItem = bucket; curBucketItem != NULL; prevBucketItem = curBucketItem , curBucketItem = curBucketItem->next )
    {
        if ( multi64_hashes_is_same( keyHashes, curBucketItem->keyHashes ) )
            if ( memcmp(&curBucketItem->dataSize, dataValue, dataValueSize) == 0 ) // These both share the definition of bytes_t and will abort if sizes differ
//            if ( multi64_hashes_is_same( valueHashes, curBucketItem->dataHashes ) )
                break;

    }

    if ( unlikely(curBucketItem == NULL ) )
    {
        pthread_mutex_unlock( hashMap->mutex );
        return NULL;
    }

    memset(& curBucketItem->keyHashes, 0x0, sizeof(Multi64Hashes) ); // Zero the hashes so this will no longer match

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

   // curBucketItem->next = NULL;

    pthread_mutex_unlock( hashMap->mutex );

    return curBucketItem;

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
        if ( fastHash == curBucketItem->keyHashes.fastHash )
            break;

    }

    if ( unlikely(curBucketItem == NULL ) )
    {
        pthread_mutex_unlock( hashMap->mutex );
        return NULL;
    }

    memset(& curBucketItem->keyHashes, 0x0, sizeof(Multi64Hashes) ); // clear the hashes so this will no longer match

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

// TODO: UNUSED, user moved to chainmap
#if 0
HashItem** hashmap_remove_by_many_hashes_and_uint64_values(HashMap *hashMap, size_t bucketIdx, Multi64Hashes *keyHashes, size_t numKeyHashes, uint64_t_list uint64Values, size_t *outNumFoundChains)
{
    HashItem *bucket;

    *outNumFoundChains = 0;

    pthread_mutex_lock( hashMap->mutex );

    bucket = hashMap->buckets[bucketIdx];

    if ( bucket == NULL )
    {
        fprintf(stderr, "ERROR: TRIED TO REMOVE A NULL BUCKET\n");
        pthread_mutex_unlock( hashMap->mutex );
        return NULL;
    }


    HashItem *chainStart = NULL;
    HashItem *chainPrev  = NULL;

    HashItem *prevBucketItem = NULL;
    HashItem *curBucketItem;

    size_t numFoundChains = 0;
    size_t foundChainsSize = 8;

    HashItem **foundChains;

    foundChains = je_malloc( sizeof(HashItem*) * foundChainsSize );

    //printf("Chaining %lu record id deletes across %lu unique former values\n", U64_LIST_SIZE(uint64Values), numKeyHashes);

    // Just sort here for now TODO: Move this?
    qsort( U64_LIST_ALL( uint64Values ), U64_LIST_SIZE(uint64Values), sizeof(uint64_t), cmp_uint64_t );

    // TODO: collecct buckets removed and return

    for( curBucketItem = bucket; curBucketItem != NULL; prevBucketItem = curBucketItem , curBucketItem = curBucketItem->next )
    {

        if ( multi64_in_list( curBucketItem->keyHashes, keyHashes, numKeyHashes) &&
                    bsearch( (uint64_t*)curBucketItem->data, U64_LIST_ALL(uint64Values), U64_LIST_SIZE(uint64Values), sizeof(uint64_t), cmp_uint64_t) != NULL
        )
        {
            // This item is a match

            memset(curBucketItem->keyHashes, 0x0, sizeof(Multi64Hashes) ); // Clear the hashes while we delete so this entry won't match anything

            if ( chainStart != NULL )
                continue; // continue building the chain
            else
            {
                // Otherwise, start a new chain
                chainStart = curBucketItem;
                chainPrev = prevBucketItem;
            }
        }
        else
        {
            // Not a match, check if we have to end our chain
            if ( chainStart == NULL )
                continue; // No chain running, just skip

            if ( unlikely(chainStart == bucket) ) // No previous item, new head is on this bucket
            {
                // Only have to check single-item bucket case for tails, because we are at least prior to or are the tail otherwise
                if ( hashMap->bucketTails[bucketIdx] == bucket )
                {
                    hashMap->buckets[bucketIdx] = hashMap->bucketTails[bucketIdx] = curBucketItem;
                }
                else
                {
                    hashMap->buckets[bucketIdx] = curBucketItem;
                }
            }
            else
            {
                // We are not the start, so just remove the link
                chainPrev->next = curBucketItem;


                // Don't worry about tails, we at worst we are already the tail
            }

            if ( prevBucketItem )
                prevBucketItem->next = NULL; // Detatch the chain for our return TODO: Investigate this if we add this function back

            if ( numFoundChains + 1 >= foundChainsSize )
            {
                foundChainsSize <<= 1;
                foundChains = je_realloc( foundChains, sizeof(HashItem*) * foundChainsSize);
            }

            foundChains[numFoundChains++] = chainStart;


            // Chain is over
            chainStart = chainPrev = NULL;

        }

    } // End loop finding and unlinking chains

    // Check if we ended running the list with an active chain
    if ( chainStart != NULL )
    {
        if ( chainPrev == NULL )
        {
            // We have removed the entire bucket.
            hashMap->buckets[bucketIdx] = hashMap->bucketTails[bucketIdx] = NULL;
        }
        else
        {
            chainPrev->next = NULL; // Unlink everything after the node previous to the chain

            // Note, there is a race condition here if we are inserting during a remove

            hashMap->bucketTails[bucketIdx] = chainPrev;
        }
        if ( numFoundChains + 1 >= foundChainsSize )
        {
            foundChainsSize += 1;
            foundChains = je_realloc( foundChains, sizeof(HashItem*) * foundChainsSize);
        }

        foundChains[numFoundChains++] = chainStart;
    }

    pthread_mutex_unlock( hashMap->mutex );

    *outNumFoundChains = numFoundChains;

    if ( numFoundChains == 0 )
    {
        je_free(foundChains);
        return NULL;
    }

    return foundChains;

}
#endif

HashItem* hashmap_remove(HashMap *hashMap, sized_ptr_t keyPtr, bytes_t *dataPtr)
{
    Multi64Hashes keyHashes;

    calculate_multi_hashes(keyPtr, &keyHashes);

    return hashmap_remove_by_hashes_and_value(hashMap, keyHashes, dataPtr);
}

#if 0 //unused
// Don't use this outside testing
HashItem *hashmap_find_item(HashMap *hashMap, sized_ptr_t keyPtr, sized_ptr_t dataPtr)
{
    if ( SIZED_PTR_IS_NULL(keyPtr) )
        return hashmap_find_item_by_value(hashMap, dataPtr);
    else
        return hashmap_find_item_by_key(hashMap, keyPtr);
}
#endif

HashItem *hashmap_find_item_by_key(HashMap *hashMap, sized_ptr_t keyPtr)
{
    size_t numBuckets;
    size_t bucketIdx;
    uint64_t fastHashValue;

    Multi64Hashes keyHashes;

    calculate_multi_hashes( keyPtr, &keyHashes);
    fastHashValue = keyHashes.fastHash;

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
        if ( multi64_hashes_is_same( keyHashes, curBucketItem->keyHashes ) )
            return curBucketItem;

    }

    return NULL;
}

#if 0
HashItem *hashmap_find_item_by_keyhashes(HashMap *hashMap, Multi64Hashes keyHashes)
{
    size_t numBuckets;
    size_t bucketIdx;
    uint64_t fastHashValue;

    fastHashValue = keyHashes.fastHash;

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
        if ( multi64_hashes_is_same( keyHashes, curBucketItem->keyHashes ) )
            return curBucketItem;

    }

    return NULL;
}
#endif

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
        if ( fastHashValue == curBucketItem->keyHashes.fastHash )
            return curBucketItem;

    }

    return NULL;
}

#if 0 // unused
void *hashmap_find_value_by_key(HashMap *hashMap, sized_ptr_t keyPtr)
{
    size_t numBuckets;
    size_t bucketIdx;
    uint64_t fastHashValue;

    Multi64Hashes keyHashes;

    calculate_multi_hashes(keyPtr, &keyHashes);
    fastHashValue = keyHashes.fastHash;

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
        if ( multi64_hashes_is_same( keyHashes, curBucketItem->keyHashes ) )
            return curBucketItem->data;

    }

    return NULL;
}
#endif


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
        if ( fastHashValue == curBucketItem->keyHashes.fastHash )
            return curBucketItem->data;

    }

    return NULL;
}

#if 0 //unused
HashItem *hashmap_find_item_by_value(HashMap *hashMap, sized_ptr_t dataPtr)
{
    size_t numBuckets;
    size_t bucketIdx;
    uint64_t fastHashValue;

    Multi64Hashes valueDataHashes;

    calculate_multi_hashes(dataPtr, &valueDataHashes);
    fastHashValue = valueDataHashes.fastHash;

    numBuckets = hashMap->numBuckets;

    //printf("fastHash for %s is %lu\n", data, fastHashValue);

    bucketIdx = hash_to_bucket_idx(numBuckets, fastHashValue);

    //printf("Checking bucket id %d\n", bucketIdx);

    HashItem *bucket;

    bucket = hashMap->buckets[ bucketIdx ];
    if ( unlikely(bucket == NULL ) )
        return NULL;

    HashItem *curBucketItem;

    /* Check on values */
    for( curBucketItem = bucket; curBucketItem != NULL; curBucketItem = curBucketItem->next )
    {

        //printf("Comparing item: '%s' = '%s'\n", data, curBucketItem->data);
//        if ( multi64_hashes_is_same(curBucketItem->dataHashes, valueDataHashes ) )
            return curBucketItem;

    }

    return NULL;
}

// Don't use this function
HashItem **hashmap_find_items(HashMap *hashMap, sized_ptr_t keyPtr, sized_ptr_t dataPtr, size_t *outNumFindItems)
{
    if ( SIZED_PTR_IS_NULL(keyPtr) )
        return hashmap_find_items_by_key(hashMap, keyPtr, outNumFindItems);
    else
        return hashmap_find_items_by_value(hashMap, dataPtr, outNumFindItems);
}



HashItem **hashmap_find_items_by_key(HashMap *hashMap, sized_ptr_t keyPtr, size_t *outNumFindItems)
{
    size_t numBuckets;
    size_t bucketIdx;
    uint64_t fastHashValue;

    Multi64Hashes keyHashes;

    HashItem **foundItems;
    size_t maxFoundItems = 64;
    size_t numFoundItems = 0;

    *outNumFindItems = 0;

    calculate_multi_hashes(keyPtr, &keyHashes);
    fastHashValue = keyHashes.fastHash;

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
        if ( multi64_hashes_is_same( keyHashes, curBucketItem->keyHashes ) )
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

HashItem **hashmap_find_items_by_value(HashMap *hashMap, sized_ptr_t dataPtr, size_t *outNumFindItems)
{
    size_t numBuckets;
    size_t bucketIdx;
    uint64_t fastHashValue;

    Multi64Hashes valueDataHashes;

    HashItem **foundItems;
    size_t maxFoundItems = 64;
    size_t numFoundItems = 0;

    *outNumFindItems = 0;

    calculate_multi_hashes(dataPtr, &valueDataHashes);
    fastHashValue = valueDataHashes.fastHash;

    numBuckets = hashMap->numBuckets;

    bucketIdx = hash_to_bucket_idx(numBuckets, fastHashValue);

    HashItem *bucket;

    bucket = hashMap->buckets[ bucketIdx ];
    if ( unlikely(bucket == NULL ) )
        return NULL;

    foundItems = je_malloc( sizeof(HashItem*) * maxFoundItems );

    HashItem *curBucketItem;


    /* Check on values */
    for( curBucketItem = bucket; curBucketItem != NULL; curBucketItem = curBucketItem->next )
    {

  //      if ( multi64_hashes_is_same(curBucketItem->dataHashes, valueDataHashes ) )
        if ( 1 )
        {
            numFoundItems += 1;

            if ( unlikely(numFoundItems >= maxFoundItems ) )
            {
                maxFoundItems *= 8;
                foundItems = je_realloc(foundItems, maxFoundItems * sizeof(HashItem*));
            }

            foundItems[numFoundItems - 1] = curBucketItem;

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

typedef struct
{
    Multi64Hashes keyHashes;
    void *value;
} KeyValue;

void **hashmap_find_values_by_key(HashMap *hashMap, sized_ptr_t keyPtr, size_t *outNumFoundValues)
{
    size_t numBuckets;
    size_t bucketIdx;
    uint64_t fastHashValue;

    Multi64Hashes keyHashes;

    void **foundValues;
    size_t maxFoundValues = 128;
    size_t numFoundValues = 0;

    *outNumFoundValues = 0;

    calculate_multi_hashes(keyPtr, &keyHashes);
    fastHashValue = keyHashes.fastHash;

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
        KeyValue thisKeyValue = { .keyHashes = curBucketItem->keyHashes, .value = curBucketItem->data };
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

        if ( multi64_hashes_is_same( keyHashes, thisKeyValue.keyHashes ) )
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

#if 0
void **hashmap_find_derefed_values_by_key(HashMap *hashMap, sized_ptr_t keyPtr, size_t *outNumFoundValues)
{
    size_t numBuckets;
    size_t bucketIdx;
    uint64_t fastHashValue;

    Multi64Hashes keyHashes;

    void **foundValues;
    size_t numFoundValues = 0;
    size_t maxKeyValues = 128;

    *outNumFoundValues = 0;

    calculate_multi_hashes(keyPtr, &keyHashes);
    fastHashValue = keyHashes.fastHash;

    numBuckets = hashMap->numBuckets;

    bucketIdx = hash_to_bucket_idx(numBuckets, fastHashValue);

    HashItem *bucket;

    bucket = hashMap->buckets[ bucketIdx ];
    if ( unlikely( bucket == NULL ) )
        return NULL;

    KeyValue *keyValues = je_malloc( sizeof(KeyValue) * maxKeyValues );

    HashItem *curBucketItem;

    size_t keyValuesIdx = 0;

    // This is expensive when a lot of bucket items match the key.
    //   Keep everything hot, walk the buckets and extract the members, then compare.
    for( curBucketItem = bucket; curBucketItem != NULL; curBucketItem = curBucketItem->next )
    {
        KeyValue thisKeyValue = { .keyHashes = curBucketItem->keyHashes, .value = *( (void**)curBucketItem->data) };
        keyValues[keyValuesIdx++] = thisKeyValue;

        if ( unlikely(keyValuesIdx >= maxKeyValues - 1 ) )
        {
            maxKeyValues *= 8;
            keyValues = je_realloc(keyValues, sizeof(KeyValue) * maxKeyValues);
        }
    }
    size_t numKeyValues = keyValuesIdx;

    foundValues = je_malloc( sizeof(void*) * numKeyValues );

    for ( keyValuesIdx =0; keyValuesIdx < numKeyValues; keyValuesIdx++)
    {
        KeyValue thisKeyValue = keyValues[ keyValuesIdx ];

        if ( multi64_hashes_is_same( keyHashes, thisKeyValue.keyHashes ) )
        {
            foundValues[numFoundValues] = thisKeyValue.value;
            numFoundValues += 1;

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

void **hashmap_find_derefed_values_by_keyhashes(HashMap *hashMap, Multi64Hashes keyHashes, size_t *outNumFoundValues)
{
    size_t numBuckets;
    size_t bucketIdx;
    uint64_t fastHashValue;

    void **foundValues;
    size_t numFoundValues = 0;
    size_t maxKeyValues = 128;

    *outNumFoundValues = 0;

    fastHashValue = keyHashes.fastHash;

    numBuckets = hashMap->numBuckets;

    bucketIdx = hash_to_bucket_idx(numBuckets, fastHashValue);

    HashItem *bucket;

    bucket = hashMap->buckets[ bucketIdx ];
    if ( unlikely( bucket == NULL ) )
        return NULL;

    KeyValue *keyValues = je_malloc( sizeof(KeyValue) * maxKeyValues );

    HashItem *curBucketItem;

    size_t keyValuesIdx = 0;

    // This is expensive when a lot of bucket items match the key.
    //   Keep everything hot, walk the buckets and extract the members, then compare.
    for( curBucketItem = bucket; curBucketItem != NULL; curBucketItem = curBucketItem->next )
    {
        KeyValue thisKeyValue = { .keyHashes = curBucketItem->keyHashes, .value = *( (void**)curBucketItem->data) };
        keyValues[keyValuesIdx++] = thisKeyValue;

        if ( unlikely(keyValuesIdx >= maxKeyValues - 1 ) )
        {
            maxKeyValues *= 8;
            keyValues = je_realloc(keyValues, sizeof(KeyValue) * maxKeyValues);
        }
    }
    size_t numKeyValues = keyValuesIdx;

    foundValues = je_malloc( sizeof(void*) * numKeyValues );

    for ( keyValuesIdx =0; keyValuesIdx < numKeyValues; keyValuesIdx++)
    {
        KeyValue thisKeyValue = keyValues[ keyValuesIdx ];

        if ( multi64_hashes_is_same( keyHashes, thisKeyValue.keyHashes ) )
        {
            foundValues[numFoundValues] = thisKeyValue.value;
            numFoundValues += 1;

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

void **hashmap_find_values_by_keyhashes(HashMap *hashMap, Multi64Hashes keyHashes, size_t *outNumFoundValues)
{
    size_t numBuckets;
    size_t bucketIdx;
    uint64_t fastHashValue;

    void **foundValues;
    size_t maxFoundValues = 128;
    size_t numFoundValues = 0;

    *outNumFoundValues = 0;

    fastHashValue = keyHashes.fastHash;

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
        KeyValue thisKeyValue = { .keyHashes = curBucketItem->keyHashes, .value = curBucketItem->data };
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

        if ( multi64_hashes_is_same( keyHashes, thisKeyValue.keyHashes ) )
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
#endif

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

Multi64Hashes **hashmap_get_all_keyhashes(HashMap *hashMap, size_t *outNumKeyHashes)
{
    size_t maxItems = 16;
    size_t numItems = 0;

    Multi64Hashes **ret;

    ret = je_malloc( sizeof(Multi64Hashes*) * maxItems);


    for(size_t i=0; i < hashMap->numBuckets; i++)
    {
        HashItem *thisItem = hashMap->buckets[i];
        if ( thisItem == NULL )
            continue;

        do {

            if ( unlikely( numItems + 1 > maxItems ) )
            {
                maxItems <<= 2;
                ret = je_realloc(ret, sizeof(Multi64Hashes*) * maxItems );
            }

            ret[numItems] = &thisItem->keyHashes;
            numItems += 1;

            thisItem = thisItem->next;

        } while(thisItem != NULL );
    }

    // If we will save more than 5% of memory, realloc
    if ( maxItems >= numItems*.95 )
        ret = je_realloc(ret, sizeof(Multi64Hashes*) * numItems);

    *outNumKeyHashes = numItems;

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

            ret[numItems] = thisItem->keyHashes.fastHash;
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

#if 0
// Returns the old item for late free
HashItem *hashmap_swap_item_by_keyhashes(HashMap *hashMap, Multi64Hashes keyHashes, HashItem *newItem)
{
    size_t numBuckets;
    size_t bucketIdx;
    uint64_t fastHashValue;

    fastHashValue = keyHashes.fastHash;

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

    HashItem *prevItem = NULL;
    HashItem *curBucketItem;

    for( curBucketItem = bucket; curBucketItem != NULL; prevItem = curBucketItem , curBucketItem = curBucketItem->next )
    {
        if ( multi64_hashes_is_same( keyHashes, curBucketItem->keyHashes ) )
        {
            // Copy the ->next value so we don't break the chain
            newItem->next = curBucketItem->next;
            if ( prevItem == NULL )
            {
                // Replace the bucket head with our item
                hashMap->buckets[ bucketIdx] = newItem;
            }
            else
            {
                // Otherwise, we are in the chain. Swap on the previous node
                prevItem->next = newItem;

                if ( unlikely(prevItem->next != newItem->next) )
                {
                    // If prevItem->next == NULL, OK - Case where insert happened during our swap, and hit our value
                    if ( prevItem->next != NULL )
                    {
                        if ( newItem->next == NULL ) // Somebody inserted on the old item, correcct the insert
                            newItem->next = prevItem->next;
                        else
                        {
                            fprintf(stderr, "Panic! Tried to swap a hash item, and BOTH the old and new pointer got different inserts. need to write code to merge. Records have been lost.\n");
                        }
                    }

                } // End thread safety
            }

            // Update tail to our new item, if needed
            if ( hashMap->bucketTails[ bucketIdx] == curBucketItem || hashMap->bucketTails[ bucketIdx] == NULL)
                hashMap->bucketTails[ bucketIdx] = newItem;

            pthread_mutex_unlock( hashMap->mutex );
            return curBucketItem;
        }

    }

    pthread_mutex_unlock( hashMap->mutex );
    return NULL;
}
#endif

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
        if ( fastHashValue == curBucketItem->keyHashes.fastHash )
            break;

    }

    if ( unlikely(curBucketItem == NULL ) )
    {
        pthread_mutex_unlock( hashMap->mutex );
        return NULL;
    }

    memset( & curBucketItem->keyHashes, 0x0, sizeof(Multi64Hashes) );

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

    bucketIdx = hash_to_bucket_idx(numBuckets, oldItem->keyHashes.fastHash);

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

    // Zero the old item's keyhashes so it no longer matches
    memset( & curBucketItem->keyHashes, 0x0, sizeof(Multi64Hashes) );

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

Multi64Hashes_SplitBuckets * hashmap_splitbuckets_create( HashMap *hashMap, Multi64Hashes *allKeyHashes, size_t numKeyHashes)
{
    size_t numBuckets;

    numBuckets = hashMap->numBuckets;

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

void hashmap_splitbuckets_destroy( Multi64Hashes_SplitBuckets *splitBuckets )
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

void **hashmap_splitbuckets_find_derefed_values_by_keyhashes(HashMap *hashMap, Multi64Hashes_SplitBuckets *splitBuckets, size_t *outNumFoundValues)
{

    size_t numSplitBuckets;
    size_t bucketIdx;

    void **foundValues = NULL;
    size_t maxFoundValuesSize;

    size_t numFoundValues = 0;
    size_t maxKeyValues = 128;

    *outNumFoundValues = 0;

    KeyValue *keyValues = je_malloc( sizeof(KeyValue) * maxKeyValues );


    numSplitBuckets = splitBuckets->numSplitBuckets;

    Multi64Hashes_ByBucket *hashesByBuckets;

    hashesByBuckets = splitBuckets->byBuckets;


    for ( size_t byBucketIdx = 0; byBucketIdx < numSplitBuckets; byBucketIdx++ )
    {

        Multi64Hashes_ByBucket hashesByThisBucket = hashesByBuckets[ byBucketIdx ];


        bucketIdx = hashesByThisBucket.bucketIdx;

        HashItem *bucket;

        bucket = hashMap->buckets[ bucketIdx ];
        if ( unlikely( bucket == NULL ) )
            continue;


        HashItem *curBucketItem;

        size_t keyValuesIdx = 0;

        // This is expensive when a lot of bucket items match the key.
        //   Keep everything hot, walk the buckets and extract the members, then compare.
        for( curBucketItem = bucket; curBucketItem != NULL; curBucketItem = curBucketItem->next )
        {
            KeyValue thisKeyValue = { .keyHashes = curBucketItem->keyHashes, .value = *( (void**)curBucketItem->data) };
            keyValues[keyValuesIdx++] = thisKeyValue;

            if ( unlikely(keyValuesIdx >= maxKeyValues - 1 ) )
            {
                maxKeyValues <<= 3;
                keyValues = je_realloc(keyValues, sizeof(KeyValue) * maxKeyValues);
            }
        }
        size_t numKeyValues = keyValuesIdx;

        if ( foundValues == NULL )
        {
            maxFoundValuesSize = numKeyValues * 1.2 * numSplitBuckets; // Assume we will be about even across hashes, + 20%
            foundValues = je_malloc( sizeof(void*) * maxFoundValuesSize );
        }
        else if ( numFoundValues + numKeyValues >= maxFoundValuesSize )
        {
            maxFoundValuesSize = (maxFoundValuesSize + numKeyValues) * 1.2;
            foundValues = je_realloc( foundValues, sizeof(void*) * maxFoundValuesSize);
        }

        for ( keyValuesIdx =0; keyValuesIdx < numKeyValues; keyValuesIdx++)
        {
            KeyValue thisKeyValue = keyValues[ keyValuesIdx ];

            if ( multi64_in_list( thisKeyValue.keyHashes, hashesByThisBucket.hashes, hashesByThisBucket.numHashes ) )
            {
                foundValues[numFoundValues] = thisKeyValue.value;
                numFoundValues += 1;

            }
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

// vim: set ts=4 st=4 sw=4 expandtab
