/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleFilter.h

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

    EagleFilter - Definition of Filter types. An EagleFilter is any part of a WHERE,

                    it covers the merge types, groups, and comparisons therein

**********************************************************************************/

#ifndef _EAGLE_FILTER_H
#define _EAGLE_FILTER_H

#include "EagleTypes.h"
#include "EagleQueryComponent.h"

typedef enum
{
    EAGLEFILTER_COMPARISON_OPERATION_EQUALS =     1,
    EAGLEFILTER_COMPARISON_OPERATION_NOTEQUALS =  2,
    EAGLEFILTER_COMPARISON_OPERATION_LT =         3,
    EAGLEFILTER_COMPARISON_OPERATION_LTE =        4,
    EAGLEFILTER_COMPARISON_OPERATION_GT =         5,
    EAGLEFILTER_COMPARISON_OPERATION_GTE =        6,
    EAGLEFILTER_COMPARISON_OPERATION_LIKE =       7,
    EAGLEFILTER_COMPARISON_OPERATION_NOTLIKE =    8,
    EAGLEFILTER_COMPARISON_OPERATION_IN      =    9,
    EAGLEFILTER_COMPARISON_OPERATION_NOTIN   =   10,
    EAGLEFILTER_COMPARISON_OPERATION_IN_WITHDUP      =   11,
    EAGLEFILTER_COMPARISON_OPERATION_NOTIN_WITHDUP   =   12

}EagleFilter_Comparison_Operation_Type;


typedef enum
{
    EAGLEFILTER_MERGE_TYPE_NONE    =  0,
    EAGLEFILTER_MERGE_TYPE_AND     =  1,
    EAGLEFILTER_MERGE_TYPE_OR      =  2

}EagleFilter_Merge_Type;


// SELECT name, age, birthday FROM users WHERE name <> "TIM" OR (name = "TIM" AND birthday = "6/28/89") AND age > 23

typedef enum
{
    EAGLEFILTER_TYPE_GROUP       =      1,
    EAGLEFILTER_TYPE_COMPARISON  =      2

} EagleFilter_Type;




// forward declaration
struct _EagleFilter_Struct;

// A comparison operation e.g. name = 'Tim'. Either side may be a group or a comparison
typedef struct
{
    EagleFilter_Comparison_Operation_Type operationType;

    EagleQueryComponent leftSide;

    EagleQueryComponent rightSide;

} EagleFilter_Comparison;


struct _EagleFilter_Group_Member;


typedef struct
{

    size_t numGroupMembers;

    struct _EagleFilter_Group_Member *groupMembers;

} EagleFilter_Group;

// The main Filter type, can be a comparison or a group
struct _EagleFilter_Struct
{
    EagleFilter_Type filterType;

    union {
        EagleFilter_Comparison comparison;
        EagleFilter_Group group;
    };

};

typedef struct _EagleFilter_Struct EagleFilter;

// Each group member has itself and a merge option to the right
typedef struct _EagleFilter_Group_Member
{
    struct _EagleFilter_Struct member;
    EagleFilter_Merge_Type     mergeTypeLeft;

} EagleFilter_Group_Member;


/* groups and comparisons both extend from eaglefilter. Use one of the specific functions to create.
 */
EagleFilter eaglefilter_create( EagleFilter_Type filterType );

EagleFilter eaglefilter_comparison_create( EagleFilter_Comparison_Operation_Type operationType, EagleQueryComponent leftSide, EagleQueryComponent rightSide );

EagleFilter eaglefilter_group_create( void );

#define eaglefilter_group_create_onstack(_numGroupMembers) (EagleFilter) { .filterType=EAGLEFILTER_TYPE_GROUP, .group={ .numGroupMembers=0, .groupMembers=alloca(sizeof(EagleFilter_Group_Member) * (_numGroupMembers)) } }

EagleFilter eaglefilter_group_alloc(size_t maxGroupMembers);

void eaglefilter_group_append( EagleFilter *filterPtr, EagleFilter_Merge_Type mergeTypeLeft, EagleFilter toAppend);

EagleFilter eaglefilter_group_create_with_members(size_t numGroupMembers, EagleFilter_Group_Member *groupMembers );

size_t eaglefilter_group_count_table_fields( EagleFilter_Group thisGroup, uint64_t tableNameFastHash, size_t maxCount );

void printFilter(EagleFilter *filter);


#endif
