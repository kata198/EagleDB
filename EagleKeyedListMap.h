/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleKeyedListMap.h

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
#ifndef _EAGLE_KEYED_LIST_MAP_H
#define _EAGLE_KEYED_LIST_MAP_H

#include <stdint.h>
#include <stdlib.h>

#include "EagleTypes.h"

#include "EagleDynamicBuffer.h"

struct EagleKeyedListMap_Node;

typedef struct __attribute__((packed)) EagleKeyedListMap_Node
{
    uint64_t key;

    struct EagleKeyedListMap_Node *next;

    uint32_t dataIdx;

} EagleKeyedListMap_Node;

typedef struct EagleKeyedListMap_Data
{
    uint64_t_list values;
    size_t        maxValues;

} EagleKeyedListMap_Data;

typedef struct EagleKeyedListMap
{
    size_t numBuckets;

    EagleKeyedListMap_Node **allPopulatedBuckets;
    size_t                  numPopulatedBuckets;
    size_t                  maxPopulatedBuckets;

    EagleDynamicBuffer      *dynamicBuffer;

    size_t                  defaultListSize;

    EagleKeyedListMap_Data  *allData;

    EagleKeyedListMap_Node buckets[];

} EagleKeyedListMap;

EagleKeyedListMap * eagle_keyedlistmap_create( size_t desiredBuckets, size_t defaultListSize, size_t numExpectedUniqueKeys );

void                eagle_keyedlistmap_destroy( EagleKeyedListMap *keyedListMap);

void                eagle_keyedlistmap_insert( EagleKeyedListMap *keyedListMap, uint64_t addToKey, uint64_t value );
void                eagle_keyedlistmap_insert_values( EagleKeyedListMap *keyedListMap, uint64_t addToKey, uint64_t_list valuesToAdd );

uint64_t_list       eagle_keyedlistmap_get_values_by_key( EagleKeyedListMap *keyedListMap, uint64_t findKey );

EagleKeyedListMap_Node **eagle_keyedlistmap_get_all_nodes( EagleKeyedListMap *keyedListMap, size_t *outNumNodes );

#endif

// vim: set ts=4 st=4 sw=4 expandtab :
