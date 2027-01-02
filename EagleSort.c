/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleSort.c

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

#include "EagleTypes.h"

#include "EagleQueryComponent.h"
#include "EagleSort.h"

#include "HashMap.h"

EagleSortBy_Field   eagle_sort_by_field_create_from_hashed_field( EagleQueryComponent_Field_Hashed fieldComponentHashed, EagleQueryComponent_AggregateType aggregateType, bool sortDescending)
{
    EagleSortBy_Field sortByField;

    sortByField.sortDescending = sortDescending;

    sortByField.fieldComponentHashed = fieldComponentHashed;
    sortByField.aggregateType        = aggregateType;

    return sortByField;
}

EagleSortBy_Field_List    eagle_sort_by_field_list_create( size_t numFields, EagleSortBy_Field *fields )
{
    EagleSortBy_Field_List sortByList;

    sortByList.numFields = numFields;
    sortByList.fields = fields;

    return sortByList;
}


/* Looking for sort functions? The old qsort versions have been removed, check out PincerSort.{c,h} ! */
