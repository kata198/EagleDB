/********************************************************************************
    Eagle/EagleDB/EagleSQL -- MultiHashMap.c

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

    MultiHashMap - A one-level hashed chainmap implementation, but instead of 1 hash it is an arbitrary list of hashes

        Use this for grouping/access against multiple keys.

        It loses a lot of the magic performance HashMap has, but is useful in certain scenarios.

**********************************************************************************/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stddef.h>
#include <pthread.h>

#include "EagleTypes.h"

#include "EagleAlign.h"

#include "eagle_hash.h"

#include "EagleDump.h"

#include "HashMap.h"

#include "MultiHashMap.h"

#include "jemalloc_or_slow.h"

MultiHashItem *multihash_item_create_with_hashes(void *dataPtr, Multi64Hashes *keyHashes, size_t numKeyHashes)
{
    MultiHashItem *hashItem;

    hashItem = je_malloc( sizeof(HashItem) + sizeof(Multi64Hashes) * numKeyHashes );

    hashItem->dataPtr = dataPtr;

    memcpy(hashItem->keyHashes, keyHashes, sizeof(Multi64Hashes) * numKeyHashes);

    hashItem->next = NULL;

    return hashItem;
}

void multihash_item_destroy(MultiHashItem *hashItem)
{
    je_free( hashItem );
}

MultiHashMap *multihash_map_create(size_t numBuckets, size_t numKeyHashes)
{
    MultiHashMap *ret;

    if ( unlikely(numBuckets == 0 ) )
        return NULL;

    size_t tmpPow2 = 2; // Support 1 bucket? we could start at 1.  HashMap seems too heavy for that

    // Force numBuckets to be a power of 2
    while( tmpPow2 < numBuckets )
        tmpPow2 <<= 1;

    numBuckets = tmpPow2;


    size_t baseBucketsSize;

    baseBucketsSize = sizeof(MultiHashItem *) * numBuckets;

    // Allocate buckets and bucketTails into one block
    ret = je_malloc(sizeof(MultiHashMap) + baseBucketsSize +
            sizeof(MultiHashItem*) * numBuckets);

    ret->numBuckets = numBuckets;
    ret->numKeyHashes = numKeyHashes;

    // Only need to null the buckets
    memzero64( ret->buckets, baseBucketsSize );

    ret->bucketTails = (MultiHashItem**) (((char*)ret) + sizeof(MultiHashMap) + baseBucketsSize);

    return ret;
}

void multihash_map_insert_item(MultiHashMap *hashMap, MultiHashItem *thisItem)
{
    size_t numBuckets;
    size_t bucketIdx;

    MultiHashItem *bucket;

    uint64_t fastHash;

    thisItem->next = NULL;

    numBuckets = hashMap->numBuckets;

    fastHash = thisItem->keyHashes[0].fastHash;

    bucketIdx = hash_to_bucket_idx(numBuckets, fastHash);

    bucket = hashMap->buckets[bucketIdx];

    if ( bucket == NULL )
    {
        hashMap->buckets[bucketIdx] = thisItem;
        hashMap->bucketTails[bucketIdx] = thisItem;
    }
    else
    {
        MultiHashItem *prevTail = hashMap->bucketTails[bucketIdx];

        prevTail->next = thisItem;
        hashMap->bucketTails[bucketIdx] = thisItem;
    }


}

// destroy hashmap and all items within
void multihash_map_destroy(MultiHashMap *hashMap)
{
    size_t numBuckets = hashMap->numBuckets;

    for(size_t i=0; i < numBuckets; i++ )
    {
        MultiHashItem *curItem, *nextItem;

        curItem = hashMap->buckets[i];

        while(curItem)
        {
            nextItem = curItem->next;
            je_free(curItem);
            curItem = nextItem;
        }
    }

//    je_free(hashMap->bucketTails);

    je_free(hashMap);
}

#include <immintrin.h>
#include <stdbool.h>

#ifdef __AVX2__

bool compare_32bytes_avx2(const void *a, const void *b)
{
    // Load 32 bytes of packed integer data
    __m256i vecA = _mm256_loadu_si256((const __m256i *)a);
    __m256i vecB = _mm256_loadu_si256((const __m256i *)b);

    // Compare all 32 bytes for equality simultaneously
    // If a byte matches, the output byte is set to 0xFF. If not, 0x00.
    __m256i cmp = _mm256_cmpeq_epi8(vecA, vecB);

    // Move the sign bits of all 32 bytes into a 32-bit integer
    uint32_t mask = (uint32_t)_mm256_movemask_epi8(cmp);

    // If all 32 bytes are equal, the mask will be 0xFFFFFFFF
    return ! (mask ^ 0xFFFFFFFF);
}
#endif

bool cmp_multiple_hashes( Multi64Hashes * restrict keyHashes1, Multi64Hashes * restrict keyHashes2, size_t numKeyHashes)
{
    bool success = true;

    size_t numChecksRemaining = numKeyHashes;

    do
    {

        #ifdef __AVX2__
          success = compare_32bytes_avx2( keyHashes1, keyHashes2 );
        #else
          success = !! ( memcmp( keyHashes1, keyHashes2, sizeof(Multi64Hashes) ) == 0 );
        #endif

        if ( !success )
            return false;

        keyHashes1++;
        keyHashes2++;


    } while ( --numChecksRemaining );

    return true;

}


MultiHashItem *multihash_map_find_item_by_keyhashes(MultiHashMap *hashMap, Multi64Hashes *keyHashes)
{
    size_t numBuckets;
    size_t bucketIdx;
    uint64_t fastHashValue;

    size_t numKeyHashes = hashMap->numKeyHashes;

    fastHashValue = keyHashes[0].fastHash;

    numBuckets = hashMap->numBuckets;

    //printf("fastHash for %s is %lu\n", data, fastHashValue);

    bucketIdx = hash_to_bucket_idx(numBuckets, fastHashValue);

    //printf("Checking bucket id %d\n", bucketIdx);

    MultiHashItem *bucket;

    bucket = hashMap->buckets[ bucketIdx ];
    if ( unlikely(bucket == NULL ) )
        return NULL;

    MultiHashItem *curBucketItem;

    bool success = false;

    for( curBucketItem = bucket; curBucketItem != NULL; curBucketItem = curBucketItem->next )
    {
        success = cmp_multiple_hashes( keyHashes, curBucketItem->keyHashes, numKeyHashes );
        if ( success )
            return curBucketItem;
    }

    return NULL;
}

void **multihash_map_get_all_pointers(MultiHashMap *hashMap, size_t *outNumItems)
{
    size_t maxItems = 16;
    size_t numItems = 0;

    void **ret;

    ret = je_malloc( sizeof(void*) * maxItems);


    for(size_t i=0; i < hashMap->numBuckets; i++)
    {
        MultiHashItem *thisItem = hashMap->buckets[i];
        if ( thisItem == NULL )
            continue;

        do {

            if ( unlikely( numItems + 1 > maxItems ) )
            {
                maxItems <<= 2;
                ret = je_realloc(ret, sizeof(void*) * maxItems );
            }

            ret[numItems] = thisItem->dataPtr;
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


// vim: set ts=4 st=4 sw=4 expandtab
