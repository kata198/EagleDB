/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleFilter.c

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

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

#include "EagleFilter.h"
#include "EagleQueryComponent.h"

#include "jemalloc_or_slow.h"

__attribute__((always_inline)) EagleFilter eaglefilter_create( EagleFilter_Type filterType )
{
    EagleFilter eagleFilter;

    eagleFilter.filterType = filterType;

    return eagleFilter;
}

EagleFilter eaglefilter_group_create( void )
{
    EagleFilter eagleFilter;

    eagleFilter.filterType = EAGLEFILTER_TYPE_GROUP;
    eagleFilter.group.numGroupMembers = 0;

    return eagleFilter;
}

EagleFilter eaglefilter_group_create_with_members(size_t numGroupMembers, EagleFilter_Group_Member *groupMembers)
{
    EagleFilter eagleFilter;

    eagleFilter.filterType = EAGLEFILTER_TYPE_GROUP;

    eagleFilter.group.numGroupMembers = numGroupMembers;
    eagleFilter.group.groupMembers = groupMembers;

    return eagleFilter;
}

EagleFilter eaglefilter_group_alloc(size_t maxGroupMembers)
{
    EagleFilter eagleFilter;

    eagleFilter.filterType = EAGLEFILTER_TYPE_GROUP;

    eagleFilter.group.groupMembers = je_malloc( sizeof(EagleFilter_Group_Member) * maxGroupMembers );
    eagleFilter.group.numGroupMembers = 0;

    return eagleFilter;
}


EagleFilter eaglefilter_comparison_create( EagleFilter_Comparison_Operation_Type operationType, EagleQueryComponent leftSide, EagleQueryComponent rightSide)
{
    EagleFilter eagleFilter;

    eagleFilter.filterType = EAGLEFILTER_TYPE_COMPARISON;

    eagleFilter.comparison.operationType = operationType;

    eagleFilter.comparison.leftSide = leftSide;
    eagleFilter.comparison.rightSide = rightSide;

    return eagleFilter;
}

__attribute__((always_inline)) void eaglefilter_group_append( EagleFilter *filterPtr, EagleFilter_Merge_Type mergeTypeLeft, EagleFilter toAppend)
{
    EagleFilter_Group_Member *newMember;

    newMember = & filterPtr->group.groupMembers[ filterPtr->group.numGroupMembers ];

    newMember->member = toAppend;
    newMember->mergeTypeLeft = mergeTypeLeft;


    filterPtr->group.numGroupMembers++;

}

#include <stdio.h>
#include <unistd.h>
#include "EaglePrint.h"

void _printFilter(EagleFilter *filter, size_t depth)
{
    putchar('\n');
    size_t depth2;

    depth2 = depth;
    while(depth2--)
        write(STDOUT_FILENO, "    ", 4);

    EagleFilter thisFilter = *filter;


    if ( thisFilter.filterType == EAGLEFILTER_TYPE_COMPARISON )
    {
        if ( thisFilter.comparison.leftSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED )
            pt_print_stdout(PT_SIZED_PTR(thisFilter.comparison.leftSide.asFieldHashed.fieldName));
        else
            pt_print_stdout(PT_SIZED_PTR(thisFilter.comparison.leftSide.asConstant.data));


        switch(thisFilter.comparison.operationType)
        {
            case EAGLEFILTER_COMPARISON_OPERATION_EQUALS:
                write(STDOUT_FILENO, "=", 1);
                break;
            case EAGLEFILTER_COMPARISON_OPERATION_NOTEQUALS:
                write(STDOUT_FILENO, "<>", 2);
                break;
            case EAGLEFILTER_COMPARISON_OPERATION_LT:
                write(STDOUT_FILENO, "<", 1);
                break;
            case EAGLEFILTER_COMPARISON_OPERATION_LTE:
                write(STDOUT_FILENO, "<=", 2);
                break;
            case EAGLEFILTER_COMPARISON_OPERATION_GT:
                write(STDOUT_FILENO, ">", 1);
                break;
            case EAGLEFILTER_COMPARISON_OPERATION_GTE:
                write(STDOUT_FILENO, ">=", 1);
                break;

            default:
                printf("%d", thisFilter.comparison.operationType);
                break;
        }

        if ( thisFilter.comparison.rightSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED )
            pt_print_stdout(PT_SIZED_PTR(thisFilter.comparison.rightSide.asFieldHashed.fieldName));
        else
        {
            if ( thisFilter.comparison.rightSide.asConstant.data.ptrSize == 8 )
                pt_print_stdout(PT_UINT64( *((uint64_t*)thisFilter.comparison.rightSide.asConstant.data.ptr)  ) );
            else
                pt_print_stdout(PT_SIZED_PTR(thisFilter.comparison.rightSide.asConstant.data));
        }

    }
    else
    {
        for ( int i=0; i < thisFilter.group.numGroupMembers; i++ )
        {
            switch ( thisFilter.group.groupMembers[i].mergeTypeLeft )
            {
                case EAGLEFILTER_MERGE_TYPE_AND:
                    write(STDOUT_FILENO, " AND ", 5);
                    break;
                case EAGLEFILTER_MERGE_TYPE_OR:
                    write(STDOUT_FILENO, " OR ", 4);
                    break;
                case EAGLEFILTER_MERGE_TYPE_NONE:
                    write(STDOUT_FILENO, " NONE ", 6);
            }
            _printFilter( &thisFilter.group.groupMembers[i].member, depth + 1 );
            depth2 = depth;
            while(depth2--)
                write(STDOUT_FILENO, "    ", 4);
        }
    }

    write(STDOUT_FILENO, "\n", 1);

}

void printFilter(EagleFilter *filter)
{
    _printFilter(filter, 0);

}

size_t eaglefilter_group_count_table_fields( EagleFilter_Group thisGroup, uint64_t tableNameFastHash, size_t maxCount )
{
    size_t curCount = 0;

    size_t numGroupMembers;

    numGroupMembers = thisGroup.numGroupMembers;

    for ( size_t memberIdx = 0; memberIdx < numGroupMembers; memberIdx ++ )
    {
        EagleFilter memberFilter;

        memberFilter = thisGroup.groupMembers[ memberIdx ].member;

        if ( likely(memberFilter.filterType == EAGLEFILTER_TYPE_COMPARISON ) )
        {
            EagleFilter_Comparison memberComparison;

            memberComparison = memberFilter.comparison;

            // TODO: care about unhashed fields?
            if ( memberComparison.leftSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED )
            {
                if ( memberComparison.leftSide.asFieldHashed.tableNameFastHash == tableNameFastHash )
                {
                    curCount += 1;

                    if ( curCount >= maxCount )
                        return curCount;
                }
            }
            if ( memberComparison.rightSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED )
            {
                if ( memberComparison.rightSide.asFieldHashed.tableNameFastHash == tableNameFastHash )
                {
                    curCount += 1;

                    if ( curCount >= maxCount )
                        return curCount;
                }
            }
        }
        else
        {
            // group, descend with a max count to fulfill remaining
            curCount += eaglefilter_group_count_table_fields( memberFilter.group, tableNameFastHash, maxCount - curCount );

            if ( curCount >= maxCount )
                return curCount;
        }
    }

    return curCount;
}

// vim: set ts=4 st=4 sw=4 expandtab :
