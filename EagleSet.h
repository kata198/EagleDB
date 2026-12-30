/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleSet.h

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
#ifndef _EAGLE_SET_H
#define _EAGLE_SET_H

#include <stdint.h>
#include <stdlib.h>


/* EagleSet_PositiveUnique64Map - Supports sets for unique lists of 64-bit sizd numbers > 0.
 *
 *      Can be slowed down slightly to be re-implemented as numbers >= 0 without much work.
 */
typedef struct EagleSet_PositiveUnique64Map {

    size_t numNumberBuckets;
    uint64_t numberBuckets[];

} EagleSet_PositiveUnique64Map;

#define EAGLESET_POSITIVE_UNIQUE_64_MAP_EXTRA_CAPACITY_MULTIPLIER  2.5

EagleSet_PositiveUnique64Map *eagleset_positiveunique64_map_create(const uint64_t *numberList, size_t numNumbers);

void eagleset_positiveunique64_map_destroy(EagleSet_PositiveUnique64Map *eagleSet);


// leftNumbers AND rightNumbers, exists in both
uint64_t *eagleset_positiveunique64_intersect_list(const uint64_t *leftNumbers, size_t numLeftNumbers, const uint64_t *rightNumbers, size_t numRightNumbers, size_t *outNumResults);

// sourceNumbers IN haystackNumbers, returns sourceNumbers in order that are present in haystack numbers
uint64_t *eagleset_positiveunique64_ensure_present(const uint64_t *sourceNumbers, size_t numSourceNumbers, const uint64_t *haystackNumbers, size_t numHaystackNumbers, size_t *outNumResults);

// In leftNumbers but not rightNumbers
uint64_t *eagleset_positiveunique64_difference_list(const uint64_t *leftNumbers, size_t numLeftNumbers, const uint64_t *rightNumbers, size_t numRightNumbers, size_t *outNumResults);

// leftNumbers OR rightNumbers, exists in either
uint64_t *eagleset_positiveunique64_union_list(const uint64_t *leftNumbers, size_t numLeftNumbers, const uint64_t *rightNumbers, size_t numRightNumbers, size_t *outNumResults);

typedef struct {
    bool isSet;
    uint64_t number;

} EagleSet_64Map_Item;

typedef struct {

    size_t numNumberBuckets;
    EagleSet_64Map_Item numberBuckets[];

} EagleSet_64Map;

uint64_t *eagleset_make_unique(const uint64_t *numberList, size_t numNumbers, size_t *outNumResults);

bool eagleset_positiveunique64_map_contains(EagleSet_PositiveUnique64Map *eagleSet, uint64_t tryNumber);

void eagleset_positiveunique64_zero_if_not_present(uint64_t *sourceNumbers, size_t numSourceNumbers, const uint64_t *haystackNumbers, size_t numHaystackNumbers, size_t *outNumResults);

#define EAGLESET_NO_RESULT_SENTINAL (UINT64_MAX - 1)

typedef struct {

    uint64_t number;
    uint64_t addlData;

} EagleSet_PositiveUnique64_AddlDataMap_Bucket;

typedef struct EagleSet_PositiveUnique64_AddlDataMap {

    size_t numNumberBuckets;

    EagleSet_PositiveUnique64_AddlDataMap_Bucket numberBuckets[];

} EagleSet_PositiveUnique64_AddlDataMap;

EagleSet_PositiveUnique64_AddlDataMap *eagleset_positiveunique64_addldata_map_create(const uint64_t *numberList, size_t numNumbers, const uint64_t *addlDataList);
EagleSet_PositiveUnique64_AddlDataMap *eagleset_positiveunique64_addldata_map_create_empty(size_t numNumbers);

void eagleset_positiveunique64_addldata_map_destroy(EagleSet_PositiveUnique64_AddlDataMap *eagleSet);

// generally for use with create_empty
void eagleset_positiveunique64_addldata_map_insert(EagleSet_PositiveUnique64_AddlDataMap *eagleSet, uint64_t numberToInsert, uint64_t addlDataToInsert);
bool eagleset_positiveunique64_addldata_map_insert_unique(EagleSet_PositiveUnique64_AddlDataMap *eagleSet, uint64_t numberToInsert, uint64_t addlDataToInsert);

uint64_t eagleset_positiveunique64_addldata_map_get_addl_data_for_number(EagleSet_PositiveUnique64_AddlDataMap *eagleSet, uint64_t number);
uint64_t * eagleset_positiveunique64_addldata_map_get_addl_data_by_numbers(EagleSet_PositiveUnique64_AddlDataMap *eagleSet, uint64_t *numbers, size_t numNumbers);
void eagleset_positiveunique64_addldata_map_get_addl_data_by_numbers_into(EagleSet_PositiveUnique64_AddlDataMap *eagleSet, uint64_t *numbers, size_t numNumbers, uint64_t *results);

#endif

// vim: set ts=4 st=4 sw=4 expandtab :
