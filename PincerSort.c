/********************************************************************************
    Eagle/EagleDB/EagleSQL -- PincerSort.c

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

    PincerSort - A custom sorting algorithm invented by Tim Savannah

        I may make this a standalone project. I wrote this because libc qsort was WAY too slow... especially in the context of what an ORDER BY needs... especially when LIMIT is involved.

        PincerSort efficency is somewhere around O( n log (m) ) where n is number of items and m is the LIMIT.

    The actual comparisons themselves are my design of branchless (except for float, because of time constraints, TODO). Integers, unsigned integers, and strings all use novel forms to calculate which enable
    OOE during sorting, and rapid pattern locking. Everything generally stays within L1, so even the one expensive move operation is instant because the pages don't need to be flushed.


**********************************************************************************/

/*
    Pincer Sort, by Tim Savannah.

    This version is specific to EagleDB, so compiler cna optimize for specific types.

    Generic version also available.

    Performs several times faster than qsort.

    Copyright (c) 2026 All Rights Reserved
*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <byteswap.h>
#include <unistd.h>
#include <stdckdint.h>


#include "EagleTypes.h"
#include "EagleSort.h"
#include "EagleAlign.h"

#include "EagleSchema.h"

#include "PincerSort.h"

typedef typeof(int (EagleTableRecord_Field *, EagleTableRecord_Field *, size_t) ) CMP_FUNCTION;

typedef struct
{
    CMP_FUNCTION *cmpFunction;
    size_t       fieldIdx;

} CmpFunctionInfo;


//#define DEBUG_SORT 1

#ifdef DEBUG_SORT
  #define debug_printf(...)        printf(__VA_ARGS__)
//  #define debug_printPincerResultList(...) printPincerResultList(__VA_ARGS__)
  #define debug_printPincerResultList(...) ((void)0)
#else
  #define debug_printf(...)        ((void)0)
  #define debug_printPincerResultList(...) ((void)0)
#endif


static inline __attribute__((always_inline)) int cmp_execute_functions(EagleTableRecord_Field *rowA, EagleTableRecord_Field *rowB, CmpFunctionInfo *cmpFunctions, size_t numCmpFunctions)
{
    int result = 0;

    for ( size_t i=0; i < numCmpFunctions; i++ )
    {
        CmpFunctionInfo thisCmpInfo;

        thisCmpInfo  = cmpFunctions[i];

        uint64_t thisSortByFieldIdx;

        thisSortByFieldIdx = thisCmpInfo.fieldIdx;

        result = thisCmpInfo.cmpFunction(  rowA, rowB, thisSortByFieldIdx );

        numCmpFunctions *= ! result;

    }

    return result;
}


static int cmp_int64_sized_ptrs(EagleTableRecord_Field valA, EagleTableRecord_Field valB)
{
    size_t sizeA = TABLE_RECORD_FIELD_VALUE_SIZE(valA);
    size_t sizeB = TABLE_RECORD_FIELD_VALUE_SIZE(valB);

    uint64_t diff;
    int didUnderflow;

    didUnderflow = ckd_sub(&diff, sizeA, sizeB);

    didUnderflow *= -1;
    didUnderflow |= !didUnderflow;

    int nullCmp = !!( diff ) * didUnderflow;

    if ( unlikely( nullCmp | ! sizeA ) )
        return nullCmp;


    int64_t valueA = *((int64_t*)TABLE_RECORD_FIELD_VALUE(valA));
    int64_t valueB = *((int64_t*)TABLE_RECORD_FIELD_VALUE(valB));

    int64_t diffInt;

    didUnderflow = ckd_sub( &diffInt, valueA, valueB);

    didUnderflow *= -1;
    didUnderflow |= ! didUnderflow;

    return diffInt * didUnderflow;

}

static int cmp_int64_asc_r(EagleTableRecord_Field *rowA, EagleTableRecord_Field *rowB, size_t sortByFieldIdx)
{
    return cmp_int64_sized_ptrs( rowA[sortByFieldIdx], rowB[sortByFieldIdx] );

}

static int cmp_int64_desc_r(EagleTableRecord_Field *rowA, EagleTableRecord_Field *rowB, size_t sortByFieldIdx)
{
    return cmp_int64_sized_ptrs( rowB[sortByFieldIdx], rowA[sortByFieldIdx] );
}



static int cmp_uint64_sized_ptrs(EagleTableRecord_Field valA, EagleTableRecord_Field valB)
{
    size_t sizeA = TABLE_RECORD_FIELD_VALUE_SIZE(valA);
    size_t sizeB = TABLE_RECORD_FIELD_VALUE_SIZE(valB);


    uint64_t diff;
    int didUnderflow;

    didUnderflow = ckd_sub(&diff, sizeA, sizeB);

    didUnderflow *= -1;
    didUnderflow |= !didUnderflow;

    int nullCmp = !!( diff) * didUnderflow;

    if ( unlikely( nullCmp | ! sizeA ) )
        return nullCmp;


    uint64_t uintValA = *((uint64_t*)TABLE_RECORD_FIELD_VALUE(valA));
    uint64_t uintValB = *((uint64_t*)TABLE_RECORD_FIELD_VALUE(valB));

    didUnderflow = ckd_sub(&diff, uintValA, uintValB);;

    didUnderflow *= -1;
    didUnderflow |= !didUnderflow;


    return !!(diff) * didUnderflow;

}


static int cmp_uint64_asc_r(EagleTableRecord_Field *rowA, EagleTableRecord_Field *rowB, size_t sortByFieldIdx)
{
    return cmp_uint64_sized_ptrs( rowA[sortByFieldIdx], rowB[sortByFieldIdx] );
}

static int cmp_uint64_desc_r(EagleTableRecord_Field *rowA, EagleTableRecord_Field *rowB, size_t sortByFieldIdx)
{
    return cmp_uint64_sized_ptrs( rowB[sortByFieldIdx], rowA[sortByFieldIdx] );

}

static int cmp_double_sized_ptrs(EagleTableRecord_Field valA, EagleTableRecord_Field valB)
{
    size_t sizeA = TABLE_RECORD_FIELD_VALUE_SIZE(valA);
    size_t sizeB = TABLE_RECORD_FIELD_VALUE_SIZE(valB);


    uint64_t diff;
    int didUnderflow;

    didUnderflow = ckd_sub(&diff, sizeA, sizeB);

    didUnderflow *= -1;
    didUnderflow |= !didUnderflow;

    int nullCmp = !!( diff ) * didUnderflow;

    if ( unlikely( nullCmp | ! sizeA ) )
        return nullCmp;


    // TODO: Implement branchless compare for doubles
    double valueA = *((double*)TABLE_RECORD_FIELD_VALUE(valA));
    double valueB = *((double*)TABLE_RECORD_FIELD_VALUE(valB));

    if ( valueA < valueB )
        return -1;
    else if ( valueA > valueB )
        return 1;

    return 0;

}

static int cmp_double_asc_r(EagleTableRecord_Field *rowA, EagleTableRecord_Field *rowB, size_t sortByFieldIdx)
{
    return cmp_double_sized_ptrs( rowA[sortByFieldIdx], rowB[sortByFieldIdx] );

}

static int cmp_double_desc_r(EagleTableRecord_Field *rowA, EagleTableRecord_Field *rowB, size_t sortByFieldIdx)
{
    return cmp_double_sized_ptrs( rowB[sortByFieldIdx], rowA[sortByFieldIdx] );
}



static inline __attribute__((always_inline)) int cmp_bytes_sized_ptrs(EagleTableRecord_Field valA, EagleTableRecord_Field valB)
{
    size_t sizeA = TABLE_RECORD_FIELD_VALUE_SIZE(valA);
    size_t sizeB = TABLE_RECORD_FIELD_VALUE_SIZE(valB);

    char *strA = TABLE_RECORD_FIELD_VALUE_AS(valA, char*);
    char *strB = TABLE_RECORD_FIELD_VALUE_AS(valB, char*);

    uint64_t diff;
    int didUnderflow;

    int nullCheck;
    int bothNullCheck;

    int hasANull;

/*
0     0

5     0


0     5


6     6


7     5

0     0

*/



    nullCheck = -1 * ! ( sizeA ) + ! ( sizeB );

    bothNullCheck = ! ( !! (nullCheck) | !!(sizeA) );

    hasANull = nullCheck | bothNullCheck;

//    nullCheck *= bothNullCheck;

//    didUnderflow = __builtin_sub_overflow(sizeA, sizeB, &diff);
    didUnderflow = ckd_sub(&diff, sizeA, sizeB);

//    if ( unlikely( hasANull ) )
//        return nullCheck;
//        return nullCmp;


    size_t smallerSize = didUnderflow * sizeA + ! ( didUnderflow ) * sizeB;

    size_t sizeRemaining = align_size64(smallerSize);

    bool terminatedEarly = 0;

    size_t myRemainingSize = sizeRemaining * !( hasANull );

    uint64_t *strA64 = (uint64_t*) strA;
    uint64_t *strB64 = (uint64_t*) strB;
    size_t numIter = 0;

    while ( myRemainingSize != 0 )
    {
        uint64_t valueA = bswap_64( strA64[numIter]);
        uint64_t valueB = bswap_64( strB64[numIter]);
        numIter += 1;
        myRemainingSize -= 8;

//        didUnderflow = __builtin_sub_overflow(valueA, valueB, &diff);
        didUnderflow = ckd_sub(&diff, valueA, valueB);

        terminatedEarly = !!(diff);

        myRemainingSize *= ! terminatedEarly;

    }

    return hasANull * nullCheck + (!terminatedEarly * (sizeA - sizeB)) + (terminatedEarly * ((didUnderflow * -1) | !didUnderflow));


#if 0
    sizeRemaining = myRemainingSize;


    while ( myRemainingSize >= 4 )
    {
        uint32_t valueA = bswap_32(*((uint32_t*)strA));
        uint32_t valueB = bswap_32(*((uint32_t*)strB));

        uint32_t diff32;

        myRemainingSize -= 4;
        strA += 4;
        strB += 4;

        didUnderflow = ckd_sub(&diff32, valueA, valueB);

        terminatedEarly = !!(diff32);

        myRemainingSize *= ! terminatedEarly;

    }

    if ( terminatedEarly )
    {
        return (didUnderflow * -1) | !didUnderflow;
    }

    sizeRemaining = myRemainingSize;

// 16-bit slows it down

/*    while (sizeRemaining >= 2 )
    {
        uint16_t valueA = bswap_16(*((uint16_t*)strA));
        uint16_t valueB = bswap_16(*((uint16_t*)strB));
        sizeRemaining -= 2;
        strA += 2;
        strB += 2;

        if ( valueA < valueB )
            return -1;
        else if (valueA > valueB)
            return 1;
    }
*/
    uint64_t constructedA;
    uint64_t constructedB;

    int diffInt;

    while ( myRemainingSize != 0 )
    {

        diffInt = *strA - *strB;

        myRemainingSize -= 1;

        terminatedEarly = !!(diffInt);

        myRemainingSize *= ! terminatedEarly;

        strA++;
        strB++;

    }

    if ( terminatedEarly )
    {
        return diffInt;
    }

    return sizeA - sizeB;
#endif
}

static int cmp_bytes_asc_r(EagleTableRecord_Field *rowA, EagleTableRecord_Field *rowB, size_t sortByFieldIdx)
{
    return cmp_bytes_sized_ptrs( rowA[sortByFieldIdx], rowB[sortByFieldIdx] );
}

static int cmp_bytes_desc_r(EagleTableRecord_Field *rowA, EagleTableRecord_Field *rowB, size_t sortByFieldIdx)
{
    return cmp_bytes_sized_ptrs( rowB[sortByFieldIdx], rowA[sortByFieldIdx] );
}


typedef struct
{
    size_t maxItems;
    size_t numItemsSet;

    EagleTableRecord_Field *items[];

} PincerResultList;

#ifdef DEBUG_SORT
void printPincerResultList( PincerResultList *pincerResultList, uint64_t_list sortByIdxs);
uint64_t _getRowValue_uint64t(EagleTableRecord_Field *row, uint64_t_list sortByIdxs );
#endif

static PincerResultList * _pincersort_result_list_create( size_t maxItems )
{
    PincerResultList *ret;

    ret = je_malloc( sizeof(PincerResultList) + sizeof(EagleTableRecord_Field *) * maxItems );

    ret->maxItems = maxItems;
    ret->numItemsSet = 0;

    // Remove this line, not needed. only for debugging helpfulness
    //memset( ret->items, 0x0, sizeof( EagleTableRecord_Field *) * maxItems );

    return ret;

}

/*
     _pincersort_find_lessthan_idx - find the curNode to which we are to insert before

    NOTE: Must be called with a pincerResultList populated at least size 1
*/

static ssize_t _pincersort_find_lessthan_idx( PincerResultList *pincerResultList, CmpFunctionInfo *cmpFunctions, size_t numCmpFunctions, EagleTableRecord_Field *row, int *outCmpResult )
{
    EagleTableRecord_Field **allItems;

    EagleTableRecord_Field *curNode;
    int cmpResult;

    size_t numItemsSet;

    #ifdef DEBUG_SORT
    int loopIters = 0;
    #endif

    numItemsSet = pincerResultList->numItemsSet;


    debug_printf("Starting loop on: ");
    debug_printPincerResultList( pincerResultList, sortByFieldIdxs );

    //debug_printf("\tComparing %lu\n", _getRowValue_uint64t(row, sortByFieldIdxs));

    #ifdef DEBUG_SORT
    if ( _getRowValue_uint64t(row, sortByFieldIdxs) == 43245 )
    {
        debug_printf("At the bad one.\n");
    }
    #endif

    allItems = pincerResultList->items;

    // compare against tail first, most likely to discard on long sets once we obtain a near-final set
    curNode = allItems[ numItemsSet - 1 ];

    cmpResult = cmp_execute_functions( row, curNode, cmpFunctions, numCmpFunctions );
    if ( cmpResult >= 0 )
    {
        *outCmpResult = cmpResult;

//        if ( cmpResult > 0 )
            return -1;

//        return numItemsSet - 1;
    }

    // Compare against head
    // Don't care if we hit head twice on first insert. Too expensive to add branch to EVERY call to save on one branch on one call.
    curNode = allItems[0];

    cmpResult = cmp_execute_functions( row, curNode, cmpFunctions, numCmpFunctions );
    if ( cmpResult <= 0 )
    {
        *outCmpResult = cmpResult;

        return 0;
    }


    // We are sure this will match at some point, because we already checked against head and tail: we are within the set.

    size_t maxItemIdx;

    maxItemIdx = pincerResultList->numItemsSet;

    size_t minItemIdx = 0;

    size_t thisItemIdx;
    size_t nextItemIdx;

    thisItemIdx = 0;

    // If less than 5 just go linear
    if ( maxItemIdx <= 4 )
        goto __loop_forward_start;



/*    if ( _getRowValue_uint64t(row) == 75572 )
    {
        printf("HERE\n");
    }
*/

    nextItemIdx = maxItemIdx >> 1;

//    bool wasLess = false;

    size_t jumpSize;

    // Start at midpoint, and move while we are greater
    while(1)
    {
        #ifdef DEBUG_SORT
        loopIters++;
        #endif
        thisItemIdx = nextItemIdx;

        curNode = allItems[ thisItemIdx ];

        debug_printf("\t\tJumped to idx [%lu] comparing against [%lu]\n", thisItemIdx, _getRowValue_uint64t(curNode, sortByFieldIdxs));

        cmpResult = cmp_execute_functions( row, curNode, cmpFunctions, numCmpFunctions );

        if ( cmpResult <= 0 )
        {
            //wasLess = true;

            // Otherwise, split left
            maxItemIdx = thisItemIdx;

            jumpSize = (maxItemIdx - minItemIdx) >> 1;

/*
            if ( jumpSize == 0 )
            {
                debug_printf("XXX: broke on 0\n");
                break;
            }
*/
            nextItemIdx = minItemIdx + jumpSize;

            if ( cmpResult == 0 )
            {
                // Look ahead one jump and see if we can start there, otherwise start here.
                // TODO: Implement a better way, to actually continue bsearch looking for the first change to !=
                cmpResult = cmp_execute_functions( row, allItems[nextItemIdx], cmpFunctions, numCmpFunctions );

                if ( cmpResult <= 0 )
                    thisItemIdx = nextItemIdx;

                break;
            }



            continue;


        }

        else
        {
            // If we swapped from < to >, walk forward until we find the first match (least)
            // REMOVED: Continue the binary search
            //if ( wasLess )
            //    goto __loop_forward_start;

            minItemIdx = thisItemIdx;

            jumpSize = (maxItemIdx - minItemIdx) >> 1;


            // We moved just past the transition, it is the next one. don't loop forever.
            // REMOVED: We walk linearly now when total remaining size <= 4 (jumpSize <= 2)
            if ( jumpSize == 0 )
            {
                debug_printf("XXX JumpSize is 0");
                debug_printf("\t\t\t\tFound result at %lu after %d ops\n\n", _getRowValue_uint64t(curNode, sortByFieldIdxs), loopIters);
                *outCmpResult = -1;
                return thisItemIdx + 1;
            }


            if ( jumpSize <= 1 )
            {
                debug_printf("XXX: Broke on 1\n");
                thisItemIdx -= jumpSize;
                break;
            }

            nextItemIdx = minItemIdx + jumpSize;

            continue;


        }

    }

__loop_forward_start:
    do
    {

        thisItemIdx += 1;
        curNode = allItems[ thisItemIdx ];

        debug_printf("\t\tgr__About to compare row = %lu with curNode = %lu\n", _getRowValue_uint64t(row, sortByFieldIdxs), _getRowValue_uint64t(curNode, sortByFieldIdxs));
        cmpResult = cmp_execute_functions( row, curNode, cmpFunctions, numCmpFunctions );

        if ( cmpResult < 0 )
        {
            debug_printf("\t\t\t\tFound result at %lu after %d ops\n\n", _getRowValue_uint64t(curNode, sortByFieldIdxs), loopIters);
            break;
        }

    } while ( 1 );


//__end:
    debug_printf("\t\t\t\tFound result at __endu after %d ops\n\n", loopIters);

    *outCmpResult = cmpResult;

    return thisItemIdx;


}

static void _pincersort_process_row_notfilled( PincerResultList *pincerResultList, CmpFunctionInfo *cmpFunctions, size_t numCmpFunctions, EagleTableRecord_Field *row, uint64_t_list sortByFieldIdxs )
{
    size_t numItemsSet;

    numItemsSet = pincerResultList->numItemsSet;

    int cmpResult;

    ssize_t lessThanIdx;

    lessThanIdx = _pincersort_find_lessthan_idx( pincerResultList, cmpFunctions, numCmpFunctions, row, &cmpResult );

    if ( lessThanIdx == -1 )
    {
        // We are greater than the entire list, so append to the tail
        pincerResultList->items[ numItemsSet++ ] = row;

        pincerResultList->numItemsSet = numItemsSet;

        return;
    }

    //if ( lessThanIdx + 1 != pincerResultList->numItemsSet )
    {
        size_t moveNums = (pincerResultList->numItemsSet - lessThanIdx);

        /* Move everyone to the list right 1 */
        memmove( & pincerResultList->items[ lessThanIdx + 1 ], & pincerResultList->items[ lessThanIdx ], moveNums * sizeof(EagleTableRecord_Field *));
    }

    // Put ourselves in the now free slot
    pincerResultList->items[ lessThanIdx  ] = row;

    pincerResultList->numItemsSet++;
}

static void _pincersort_process_row_afterfill( PincerResultList *pincerResultList, CmpFunctionInfo *cmpFunctions, size_t numCmpFunctions, EagleTableRecord_Field *row, uint64_t_list sortByFieldIdxs )
{
    size_t numItemsSet;

    debug_printf("Before afterfill:\n\t");
    debug_printPincerResultList( pincerResultList, sortByFieldIdxs );

    numItemsSet = pincerResultList->numItemsSet;

    int cmpResult;

    ssize_t lessThanIdx;

    lessThanIdx = _pincersort_find_lessthan_idx( pincerResultList, cmpFunctions, numCmpFunctions, row, &cmpResult );

    if ( lessThanIdx == -1 )
    {
        // We are greater than the entire list, so no dice
        debug_printf("lessThanIdx == -1\n");
        return;
    }

//    if ( lessThanIdx + 1 != pincerResultList->numItemsSet )
    {
        size_t moveNums = (numItemsSet - lessThanIdx) - 1;

        /* Move everyone to the list right 1 */
        memmove( & pincerResultList->items[ lessThanIdx + 1 ], & pincerResultList->items[ lessThanIdx ], moveNums * sizeof(EagleTableRecord_Field *));
    }

    // Put ourselves in the now free slot
    pincerResultList->items[ lessThanIdx ] = row;

    debug_printPincerResultList(pincerResultList, sortByFieldIdxs);
}



void pincersort_find_topn_rows( EagleTableRecord_Field **fieldData, size_t numRows, uint64_t_list sortByFieldIdxs,
            EagleSchema_Field_Type *sortByFieldTypes, EagleSortBy_Field_List *sortByFieldsList, size_t maxRows, size_t *outNumRows)
{

    debug_printf("HERE I AM\n");

    maxRows = maxRows <= numRows ? maxRows : numRows;

    if ( unlikely( maxRows == 0 ) )
    {
        *outNumRows = 0;
        return;
    }

    bool sortDescending;

    size_t numSortFields = U64_LIST_SIZE(sortByFieldIdxs);

    CmpFunctionInfo *cmpFunctions = alloca( sizeof(CmpFunctionInfo) * numSortFields);

    for ( size_t i=0; i < numSortFields; i++ )
    {
        CmpFunctionInfo thisInfo;

        CMP_FUNCTION *cmpFunction;

        size_t sortByFieldIdx;

        sortByFieldIdx  = U64_LIST_ITEM( sortByFieldIdxs, i );

        thisInfo.fieldIdx = sortByFieldIdx;

        sortDescending = sortByFieldsList->fields[i].sortDescending;

        switch ( sortByFieldTypes[i] )
        {
            case EAGLE_SCHEMA_FIELD_TYPE_NULL: // NULL should never happen here, but for completeness and compiler's sake
            case EAGLE_SCHEMA_FIELD_TYPE_BYTES:
            {
                if ( sortDescending == false )
                    cmpFunction = cmp_bytes_asc_r;
                else
                    cmpFunction = cmp_bytes_desc_r;

            }
                break;

            case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED:
            {
                if ( sortDescending == false )
                    cmpFunction = cmp_int64_asc_r;
                else
                    cmpFunction = cmp_int64_desc_r;

            }
                break;

            case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED:
            {
                if ( sortDescending == false )
                    cmpFunction = cmp_uint64_asc_r;
                else
                    cmpFunction = cmp_uint64_desc_r;

            }
                break;

            case EAGLE_SCHEMA_FIELD_TYPE_FLOAT:
            {
                if ( sortDescending == false )
                    cmpFunction = cmp_double_asc_r;
                else
                    cmpFunction = cmp_double_desc_r;
            }
                break;

/*            default:
                sys.stderr.write("Unknown sort type %lu!\n", sortByFieldTypes[i]);
                return NULL;
*/
        }


        thisInfo.cmpFunction = cmpFunction;

        cmpFunctions[i] = thisInfo;



    }

    PincerResultList *pincerResultList;
    EagleTableRecord_Field **ret;

    pincerResultList = _pincersort_result_list_create( maxRows );


    // Set the first item

    pincerResultList->items[0] = fieldData[0];

    pincerResultList->numItemsSet = 1;

    size_t i = 1;

    while ( pincerResultList->numItemsSet < maxRows && i < numRows )
    {
        if ( fieldData[i] == NULL )
        {
            i += 1;
            continue;
        }
        _pincersort_process_row_notfilled( pincerResultList, cmpFunctions, numSortFields, fieldData[i], sortByFieldIdxs );
        debug_printf("Not filled to:\n\t");
        debug_printPincerResultList( pincerResultList, sortByFieldIdxs );

        i += 1;
    }

    for ( size_t i=maxRows; i < numRows; i++ )
    {
        if ( fieldData[i] == NULL )
        {
            continue;
        }
        _pincersort_process_row_afterfill( pincerResultList, cmpFunctions, numSortFields, fieldData[i], sortByFieldIdxs );
        debug_printf("after filled to:\n\t");
        debug_printPincerResultList( pincerResultList, sortByFieldIdxs );
    }

    size_t numItemsSet;

    numItemsSet = pincerResultList->numItemsSet;

    memcpy(fieldData, pincerResultList->items, numItemsSet * sizeof(EagleTableRecord_Field*));

    *outNumRows = numItemsSet;

    je_free(pincerResultList);

}

#ifdef DEBUG_SORT
static void printPincerResultList( PincerResultList *pincerResultList, uint64_t_list sortByIdxs)
{
    EagleTableRecord_Field **items = pincerResultList->items;
    size_t numItems = pincerResultList->numItemsSet;

    debug_printf("(%lu) ", pincerResultList->numItemsSet );

    size_t numSortBys = U64_LIST_SIZE(sortByIdxs);

    size_t sortByIdx;
    if ( numSortBys == 1 )
        sortByIdx = (uint64_t) sortByIdxs.items;
    else
        sortByIdx = sortByIdxs.items[0];


    for ( size_t i=0; i < numItems; i++ )
    {
        if ( items[i][ sortByIdx].ptr == NULL )
            debug_printf("NULL, ");
        else
            debug_printf("%lu, ", *((uint64_t *)items[i][ sortByIdx ].ptr));
    }
    debug_printf("\n\n");
}

static uint64_t _getRowValue_uint64t(EagleTableRecord_Field *row, uint64_t_list sortByIdxs )
{
    size_t numSortBys = U64_LIST_SIZE(sortByIdxs);
    size_t sortByIdx;
    if ( numSortBys == 1 )
        sortByIdx = (uint64_t) sortByIdxs.items;
    else
        sortByIdx = sortByIdxs.items[0];

    if ( row[sortByIdx].ptr == NULL )
        return 0;

    return *((uint64_t *)row[sortByIdx].ptr);
}

#endif


// vim: set ts=4 st=4 sw=4 expandtab :
