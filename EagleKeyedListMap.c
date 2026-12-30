/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleKeyedListMap.c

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

    EagleKeyedListMap - Implementation of an O(1) map of uint64_t -> uint64_t[]

        So any key contains a list of values, which can be appended.

        Very easy and useful when you need a quick one-to-many representation,

        HOWEVER, it is random-access and NOT out-of-order compatabile, unlike the other
         models.

        If only it wasn't so easy and powerful to use, it wouldn't be so tempting...
            but stick to one of the HashMap impls or even better sequential flat lists
            which are OOE compatible and cache friendly.

        TODO: Refactor the one user we have left to use a double array [][] so everything
                becomes fast and eagle. It's the table dependency tracking in EagleFilterJoin

**********************************************************************************/


#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

#include "eagle_opt.h"

#include "jemalloc_or_slow.h"

#include "EagleKeyedListMap.h"

#include "EagleDynamicBuffer.h"

#define DEFAULT_DESIRED_TO_MAX_POPULATED_BUCKETS_RATIO .5
#define DEFAULT_LIST_SIZE              4

//#define CHECK_HASH_COLLISIONS 1

EagleKeyedListMap * eagle_keyedlistmap_create( size_t desiredBuckets, size_t defaultListSize, size_t numExpectedUniqueKeys )
{
    EagleKeyedListMap *ret;

    size_t pow2Size = 16;

    while ( pow2Size < desiredBuckets )
        pow2Size <<= 1;

    size_t baseMapSize;

    baseMapSize = sizeof( EagleKeyedListMap ) + sizeof(EagleKeyedListMap_Node) * pow2Size;

    char *memoryBlock;

    memoryBlock = je_calloc(1, baseMapSize );

    ret = (EagleKeyedListMap *)memoryBlock;

    size_t maxPopulatedBuckets = numExpectedUniqueKeys;

    ret->allPopulatedBuckets = je_malloc( sizeof( EagleKeyedListMap_Node *) * maxPopulatedBuckets );

    ret->numPopulatedBuckets = 0;
    ret->maxPopulatedBuckets = maxPopulatedBuckets;

    ret->allData  = je_malloc( sizeof(EagleKeyedListMap_Data) * maxPopulatedBuckets );

    ret->defaultListSize = defaultListSize;

    ret->numBuckets = pow2Size;

    return ret;

}

void                eagle_keyedlistmap_destroy( EagleKeyedListMap *keyedListMap)
{

    size_t numPopulatedBuckets;

    EagleKeyedListMap_Node **allPopulatedBuckets;
    EagleKeyedListMap_Data *allData;

    numPopulatedBuckets = keyedListMap->numPopulatedBuckets;

    allPopulatedBuckets = keyedListMap->allPopulatedBuckets;
    allData = keyedListMap->allData;

    for ( size_t i=0; i < numPopulatedBuckets; i++ )
    {
        EagleKeyedListMap_Node *populatedNode;
        uint32_t dataIdx;

        populatedNode = allPopulatedBuckets[i];


        dataIdx = populatedNode->dataIdx;

        uint64_t_list_free( allData[ dataIdx ].values );
    }


    je_free( allPopulatedBuckets );
    je_free( allData );
    je_free( keyedListMap );
}

#define LARGE_PRIME 1099511628211ULL
#define SMALL_PRIME 1292009ULL

// just a two-step. that's all I know. Just step and slide. ;)
// okay, now let's add a third step. Kriss-Kross!
// Let me see you add a fourth!

#if 0
#include "HashMap.h"

uint64_t _eagle_keyedlistmap_hash_key(uint64_t sourceKey)
{
    return fnv1a_64( (char*) & sourceKey, sizeof(uint64_t));
}
#else


#if 0
// ok, I've tested and somehow this has 0 collisions in my testing, so whatever it's the simple hash algorithm to be used here!
uint64_t _eagle_keyedlistmap_hash_key(uint64_t sourceKey)
{
    //sourceKey *= SMALL_PRIME;
    //sourceKey ^= ( sourceKey >> 17 );

    sourceKey *= LARGE_PRIME;
    return sourceKey;
}
#endif

// NOTE: All the other hashes make it slower, probably because it becomes even less predictable... this seems to be a good compromise, and actually provides
//          less collisions for sequential data than something like FNV
#define _eagle_keyedlistmap_hash_key(_sourceKey) ( (_sourceKey) * LARGE_PRIME )

#endif

// 0 is not a valid key, so use this function to fix that without the overhead of a sentinal

#define _eagle_keyedlistmap_sanitize_key(_sourceKey) ( (_sourceKey) + 1 )

void _populate_keyedlistmap_node( EagleKeyedListMap *keyedListMap, EagleKeyedListMap_Node *matchedNodePtr, uint64_t newKey, uint64_t newValue, uint64_t defaultListSize)
{
    uint64_t_list matchedValues;


    //U64_LIST_ALL( matchedValues ) = eagle_dynamic_buffer_alloc( dynamicBuffer, sizeof(uint64_t) * defaultListSize );
    U64_LIST_ALL( matchedValues ) = je_malloc( sizeof(uint64_t) * defaultListSize );

    U64_LIST_SIZE(matchedValues) = 1;

    U64_LIST_ITEM(matchedValues, 0 ) = newValue;

    size_t dataIdx;

    dataIdx = keyedListMap->numPopulatedBuckets;

    matchedNodePtr->dataIdx = dataIdx;
    matchedNodePtr->key = newKey;

    EagleKeyedListMap_Data *dataObj;

    dataObj = & keyedListMap->allData[ dataIdx ];

    dataObj->values = matchedValues;
    dataObj->maxValues = defaultListSize;

}

void _add_keyedlistmap_node_to_populated( EagleKeyedListMap *keyedListMap, EagleKeyedListMap_Node *nodeNowPopulated )
{
    size_t curNumPopulatedBuckets;

    curNumPopulatedBuckets = keyedListMap->numPopulatedBuckets;

    if ( unlikely( curNumPopulatedBuckets + 1 >= keyedListMap->maxPopulatedBuckets ) ) // TODO: >= so we expand early, really need to move expansion before dataObj access
    {
        size_t newMaxPopulatedBuckets;

        newMaxPopulatedBuckets = keyedListMap->maxPopulatedBuckets << 1;

        keyedListMap->allPopulatedBuckets = je_realloc( keyedListMap->allPopulatedBuckets, sizeof(EagleKeyedListMap_Node *) * newMaxPopulatedBuckets );

        keyedListMap->allData = je_realloc( keyedListMap->allData, sizeof(EagleKeyedListMap_Data) * newMaxPopulatedBuckets );

        keyedListMap->maxPopulatedBuckets = newMaxPopulatedBuckets;
    }

    keyedListMap->allPopulatedBuckets[ curNumPopulatedBuckets ] = nodeNowPopulated;

    keyedListMap->numPopulatedBuckets += 1;

}


void _append_keyedlistmap_node( EagleKeyedListMap *keyedListMap, EagleKeyedListMap_Node *matchedNodePtr, uint64_t valueToAdd )
{

    size_t dataIdx;

    dataIdx = matchedNodePtr->dataIdx;

    EagleKeyedListMap_Data *dataPtr;

    dataPtr = & keyedListMap->allData[dataIdx];

    size_t numCurrentValues;

    numCurrentValues = U64_LIST_SIZE ( dataPtr->values );

    size_t oldMaxValues;

    oldMaxValues = dataPtr->maxValues;

    if ( unlikely(numCurrentValues + 1 > oldMaxValues ) )
    {
        // expand the values

        size_t newMaxValues;

        newMaxValues = oldMaxValues << 2; // We need a big enough increment so we don't waste memory expanding, since we free nothing until the end, but want to keep some locality and prevent page issues

        uint64_t_list newMatchedValues;

//        U64_LIST_ALL( newMatchedValues ) = eagle_dynamic_buffer_alloc( dynamicBuffer, sizeof(uint64_t) * newMaxValues );

//        memcpy( U64_LIST_ALL( newMatchedValues ), U64_LIST_ALL( matchedNode.values), sizeof(uint64_t) * numCurrentValues );

        U64_LIST_ALL(dataPtr->values) = je_realloc( U64_LIST_ALL(dataPtr->values) , sizeof(uint64_t) * newMaxValues );

//        U64_LIST_ALL(matchedNodePtr->values) = U64_LIST_ALL(newMatchedValues);

        dataPtr->maxValues = newMaxValues;


    }

    U64_LIST_ITEM( dataPtr->values, numCurrentValues ) = valueToAdd;

    U64_LIST_SIZE( dataPtr->values ) += 1;


}


void                eagle_keyedlistmap_insert( EagleKeyedListMap *keyedListMap, uint64_t addToKey, uint64_t valueToAdd )
{

    addToKey = _eagle_keyedlistmap_sanitize_key(addToKey );

    EagleKeyedListMap_Node *buckets;
    size_t numBuckets;

    numBuckets = keyedListMap->numBuckets;
    buckets = keyedListMap->buckets;

    size_t mask;
    size_t slotIndex;

    uint64_t hashedKey;

    hashedKey = _eagle_keyedlistmap_hash_key( addToKey );

    // Power of 2 mask, set all bits lower so we can wrap without mod %
    mask = numBuckets - 1;


    slotIndex = hashedKey & mask;

    EagleKeyedListMap_Node *matchedNodePtr;

    matchedNodePtr = & keyedListMap->buckets[slotIndex];

    if ( matchedNodePtr->key == 0 )
    {
        // creating new node at head
        _populate_keyedlistmap_node( keyedListMap, matchedNodePtr, addToKey, valueToAdd, keyedListMap->defaultListSize );
        _add_keyedlistmap_node_to_populated( keyedListMap, matchedNodePtr );

        return;

    }
    else
    {
        while ( matchedNodePtr->key != addToKey )
        {
            if ( matchedNodePtr->next != NULL )
            {
                matchedNodePtr = matchedNodePtr->next;
            }
            else
            {
                EagleKeyedListMap_Node *newNode;

                //newNode = eagle_dynamic_buffer_alloc( keyedListMap->dynamicBuffer, sizeof(EagleKeyedListMap_Node) );
                newNode = je_malloc( sizeof(EagleKeyedListMap_Node) );

//                memset(newNode, 0x0, sizeof(EagleKeyedListMap_Node) );

                newNode->next = NULL;

                matchedNodePtr->next = newNode;

                matchedNodePtr = newNode;
                _populate_keyedlistmap_node( keyedListMap, matchedNodePtr, addToKey, valueToAdd, keyedListMap->defaultListSize );
                _add_keyedlistmap_node_to_populated( keyedListMap, matchedNodePtr );

                return;

            }

        }

        // appending to existing node
        _append_keyedlistmap_node(keyedListMap, matchedNodePtr, valueToAdd );

    }

}

void                eagle_keyedlistmap_insert_values( EagleKeyedListMap *keyedListMap, uint64_t addToKey, uint64_t_list valuesToAdd )
{
    addToKey = _eagle_keyedlistmap_sanitize_key(addToKey );

    EagleKeyedListMap_Node *buckets;
    size_t numBuckets;

    numBuckets = keyedListMap->numBuckets;
    buckets = keyedListMap->buckets;

    size_t mask;
    size_t slotIndex;

    uint64_t hashedKey;

    hashedKey = _eagle_keyedlistmap_hash_key( addToKey );

    // Power of 2 mask, set all bits lower so we can wrap without mod %
    mask = numBuckets - 1;


    slotIndex = hashedKey & mask;

    #ifdef CHECK_HASH_COLLISIONS
      fprintf(stderr, "Picked slot index %d\n", slotIndex );
    #endif

    EagleKeyedListMap_Node *matchedNodePtr;

    matchedNodePtr = & keyedListMap->buckets[slotIndex];

    size_t   numValuesToAdd;
    uint64_t valueToAdd; // Grab the first item to create the node if needbe

    numValuesToAdd = U64_LIST_SIZE( valuesToAdd );

    if ( unlikely(numValuesToAdd == 0 ) )
        return;

    valueToAdd = U64_LIST_ITEM( valuesToAdd, 0 );

    if ( matchedNodePtr->key == 0 )
    {
        // creating new node at head
        _populate_keyedlistmap_node( keyedListMap, matchedNodePtr, addToKey, valueToAdd, keyedListMap->defaultListSize );
        _add_keyedlistmap_node_to_populated( keyedListMap, matchedNodePtr );

        // TODO: Expand early so we aren't checking every step
        for ( size_t i=1; i < numValuesToAdd; i++ )
        {
            valueToAdd = U64_LIST_ITEM( valuesToAdd, i );
            _append_keyedlistmap_node(keyedListMap, matchedNodePtr, valueToAdd );
        }

        return;

    }
    else
    {
        #ifdef CHECK_HASH_COLLISIONS
        int loopsRan = 0;
        #endif
        while ( matchedNodePtr->key != addToKey )
        {
            #ifdef CHECK_HASH_COLLISIONS
            loopsRan++;

            fprintf(stderr, "On loop %d collisions, num buckets is %lu\n", loopsRan, keyedListMap->numBuckets);

            if ( loopsRan > 30 )
            {
                fprintf(stderr, "Here.\n");
            }
            #endif

            if ( matchedNodePtr->next != NULL )
            {
                matchedNodePtr = matchedNodePtr->next;
            }
            else
            {
                EagleKeyedListMap_Node *newNode;

                //newNode = eagle_dynamic_buffer_alloc( keyedListMap->dynamicBuffer, sizeof(EagleKeyedListMap_Node) );
                newNode = je_malloc( sizeof(EagleKeyedListMap_Node) );

//                memset(newNode, 0x0, sizeof(EagleKeyedListMap_Node) );

                newNode->next = NULL;

                matchedNodePtr->next = newNode;

                matchedNodePtr = newNode;
                _populate_keyedlistmap_node( keyedListMap, matchedNodePtr, addToKey, valueToAdd, keyedListMap->defaultListSize );
                _add_keyedlistmap_node_to_populated( keyedListMap, matchedNodePtr );

                for ( size_t i=1; i < numValuesToAdd; i++ )
                {
                    valueToAdd = U64_LIST_ITEM( valuesToAdd, i );
                    _append_keyedlistmap_node(keyedListMap, matchedNodePtr, valueToAdd );
                }

                return;

            }

        }

        // appending to existing node
        _append_keyedlistmap_node(keyedListMap, matchedNodePtr, valueToAdd );
        for ( size_t i=1; i < numValuesToAdd; i++ )
        {
            valueToAdd = U64_LIST_ITEM( valuesToAdd, i );
            _append_keyedlistmap_node(keyedListMap, matchedNodePtr, valueToAdd );
        }

    }

}

uint64_t_list       eagle_keyedlistmap_get_values_by_key( EagleKeyedListMap *keyedListMap, uint64_t findKey )
{

    findKey = _eagle_keyedlistmap_sanitize_key(findKey);

    EagleKeyedListMap_Node *buckets;
    size_t numBuckets;

    numBuckets = keyedListMap->numBuckets;
    buckets = keyedListMap->buckets;

    size_t mask;
    size_t slotIndex;

    uint64_t hashedKey;

    hashedKey = _eagle_keyedlistmap_hash_key( findKey );

    // Power of 2 mask, set all bits lower so we can wrap without mod %
    mask = numBuckets - 1;


    slotIndex = hashedKey & mask;

    EagleKeyedListMap_Node *matchedNodePtr;

    matchedNodePtr = & buckets[slotIndex];

    while ( matchedNodePtr->key != findKey )
    {
        if ( matchedNodePtr->next != NULL )
        {
            matchedNodePtr = matchedNodePtr->next;
        }
        else
        {
            return U64_LIST_NULL;
        }

    }

    return keyedListMap->allData[ matchedNodePtr->dataIdx ].values;

}

EagleKeyedListMap_Node **eagle_keyedlistmap_get_all_nodes( EagleKeyedListMap *keyedListMap, size_t *outNumNodes )
{
    *outNumNodes = keyedListMap->numPopulatedBuckets;

    return keyedListMap->allPopulatedBuckets;
}

