/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleSort.h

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

    EagleSort - Contain the data types and related methods to describing a SORT (ORDER BY) operation

**********************************************************************************/
#ifndef _EAGLE_SORT_H
#define _EAGLE_SORT_H

#include "EagleTypes.h"

#include "EagleQueryComponent.h"

#include "EagleSchema.h"

typedef struct
{
    EagleQueryComponent_Field_Hashed fieldComponentHashed;
    EagleQueryComponent_AggregateType aggregateType;

    bool sortDescending;

} EagleSortBy_Field;

typedef struct
{
    EagleSortBy_Field *fields;

    size_t numFields; // Keep at 64-bit for alignment reasons

} EagleSortBy_Field_List;


EagleSortBy_Field   eagle_sort_by_field_create_from_hashed_field( EagleQueryComponent_Field_Hashed fieldComponent, EagleQueryComponent_AggregateType aggregateType, bool sortDescending);

EagleSortBy_Field_List    eagle_sort_by_field_list_create( size_t numFields, EagleSortBy_Field *fields );


/* Looking for sort functions? The old qsort versions have been removed, check out PincerSort.{c,h} ! */

#endif
