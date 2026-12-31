/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleSet.c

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

    EagleSet - A very specialized and performant Set implementation. Or call it a bitmap hashmap jigglypuff bat map, whatever floats your boat.

        As EagleSet_PositiveUnique64Map - It supports set operations (difference/union/intersection/contains) EXTREMELY fast. Faster than you can generate the numbers!
            Very cache/OOE friendly, even though it's "random access" because everything is so small and aligned, it just rides L1.

                Used by filters and several other internal processes

        As EagleSet_PositiveUnique64_AddlDataMap - A 1:1 map of uint64_t with very fast search. Can be used for 1:1 associations where sequential arrays are not applicable 

                Used by several internal processes
    

**********************************************************************************/


#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

#include "eagle_opt.h"

#include "jemalloc_or_slow.h"

#include "EagleSet.h"

EagleSet_PositiveUnique64Map *eagleset_positiveunique64_map_create(const uint64_t *numberList, size_t numNumbers)
{
    EagleSet_PositiveUnique64Map *eagleSet;
    size_t numNumberBuckets;
    size_t sizeNeededNonPow2;

    // Set a higher capacity to lower miss rate. 2.5x might be excessive
    sizeNeededNonPow2 = numNumbers * EAGLESET_POSITIVE_UNIQUE_64_MAP_EXTRA_CAPACITY_MULTIPLIER;

    // Start at 16, and round up to the next higher power of 2 than #sizeNeededNonPow2
    numNumberBuckets = 16;
    while ( numNumberBuckets < sizeNeededNonPow2 )
        numNumberBuckets <<= 1;


    eagleSet = je_calloc(1,  sizeof(EagleSet_PositiveUnique64Map) + sizeof(uint64_t) * numNumberBuckets );

    eagleSet->numNumberBuckets = numNumberBuckets;

    uint64_t *numberBuckets = eagleSet->numberBuckets;

    size_t mask;
    size_t slotIndex;

    // Power of 2 mask, set all bits lower so we can wrap without mod %
    mask = numNumberBuckets - 1;

    for( size_t i=0; i < numNumbers; i++ )
    {
        uint64_t thisNumber = numberList[i];

        if ( unlikely(thisNumber == 0 )) // skip 0
            continue;

        slotIndex = thisNumber & mask;

        // Make sure our slot index is empty
        while( numberBuckets[slotIndex] != 0  )
            slotIndex = (slotIndex + 1 ) & mask;

        numberBuckets[slotIndex] = thisNumber;
    }

    return eagleSet;
}

void eagleset_positiveunique64_map_destroy(EagleSet_PositiveUnique64Map *eagleSet)
{
    je_free(eagleSet);
}


// leftNumbers AND rightNumbers, exists in both
uint64_t *eagleset_positiveunique64_intersect_list(const uint64_t *leftNumbers, size_t numLeftNumbers, const uint64_t *rightNumbers, size_t numRightNumbers, size_t *outNumResults)
{
    size_t numResults = 0;
    uint64_t *results;

    if ( numLeftNumbers <= numRightNumbers )
    {
        if ( numLeftNumbers == 0 )
        {
            *outNumResults = 0;
            return NULL;
        }
    }
    else
    {
        /* if right is smaller, Swap left and right so our map is created on the smaller set */
        const uint64_t *tmpSwapNumbers;
        size_t tmpSwapNumNumbers;

        tmpSwapNumbers = leftNumbers;
        tmpSwapNumNumbers = numLeftNumbers;

        leftNumbers = rightNumbers;
        numLeftNumbers = numRightNumbers;

        rightNumbers = tmpSwapNumbers;
        numRightNumbers = tmpSwapNumNumbers;
    }

    EagleSet_PositiveUnique64Map *eagleSet = eagleset_positiveunique64_map_create(leftNumbers, numLeftNumbers);


    // Max we can have is the size of the smaller set, if all members intersect
    results = je_malloc( sizeof(uint64_t) * numLeftNumbers );


    uint64_t *numberBuckets = eagleSet->numberBuckets;

    size_t mask;
    size_t slotIndex;

    // Power of 2 mask, set all bits lower so we can wrap without mod %
    mask = eagleSet->numNumberBuckets - 1;

    for ( size_t i=0; i < numRightNumbers; i++ )
    {
        uint64_t thisNumber = rightNumbers[i];

        if ( unlikely(thisNumber == 0 )) // skip 0
            continue;

        slotIndex = thisNumber & mask;

        // Check that bucket is filled, and progress until not filled or match
        while( numberBuckets[slotIndex] != 0  )
        {
            if ( numberBuckets[slotIndex] == thisNumber )
            {
                // Found our match
                results[numResults] = thisNumber;
                numResults++;
                break;
            }
            // collision, keep moving
            slotIndex = (slotIndex + 1 ) & mask;
        }
    }

    eagleset_positiveunique64_map_destroy(eagleSet);


    // No results? No reply!
    if ( numResults == 0 )
    {
        je_free(results);
        *outNumResults = 0;
        return NULL;
    }

    // Shrink our result map down to needed size
    results = je_realloc(results, sizeof(uint64_t) * numResults);

    *outNumResults = numResults;

    return results;
}

uint64_t *eagleset_positiveunique64_ensure_present(const uint64_t *sourceNumbers, size_t numSourceNumbers, const uint64_t *haystackNumbers, size_t numHaystackNumbers, size_t *outNumResults)
{
    size_t numResults = 0;
    uint64_t *results;


    bool hasZero = 0;

    hasZero = (numSourceNumbers == 0) | (numHaystackNumbers == 0);

    if ( hasZero )
    {
        *outNumResults = 0;
        return NULL;
    }

    EagleSet_PositiveUnique64Map *eagleSet = eagleset_positiveunique64_map_create(haystackNumbers, numHaystackNumbers);


    // Max we can have is the size of the source set, if all numbers are present
    results = je_malloc( sizeof(uint64_t) * numSourceNumbers );


    uint64_t *numberBuckets = eagleSet->numberBuckets;

    size_t mask;
    size_t slotIndex;

    // Power of 2 mask, set all bits lower so we can wrap without mod %
    mask = eagleSet->numNumberBuckets - 1;

    for ( size_t i=0; i < numSourceNumbers; i++ )
    {
        uint64_t thisNumber = sourceNumbers[i];

        if ( unlikely(thisNumber == 0 )) // skip 0
        {
            continue;
        }

        slotIndex = thisNumber & mask;

        // Check that bucket is filled, and progress until not filled or match
        while( numberBuckets[slotIndex] != 0  )
        {
            if ( numberBuckets[slotIndex] == thisNumber )
            {
                // Found our match
                results[numResults] = thisNumber;
                numResults++;
                break;
            }
            // collision, keep moving
            slotIndex = (slotIndex + 1 ) & mask;
        }
    }

    eagleset_positiveunique64_map_destroy(eagleSet);

    *outNumResults = numResults;

    // No results? No reply!
    if ( numResults == 0 )
    {
        je_free(results);
        *outNumResults = 0;
        return NULL;
    }

    // Shrink our result map down to needed size
    results = je_realloc(results, sizeof(uint64_t) * numResults);

    return results;
}

void eagleset_positiveunique64_zero_if_not_present(uint64_t *sourceNumbers, size_t numSourceNumbers, const uint64_t *haystackNumbers, size_t numHaystackNumbers, size_t *outNumResults)
{
    size_t numResults = 0;

    bool hasZero = 0;

    hasZero = (numSourceNumbers == 0) | (numHaystackNumbers == 0);

    if ( hasZero )
    {
        *outNumResults = 0;
        return;
    }

    EagleSet_PositiveUnique64Map *eagleSet = eagleset_positiveunique64_map_create(haystackNumbers, numHaystackNumbers);


    uint64_t *numberBuckets = eagleSet->numberBuckets;

    size_t mask;
    size_t slotIndex;

    // Power of 2 mask, set all bits lower so we can wrap without mod %
    mask = eagleSet->numNumberBuckets - 1;

    for ( size_t i=0; i < numSourceNumbers; i++ )
    {
        uint64_t thisNumber = sourceNumbers[i];
        bool foundIt = false;

        if ( unlikely(thisNumber == 0 )) // skip 0
        {
            continue;
        }

        slotIndex = thisNumber & mask;

        // Check that bucket is filled, and progress until not filled or match
        while( numberBuckets[slotIndex] != 0  )
        {
            if ( numberBuckets[slotIndex] == thisNumber )
            {
                // Found our match
                foundIt = true;
                numResults++;
                break;
            }
            // collision, keep moving
            slotIndex = (slotIndex + 1 ) & mask;
        }

        if ( ! foundIt )
            sourceNumbers[i] = 0; // No match, zero the entry.

    }

    eagleset_positiveunique64_map_destroy(eagleSet);

    *outNumResults = numResults;

}

// In leftNumbers but not rightNumbers
uint64_t *eagleset_positiveunique64_difference_list(const uint64_t *leftNumbers, size_t numLeftNumbers, const uint64_t *rightNumbers, size_t numRightNumbers, size_t *outNumResults)
{
    size_t numResults = 0;
    uint64_t *results;

    // Setup search map for the right side
    EagleSet_PositiveUnique64Map *eagleSet = eagleset_positiveunique64_map_create(rightNumbers, numRightNumbers);


    // Max we can have is if all members of the left set retain
    results = je_malloc( sizeof(uint64_t) * numLeftNumbers );


    uint64_t *numberBuckets = eagleSet->numberBuckets;

    size_t mask;
    size_t slotIndex;

    // Power of 2 mask, set all bits lower so we can wrap without mod %
    mask = eagleSet->numNumberBuckets - 1;

    for ( size_t i=0; i < numLeftNumbers; i++ )
    {
        uint64_t thisNumber = leftNumbers[i];

        if ( thisNumber == 0 ) // skip 0
            continue;

        slotIndex = thisNumber & mask;

        // Check that bucket is empty
        do
        {
            if ( numberBuckets[slotIndex] == 0 )
            {
                // Failed to match number in left vs right, retain
                results[numResults] = thisNumber;
                numResults++;
                break;
            }
            else if (numberBuckets[slotIndex] == thisNumber)
                break; // Found our number

            // collision, keep moving
            slotIndex = (slotIndex + 1 ) & mask;
        } while( 1 );
    }

    eagleset_positiveunique64_map_destroy(eagleSet);


    // No results? No reply!
    if ( numResults == 0 )
    {
        je_free(results);
        *outNumResults = 0;
        return NULL;
    }

    // Shrink our result map down to needed size
    results = je_realloc(results, sizeof(uint64_t) * numResults);

    *outNumResults = numResults;

    return results;
}

// leftNumbers OR rightNumbers, exists in either
uint64_t *eagleset_positiveunique64_union_list(const uint64_t *leftNumbers, size_t numLeftNumbers, const uint64_t *rightNumbers, size_t numRightNumbers, size_t *outNumResults)
{
    size_t numResults = 0;
    uint64_t *results;

    if ( numLeftNumbers <= numRightNumbers )
    {
        if ( numLeftNumbers == 0 )
        {
            *outNumResults = 0;
            return NULL;
        }
    }
    else
    {
        /* if right is smaller, Swap left and right so our map is created on the smaller set */
        const uint64_t *tmpSwapNumbers;
        size_t tmpSwapNumNumbers;

        tmpSwapNumbers = leftNumbers;
        tmpSwapNumNumbers = numLeftNumbers;

        leftNumbers = rightNumbers;
        numLeftNumbers = numRightNumbers;

        rightNumbers = tmpSwapNumbers;
        numRightNumbers = tmpSwapNumNumbers;
    }

    EagleSet_PositiveUnique64Map *eagleSet = eagleset_positiveunique64_map_create(leftNumbers, numLeftNumbers);


    // Max we can have is the size of the smaller set, if all members intersect
    results = je_malloc( sizeof(uint64_t) * (numLeftNumbers + numRightNumbers) );

    uint64_t *curResult = &results[0];

    for ( size_t i=0; i < numLeftNumbers; i++ )
    {
        if ( unlikely(leftNumbers[i] == 0 ) )
            continue;
        *curResult = leftNumbers[i];
        curResult += 1;
    }

    numResults = curResult - results;

    uint64_t *numberBuckets = eagleSet->numberBuckets;

    size_t mask;
    size_t slotIndex;

    // Power of 2 mask, set all bits lower so we can wrap without mod %
    mask = eagleSet->numNumberBuckets - 1;

    for ( size_t i=0; i < numRightNumbers; i++ )
    {
        uint64_t thisNumber = rightNumbers[i];
        if ( unlikely(thisNumber == 0 )) // skip 0
            continue;

        slotIndex = thisNumber & mask;

        do
        {
            if ( numberBuckets[slotIndex] == 0 )
            {
                // No match in left, so append this number
                results[numResults] = thisNumber;
                numResults++;
                break;
            }
            else if (numberBuckets[slotIndex] == thisNumber)
                break; // Found duplicate number

            // collision, keep moving
            slotIndex = (slotIndex + 1 ) & mask;
        } while( 1 );
        // Check that bucket is filled, and progress until not filled or match
    }

    eagleset_positiveunique64_map_destroy(eagleSet);


    // No results? No reply!
    if ( numResults == 0 )
    {
        je_free(results);
        *outNumResults = 0;
        return NULL;
    }

    // Shrink our result map down to needed size
    results = je_realloc(results, sizeof(uint64_t) * numResults);

    *outNumResults = numResults;

    return results;
}

uint64_t *eagleset_make_unique(const uint64_t *numberList, size_t numNumbers, size_t *outNumResults)
{
    EagleSet_64Map *eagleSet;
    size_t numNumberBuckets;
    size_t sizeNeededNonPow2;

    if ( unlikely(numNumbers == 0 || numberList == NULL ) )
    {
        *outNumResults = 0;
        return NULL;
    }


    uint64_t *results;
    size_t    numResults = 0;

    results = je_malloc( sizeof(uint64_t) * numNumbers );

    // Set a higher capacity to lower miss rate. 2.5x might be excessive
    sizeNeededNonPow2 = numNumbers * EAGLESET_POSITIVE_UNIQUE_64_MAP_EXTRA_CAPACITY_MULTIPLIER;

    // Start at 16, and round up to the next higher power of 2 than #sizeNeededNonPow2
    numNumberBuckets = 16;
    while ( numNumberBuckets < sizeNeededNonPow2 )
        numNumberBuckets <<= 1;


    eagleSet = je_calloc(1,  sizeof(EagleSet_64Map) + sizeof(EagleSet_64Map_Item) * numNumberBuckets );

    eagleSet->numNumberBuckets = numNumberBuckets;

    EagleSet_64Map_Item *numberBuckets = eagleSet->numberBuckets;

    size_t mask;
    size_t slotIndex;

    // Power of 2 mask, set all bits lower so we can wrap without mod %
    mask = numNumberBuckets - 1;

    for( size_t i=0; i < numNumbers; i++ )
    {
        uint64_t thisNumber = numberList[i];

        slotIndex = thisNumber & mask;

        bool foundDup = false;
        uint64_t bucketValue;

        // Make sure our slot index is empty
        while( !foundDup && numberBuckets[slotIndex].isSet == true  )
        {
            bucketValue = numberBuckets[slotIndex].number;

            foundDup = (bucketValue == thisNumber);

            slotIndex = (slotIndex + 1 ) & mask;
        }

        if ( ! foundDup )
        {
            numberBuckets[slotIndex] = (EagleSet_64Map_Item) { .isSet=true, .number=thisNumber };
            results[numResults++] = thisNumber;
        }
    }

    je_free(eagleSet);

    *outNumResults = numResults;

    if ( unlikely(numResults == 0 ) )
    {
        je_free(results);
        return NULL;
    }

    results = je_realloc(results, numResults * sizeof(uint64_t));

    return results;
}

bool eagleset_positiveunique64_map_contains(EagleSet_PositiveUnique64Map *eagleSet, uint64_t tryNumber)
{
    if ( tryNumber == 0 ) // skip 0
        return false;

    uint64_t *numberBuckets = eagleSet->numberBuckets;

    size_t mask;
    size_t slotIndex;

    // Power of 2 mask, set all bits lower so we can wrap without mod %
    mask = eagleSet->numNumberBuckets - 1;

    slotIndex = tryNumber & mask;

    // Check that bucket is empty
    do
    {
        //__builtin_prefetch( & numberBuckets[(slotIndex + 1) & mask], 0, 3);

        if ( numberBuckets[slotIndex] == 0 )
        {
            // No number at slot, miss.
            return false;
        }
        else if (numberBuckets[slotIndex] == tryNumber)
        {
            return true; // Found our number
        }

        // collision, keep moving
        slotIndex = (slotIndex + 1 ) & mask;

    } while( 1 );

    // unreachable
    return false;

}

#define LARGE_PRIME 1099511628211ULL
#define _eagle_addldatamap_hash_key(_sourceKey) ( (_sourceKey) * LARGE_PRIME )

EagleSet_PositiveUnique64_AddlDataMap *eagleset_positiveunique64_addldata_map_create(const uint64_t *numberList, size_t numNumbers, const uint64_t *addlDataList)
{
    EagleSet_PositiveUnique64_AddlDataMap *eagleSet;
    size_t numNumberBuckets;
    size_t sizeNeededNonPow2;

    // Set a higher capacity to lower miss rate. 2.5x might be excessive
    //sizeNeededNonPow2 = numNumbers * EAGLESET_POSITIVE_UNIQUE_64_MAP_EXTRA_CAPACITY_MULTIPLIER;
    sizeNeededNonPow2 = numNumbers * 1.75;

    // Start at 16, and round up to the next higher power of 2 than #sizeNeededNonPow2
    numNumberBuckets = 16;
    while ( numNumberBuckets < sizeNeededNonPow2 )
        numNumberBuckets <<= 1;


    eagleSet = je_calloc(1,  sizeof(EagleSet_PositiveUnique64Map) + sizeof(EagleSet_PositiveUnique64_AddlDataMap_Bucket) * numNumberBuckets );

    eagleSet->numNumberBuckets = numNumberBuckets;

    EagleSet_PositiveUnique64_AddlDataMap_Bucket *numberBuckets = eagleSet->numberBuckets;

    size_t mask;
    size_t slotIndex;

    // Power of 2 mask, set all bits lower so we can wrap without mod %
    mask = numNumberBuckets - 1;

    for( size_t i=0; i < numNumbers; i++ )
    {
        uint64_t thisNumber = numberList[i];

        if ( unlikely(thisNumber == 0 )) // skip 0
            continue;

        uint64_t thisAddlData = addlDataList[i];

        slotIndex = _eagle_addldatamap_hash_key(thisNumber) & mask;

        // Make sure our slot index is empty
        while( numberBuckets[slotIndex].number != 0  )
            slotIndex = (slotIndex + 1 ) & mask;

        numberBuckets[slotIndex] = (EagleSet_PositiveUnique64_AddlDataMap_Bucket) { .number = thisNumber, .addlData=thisAddlData };
    }

    return eagleSet;
}
void eagleset_positiveunique64_addldata_map_destroy(EagleSet_PositiveUnique64_AddlDataMap *eagleSet)
{
    je_free(eagleSet);
}

uint64_t * eagleset_positiveunique64_addldata_map_get_addl_data_by_numbers(EagleSet_PositiveUnique64_AddlDataMap *eagleSet, uint64_t *numbers, size_t numNumbers)
{
    if ( unlikely(numNumbers == 0 ) )
        return NULL;

    uint64_t *results;

    results = je_malloc( sizeof(uint64_t) * numNumbers);

    EagleSet_PositiveUnique64_AddlDataMap_Bucket *numberBuckets = eagleSet->numberBuckets;

    size_t mask;
    size_t slotIndex;

    // Power of 2 mask, set all bits lower so we can wrap without mod %
    mask = eagleSet->numNumberBuckets - 1;

    for ( size_t i=0; i < numNumbers; i++ )
    {
        uint64_t tryNumber;

        tryNumber = numbers[i];

        if ( unlikely(tryNumber == 0 ) )
        {
            results[i] = EAGLESET_NO_RESULT_SENTINAL;
            continue;
        }

        slotIndex = _eagle_addldatamap_hash_key(tryNumber) & mask;

        // Check that bucket is empty
        EagleSet_PositiveUnique64_AddlDataMap_Bucket bucket;
        do
        {

            bucket = numberBuckets[slotIndex];

            if (likely(bucket.number == tryNumber))
            {
                results[i] = bucket.addlData;
                break;
            }
            else if ( bucket.number == 0 )
            {
                // No number at slot, miss.
                results[i] = EAGLESET_NO_RESULT_SENTINAL;
                break;
            }

            // collision, keep moving
            slotIndex = (slotIndex + 1 ) & mask;

        } while( 1 );
    }

    return results;

}

uint64_t eagleset_positiveunique64_addldata_map_get_addl_data_for_number(EagleSet_PositiveUnique64_AddlDataMap *eagleSet, uint64_t number)
{
    if ( unlikely(number == 0 ) )
        return EAGLESET_NO_RESULT_SENTINAL;

    uint64_t result;

    EagleSet_PositiveUnique64_AddlDataMap_Bucket *numberBuckets = eagleSet->numberBuckets;

    size_t mask;
    size_t slotIndex;

    // Power of 2 mask, set all bits lower so we can wrap without mod %
    mask = eagleSet->numNumberBuckets - 1;

    slotIndex = _eagle_addldatamap_hash_key(number) & mask;

    // Check that bucket is empty

    EagleSet_PositiveUnique64_AddlDataMap_Bucket bucket;
    do
    {

        bucket = numberBuckets[slotIndex];

        if ( likely( bucket.number == number ) )
        {
            return bucket.addlData;
        }
        else if ( bucket.number == 0 )
        {
            return EAGLESET_NO_RESULT_SENTINAL;
        }

        // collision, keep moving
        slotIndex = (slotIndex + 1 ) & mask;

    } while( 1 );

    // Unreachable
    return EAGLESET_NO_RESULT_SENTINAL;

}

void eagleset_positiveunique64_addldata_map_get_addl_data_by_numbers_into(EagleSet_PositiveUnique64_AddlDataMap *eagleSet, uint64_t *numbers, size_t numNumbers, uint64_t *results)
{
    if ( unlikely(numNumbers == 0 ) )
        return;

    EagleSet_PositiveUnique64_AddlDataMap_Bucket *numberBuckets = eagleSet->numberBuckets;

    size_t mask;
    size_t slotIndex;

    // Power of 2 mask, set all bits lower so we can wrap without mod %
    mask = eagleSet->numNumberBuckets - 1;

    for ( size_t i=0; i < numNumbers; i++ )
    {
        uint64_t tryNumber;

        tryNumber = numbers[i];

        if ( unlikely(tryNumber == 0 ) )
        {
            results[i] = EAGLESET_NO_RESULT_SENTINAL;
            continue;
        }

        slotIndex = _eagle_addldatamap_hash_key(tryNumber) & mask;

        // Check that bucket is empty
        EagleSet_PositiveUnique64_AddlDataMap_Bucket bucket;
        do
        {

            bucket = numberBuckets[slotIndex];

            if (likely(bucket.number == tryNumber))
            {
                results[i] = bucket.addlData;
                break;
            }
            else if ( bucket.number == 0 )
            {
                // No number at slot, miss.
                results[i] = EAGLESET_NO_RESULT_SENTINAL;
                break;
            }

            // collision, keep moving
            slotIndex = (slotIndex + 1 ) & mask;

        } while( 1 );
    }

}

EagleSet_PositiveUnique64_AddlDataMap *eagleset_positiveunique64_addldata_map_create_empty(size_t numNumbers)
{
    EagleSet_PositiveUnique64_AddlDataMap *eagleSet;
    size_t numNumberBuckets;
    size_t sizeNeededNonPow2;

    // Set a higher capacity to lower miss rate. 2.5x might be excessive
    //sizeNeededNonPow2 = numNumbers * EAGLESET_POSITIVE_UNIQUE_64_MAP_EXTRA_CAPACITY_MULTIPLIER;
    sizeNeededNonPow2 = numNumbers * 1.75;

    // Start at 16, and round up to the next higher power of 2 than #sizeNeededNonPow2
    numNumberBuckets = 16;
    while ( numNumberBuckets < sizeNeededNonPow2 )
        numNumberBuckets <<= 1;


    eagleSet = je_calloc(1,  sizeof(EagleSet_PositiveUnique64Map) + sizeof(EagleSet_PositiveUnique64_AddlDataMap_Bucket) * numNumberBuckets );

    eagleSet->numNumberBuckets = numNumberBuckets;

    return eagleSet;
}

void eagleset_positiveunique64_addldata_map_insert(EagleSet_PositiveUnique64_AddlDataMap *eagleSet, uint64_t numberToInsert, uint64_t addlDataToInsert)
{
    size_t mask;
    size_t slotIndex;

    EagleSet_PositiveUnique64_AddlDataMap_Bucket *numberBuckets;

    numberBuckets = eagleSet->numberBuckets;

    mask = eagleSet->numNumberBuckets - 1;

    slotIndex = _eagle_addldatamap_hash_key(numberToInsert) & mask;

    // Make sure our slot index is empty
    while( numberBuckets[slotIndex].number != 0  )
    {
        slotIndex = (slotIndex + 1 ) & mask;
    }

    numberBuckets[slotIndex] = (EagleSet_PositiveUnique64_AddlDataMap_Bucket) { .number = numberToInsert, .addlData= addlDataToInsert};

}

bool eagleset_positiveunique64_addldata_map_insert_unique(EagleSet_PositiveUnique64_AddlDataMap *eagleSet, uint64_t numberToInsert, uint64_t addlDataToInsert)
{
    size_t mask;
    size_t slotIndex;

    EagleSet_PositiveUnique64_AddlDataMap_Bucket *numberBuckets;

    numberBuckets = eagleSet->numberBuckets;

    mask = eagleSet->numNumberBuckets - 1;

    slotIndex = _eagle_addldatamap_hash_key(numberToInsert) & mask;

    uint64_t numberAtBucket;

    char isDuplicate = 0;


    // Make sure our slot index is empty
    while( ( numberAtBucket = numberBuckets[slotIndex].number) != 0  )
    {
        isDuplicate |= !!( numberAtBucket == numberToInsert );
        slotIndex = (slotIndex + 1 ) & mask;
    }

    if ( unlikely(isDuplicate ) )
        return false;

    numberBuckets[slotIndex] = (EagleSet_PositiveUnique64_AddlDataMap_Bucket) { .number = numberToInsert, .addlData= addlDataToInsert};

    return true;

}

// vim: set ts=4 st=4 sw=4 expandtab :
