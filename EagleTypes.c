/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleTypes.c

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

    EagleTypes - Common Eagle types used throughout the project.

            Base types which become parts of complex types are defined here, such as sized pointers.

            This file is special in the sense that it is designed to be 100% inline.
                There is a lot of special code which will toggle between this version (production compilation) and the real-function version (debug compilation).

            When compiled with ALLOC_SLOW you will get the debug version.

            This should contain all base types and special access functions like SIZED_PTR_LIST_ITEM, but not anything specific to a final database concept

            ALL strings in Eagle should be known size, no branches!!! 

**********************************************************************************/


#include "jemalloc_or_slow.h"

#ifndef ALLOC_SLOW
  #undef _nodebug_inline
  #define _nodebug_inline  inline __attribute__((always_inline))
#else
  #undef _nodebug_inline
  #define _nodebug_inline
#endif

#include <ctype.h>
#include <stdio.h>
#include <stdint.h>
#include <stdarg.h>
#include <string.h>

#ifndef _EAGLE_TYPES_H
  #define _FROM_EAGLETYPES_C 1
  #include "EagleTypes.h"
#endif

#include "EagleAlign.h"

#include "eagle_opt.h"

#ifndef EAGLE_TYPES_INLINING
sized_ptr_t SIZED_PTR_NULL = { .ptrSize=0 , .ptr = NULL };
sized_ptr_t_list SIZED_PTR_LIST_NULL = { .numItems=0 , .items=NULL };
hashed_sized_ptr_t HASHED_SIZED_PTR_NULL = { .ptrSize=0 , .ptr = NULL, .keyFastHash=0, .ptrMultiHash = { .sourceSize=0, .fastHash=0, .xxHash={.low64=0, .high64=0} } };
EagleTableRecord_Field TABLE_RECORD_FIELD_NULL = { .ptrSize=0 , .ptr = NULL, .keyFastHash=0, .ptrMultiHash = { .sourceSize=0, .fastHash=0, .xxHash={.low64=0, .high64=0} } };
uint64_t_list U64_LIST_NULL = { .numItems = 0, .items = NULL };
record_id_t_list RECORD_ID_LIST_NULL = { .numRecordIds = 0, .recordIds = NULL };

#endif

_nodebug_inline sized_ptr_t     sized_ptr_t_create( void *ptr, size_t ptrSize )
{
    sized_ptr_t ret;

    ret.ptrSize = ptrSize;
    ret.ptr = ptr;

    return ret;
}

_nodebug_inline void      sized_ptr_t_free( sized_ptr_t *item )
{
    je_free(item);
}

_nodebug_inline sized_ptr_t_list   sized_ptr_t_list_alloc( size_t numItems )
{
    sized_ptr_t_list ret;

    ret.items = je_malloc( sizeof(sized_ptr_t) * numItems );
    ret.numItems = numItems;

    return ret;
}

_nodebug_inline sized_ptr_t_list   sized_ptr_t_list_create( size_t numItems, sized_ptr_t *items )
{
    sized_ptr_t_list ret;

    ret.numItems = numItems;
    ret.items = items;

    return ret;
}

#ifndef EAGLE_TYPES_INLINING
sized_ptr_t_list   sized_ptr_t_list_create_from_items( size_t numItems, ... )
{
    sized_ptr_t_list ret;


    ret.numItems = numItems;

    ret.items = je_malloc( sizeof(sized_ptr_t) * numItems);

    va_list args;

    va_start(args, numItems);

    for(size_t i=0; i < numItems; i++ )
    {
        ret.items[i] = va_arg(args, sized_ptr_t);
    }
    va_end(args);

    return ret;
}
#endif


_nodebug_inline void      sized_ptr_t_list_free( sized_ptr_t_list sizedPtrList )
{
    je_free(sizedPtrList.items);
}

_nodebug_inline void      sized_ptr_t_convert_tolowercase(sized_ptr_t sizedPtr)
{
    size_t sizedPtrSize = SIZED_PTR_SIZE(sizedPtr);
    char *start = SIZED_PTR(sizedPtr);

    if ( unlikely(sizedPtrSize == 0 || start == NULL ) )
        return;

    char *end = start + SIZED_PTR_SIZE(sizedPtr);

    while(start < end)
    {
        if ( isupper(*start) )
            *start += 'a' - 'A';
        start++;
    }

}

////////////////////////////////
///    sized_ptr_t_lists    ////
////////////////////////////////

_nodebug_inline sized_ptr_t_lists   sized_ptr_t_lists_alloc( size_t numLists )
{
    sized_ptr_t_lists ret;

    ret.numLists = numLists;

    SIZED_PTR_LISTS_ALL(ret) = je_malloc( sizeof( sized_ptr_t_list *) * numLists );

    return ret;
}

_nodebug_inline sized_ptr_t_lists   sized_ptr_t_lists_create( size_t numLists, sized_ptr_t_list *lists)
{
    sized_ptr_t_lists ret;

    ret.numLists = numLists;
    ret.lists = lists;

    return ret;
}

_nodebug_inline void      sized_ptr_t_lists_free( sized_ptr_t_lists sizedPtrLists )
{
    je_free(sizedPtrLists.lists);
}

/* *****************************
     *** SIZED HASHED PTR ***
********************************/


#define AS_SIZED_PTR_T(_otherType)      (  *( (sized_ptr_t *) & (_otherType) ) )

_nodebug_inline hashed_sized_ptr_t    hashed_sized_ptr_t_create( HASH_FUNCTION_TYPE hashFunction, void *ptr, size_t ptrSize )
{
    hashed_sized_ptr_t ret;

    ret.ptrSize = ptrSize;
    ret.ptr = ptr;
    ret.keyFastHash = hashFunction(ptr, ptrSize);

    calculate_multi_hashes( * (sized_ptr_t *) &ret, &ret.ptrMultiHash );

    return ret;
}

_nodebug_inline void      hashed_sized_ptr_t_free( hashed_sized_ptr_t item )
{
}

/*_nodebug_inline sized_ptr_t       hashed_sized_ptr_t_as_sptr( hashed_sized_ptr_t hashedSizedPtr )
{
    return *((sized_ptr_t*)hashedSizedPtr);
}
*/

_nodebug_inline uint64_t  sized_ptr_t_as_uint64(sized_ptr_t item, bool *outIsNull, bool *outIsSuccess)
{
    size_t valueSize; // With extra fries
    bool isNull = false;
    bool isSuccess = true;

    uint64_t ret = 0;


    valueSize = SIZED_PTR_SIZE(item);

    // TODO: Assume size has to be 8 or 0


    if ( likely( valueSize == sizeof(uint64_t) ) )
    {
        ret = *( SIZED_PTR_AS(item, uint64_t*));
    }
    else
    {
        // if valueSize is 0, set isNull to true.
        isNull = !valueSize;

        // At this point, success is predicated on value being NULL. Any other case, and we have failed.
        //   No longer do we try to copy smaller values into 64-bit. Everything must be 64-bit.
        isSuccess = isNull;
    }


    *outIsNull = isNull;
    *outIsSuccess = isSuccess;

    return ret;
}

_nodebug_inline int64_t  sized_ptr_t_as_int64(sized_ptr_t item, bool *outIsNull, bool *outIsSuccess)
{
    size_t valueSize; // With extra fries
    bool isNull = false;
    bool isSuccess = true;

    int64_t ret = 0;


    valueSize = SIZED_PTR_SIZE(item);

    // TODO: Assume size has to be 8 or 0


    if ( likely( valueSize == sizeof(int64_t) ) )
    {
        ret = *( SIZED_PTR_AS(item, int64_t*));
    }
    else
    {
        // if valueSize is 0, set isNull to true.
        isNull = !valueSize;

        // At this point, success is predicated on value being NULL. Any other case, and we have failed.
        //   No longer do we try to copy smaller values into 64-bit. Everything must be 64-bit.
        isSuccess = isNull;
    }


    *outIsNull = isNull;
    *outIsSuccess = isSuccess;

    return ret;
}

_nodebug_inline double   sized_ptr_t_as_double(sized_ptr_t item, bool *outIsNull, bool *outIsSuccess)
{
    size_t valueSize; // With extra fries
    bool isNull = false;
    bool isSuccess = true;

    double ret = 0;


    valueSize = SIZED_PTR_SIZE(item);

    // TODO: Assume size has to be 8 or 0


    if ( likely( valueSize == sizeof(double )  ))
    {
        ret = *( SIZED_PTR_AS(item, double*));
    }
    else
    {
        // if valueSize is 0, set isNull to true.
        isNull = !valueSize;

        // At this point, success is predicated on value being NULL. Any other case, and we have failed.
        //   No longer do we try to copy smaller values into 64-bit. Everything must be 64-bit.
        isSuccess = isNull;
    }


    *outIsNull = isNull;
    *outIsSuccess = isSuccess;

    return ret;
}

_nodebug_inline hashed_sized_ptr_t_list   hashed_sized_ptr_t_list_alloc( size_t numItems )
{
    hashed_sized_ptr_t_list ret;

    ret.items = je_malloc( sizeof(hashed_sized_ptr_t) * numItems );
    ret.numItems = numItems;

    return ret;
}
_nodebug_inline void hashed_sized_ptr_t_list_realloc( hashed_sized_ptr_t_list *hashedSizedPtrList, size_t newNumItems )
{
    hashedSizedPtrList->items = je_realloc( hashedSizedPtrList->items, sizeof(hashed_sized_ptr_t) * newNumItems );

}

_nodebug_inline uint64_t_list       hashed_sized_ptr_t_list_gather_fasthashes( hashed_sized_ptr_t_list hashedSizedPtrList)
{

    size_t numItems;

    numItems = HASHED_SIZED_PTR_LIST_SIZE(hashedSizedPtrList);

    if ( numItems == 0 )
    {
        uint64_t_list empty;
        empty.numItems = 0;
        empty.items = NULL;
        return empty;
    }

    uint64_t_list ret;

    ret = uint64_t_list_alloc( numItems);

    for( size_t i=0; i < numItems; i++ )
    {
        ret.items[i] = HASHED_SIZED_PTR_LIST_ITEM_HASH_KEY( hashedSizedPtrList, i);
    }

    return ret;

}

_nodebug_inline void       hashed_sized_ptr_t_list_gather_fasthashes_into( hashed_sized_ptr_t_list hashedSizedPtrList, uint64_t **outFastHashContainer)
{
    uint64_t *keyFastHashContainer;

    keyFastHashContainer = *outFastHashContainer;

    size_t numItems;

    numItems = HASHED_SIZED_PTR_LIST_SIZE(hashedSizedPtrList);

    for( size_t i=0; i < numItems; i++ )
    {
        keyFastHashContainer[i] = HASHED_SIZED_PTR_LIST_ITEM_HASH_KEY( hashedSizedPtrList, i);
    }


}

// Create from hashed_sized_ptr_t
#ifndef EAGLE_TYPES_INLINING
hashed_sized_ptr_t_list   hashed_sized_ptr_t_list_create( size_t numItems, ... )
{
    hashed_sized_ptr_t_list ret;


    ret.numItems = numItems;

    ret.items = je_malloc( sizeof(hashed_sized_ptr_t) * numItems);

    va_list args;

    va_start(args, numItems);

    for(size_t i=0; i < numItems; i++ )
    {
        ret.items[i] = va_arg(args, hashed_sized_ptr_t);
    }
    va_end(args);

    return ret;
}
#endif


#if 0

// Create from sized_ptr_t and calculate hash
#ifndef EAGLE_TYPES_INLINING
hashed_sized_ptr_t_list   hashed_sized_ptr_t_list_create_and_hash( HASH_FUNCTION_TYPE_SPTR hashFunction, size_t numItems, ... )
{
    hashed_sized_ptr_t_list ret;


    ret.numItems = numItems;

    ret.items = je_malloc( sizeof(hashed_sized_ptr_t) * numItems);

    va_list args;

    va_start(args, numItems);

    for(size_t i=0; i < numItems; i++ )
    {
        sized_ptr_t thisItem = va_arg(args, sized_ptr_t);
        // Copy in the same starting params from size_ptr_t into hashed_sized_ptr_t
        memcpy(& HASHED_SIZED_PTR_LIST_ITEM(ret, i), &thisItem, sizeof(sized_ptr_t));

        // Calculate and fill in the hash
        HASHED_SIZED_PTR_LIST_ITEM_HASH(ret, i) = hashFunction( thisItem );
    }
    va_end(args);

    return ret;
}
#endif

#endif

_nodebug_inline void      hashed_sized_ptr_t_list_free( hashed_sized_ptr_t_list hashedSizedPtrList )
{
    je_free(hashedSizedPtrList.items);
}

_nodebug_inline void      hashed_sized_ptr_t_list_free_and_data( hashed_sized_ptr_t_list hashedSizedPtrList )
{
    for ( size_t i=0; i < HASHED_SIZED_PTR_LIST_SIZE(hashedSizedPtrList); i++ )
    {
        je_free( HASHED_SIZED_PTR_LIST_ITEM_PTR( hashedSizedPtrList, i) );
    }

    je_free(hashedSizedPtrList.items);

}

#ifndef EAGLE_TYPES_INLINING
void      hashed_sized_ptr_t_list_free_and_data_from_ptr( void *hashedSizedPtrList )
{
    hashed_sized_ptr_t_list *ptr;

    ptr = (hashed_sized_ptr_t_list *) hashedSizedPtrList;

    hashed_sized_ptr_t_list_free_and_data( *ptr );

}
#endif


#if 0
_nodebug_inline hashed_sized_ptr_t_list   hashed_sized_ptr_t_list_create_from( HASH_FUNCTION_TYPE_SPTR hashFunction, sized_ptr_t_list sizedPtrList )
{
    hashed_sized_ptr_t_list ret;
    size_t numItems;


    numItems = SIZED_PTR_LIST_SIZE(sizedPtrList);

    ret = hashed_sized_ptr_t_list_alloc( numItems );

    for ( size_t i=0; i < numItems; i++ )
    {
        sized_ptr_t thisSizedPtr;

        thisSizedPtr = SIZED_PTR_LIST_ITEM( sizedPtrList, i );


        memcpy(&ret.items[i], &thisSizedPtr, sizeof(sized_ptr_t));

        ret.items[i].keyFastHash = hashFunction( thisSizedPtr );
        calculate_multi_hashes(
    }

    return ret;


}
#endif

_nodebug_inline hashed_sized_ptr_t_list   hashed_sized_ptr_t_list_create_with_fasthashes( struct uint64_t_list fastHashes, sized_ptr_t_list sizedPtrList )
{

    hashed_sized_ptr_t_list ret;
    size_t numItems;


    numItems = SIZED_PTR_LIST_SIZE(sizedPtrList);

    ret = hashed_sized_ptr_t_list_alloc( numItems );

    for ( size_t i=0; i < numItems; i++ )
    {
        sized_ptr_t thisSizedPtr;

        thisSizedPtr = SIZED_PTR_LIST_ITEM( sizedPtrList, i );


        memcpy(&ret.items[i], &thisSizedPtr, sizeof(sized_ptr_t));

        ret.items[i].keyFastHash = U64_LIST_ITEM(fastHashes, i);

        calculate_multi_hashes( thisSizedPtr, & ret.items[i].ptrMultiHash );

    }

    return ret;

}

_nodebug_inline hashed_sized_ptr_t_list   hashed_sized_ptr_t_list_create_with_fasthashes_use_items( struct uint64_t_list fastHashes, sized_ptr_t_list sizedPtrList, hashed_sized_ptr_t *items )
{

    hashed_sized_ptr_t_list ret;
    size_t numItems;


    numItems = SIZED_PTR_LIST_SIZE(sizedPtrList);

    ret.numItems = numItems;
    ret.items = items;

    for ( size_t i=0; i < numItems; i++ )
    {
        sized_ptr_t thisSizedPtr;

        thisSizedPtr = SIZED_PTR_LIST_ITEM( sizedPtrList, i );


        memcpy(&ret.items[i], &thisSizedPtr, sizeof(sized_ptr_t));

        ret.items[i].keyFastHash = U64_LIST_ITEM(fastHashes, i);

        calculate_multi_hashes( thisSizedPtr, & ret.items[i].ptrMultiHash );

    }

    return ret;

}


_nodebug_inline hashed_sized_ptr_t_list   hashed_sized_ptr_t_list_copy_data( hashed_sized_ptr_t_list sourceList )
{
    hashed_sized_ptr_t_list ret;
    size_t numItems;

    numItems = HASHED_SIZED_PTR_LIST_SIZE(sourceList);

    ret = hashed_sized_ptr_t_list_alloc( numItems );

    size_t retFieldIdx = 0;

    for( size_t i=0; i < numItems; i++ )
    {
        hashed_sized_ptr_t sourceItem = HASHED_SIZED_PTR_LIST_ITEM(sourceList, i);

        if ( HASHED_SIZED_PTR_IS_NULL(sourceItem ) )
            continue;

        memcpy( & ret.items[ retFieldIdx ], & sourceItem, sizeof(hashed_sized_ptr_t));

//        ret.items[i].ptrSize = sourceItem.ptrSize;
//        ret.items[i].keyFastHash = sourceItem.keyFastHash;

        size_t alignedSize = align_size64(ret.items[ retFieldIdx ].ptrSize);

        ret.items[ retFieldIdx ].ptr = je_malloc(alignedSize);

        memcpy(ret.items[ retFieldIdx ].ptr, sourceItem.ptr, sourceItem.ptrSize);

        memset( ((char*)(ret.items[ retFieldIdx ].ptr) + sourceItem.ptrSize), 0x0,  alignedSize - sourceItem.ptrSize ) ;

        retFieldIdx ++ ;
    }

    HASHED_SIZED_PTR_LIST_SIZE(ret) = retFieldIdx;

    return ret;
}



/*****************************
 *     ****** BYTES *******
 *****************************/

_nodebug_inline bytes_t*   bytes_t_alloc( size_t numBytes )
{
    bytes_t *ret;

    ret = je_malloc( sizeof(size_t) + ( 1 * numBytes ) );
    ret->numBytes = numBytes;

    return ret;
}

_nodebug_inline bytes_t*   bytes_t_create( char *fromBytes, size_t fromBytesSize )
{
    bytes_t *ret;

    ret = bytes_t_alloc( fromBytesSize );

    memcpy(ret->data, fromBytes, fromBytesSize);

    return ret;
}

_nodebug_inline void      bytes_t_free( bytes_t *item )
{
    je_free(item);
}


_nodebug_inline bytes_t_list   bytes_t_list_alloc( size_t numItems )
{
    bytes_t_list ret;

    ret.numItems = numItems;

    ret.items = je_malloc( sizeof(bytes_t *) * numItems );

    // Allocate our list and the items double pointer together

    return ret;
}

_nodebug_inline bytes_t_list   bytes_t_list_create( size_t numItems, ... )
{
    bytes_t_list ret;

    ret = bytes_t_list_alloc( numItems);

    va_list args;

    va_start(args, numItems);

    for(size_t i=0; i < numItems; i++ )
    {
        ret.items[i] = va_arg(args, bytes_t *);
    }
    va_end(args);

    return ret;
}

_nodebug_inline void      bytes_t_list_free( bytes_t_list bytesTList )
{
    je_free(bytesTList.items);
}


/*****************************
 *   ****** uint64_t *******
 *****************************/

_nodebug_inline uint64_t_list uint64_t_list_alloc( size_t numItems )
{
    uint64_t_list ret;

    ret.numItems = numItems;
    if ( likely(numItems > 0 ) )
        ret.items = je_malloc( sizeof(uint64_t) * numItems);
    else
        ret.items = NULL;

    return ret;
}

_nodebug_inline void uint64_t_list_free( uint64_t_list u64List )
{
    if ( u64List.items != NULL )
        je_free(u64List.items);
}

_nodebug_inline uint64_t_list uint64_t_list_create( size_t numItems, uint64_t *numList )
{
    uint64_t_list ret;

    U64_LIST_SIZE(ret) = numItems;
    U64_LIST_ALL(ret) = numList;

    return ret;
}

#ifndef EAGLE_TYPES_INLINING
uint64_t_list uint64_t_list_create_from_items( size_t numItems , ... )
{
    uint64_t_list ret;

    ret = uint64_t_list_alloc(numItems);

    va_list args;

    va_start(args, numItems);

    for(size_t i=0; i < numItems; i++ )
    {
        ret.items[i] = va_arg(args, uint64_t);
    }
    va_end(args);

    return ret;
}
#endif

_nodebug_inline uint64_t_list uint64_t_list_hashes_from_hashed_sized_ptr_t_list( hashed_sized_ptr_t_list hashedSizedPtrList )
{
    uint64_t_list ret;

    ret = uint64_t_list_alloc( HASHED_SIZED_PTR_LIST_SIZE(hashedSizedPtrList) );

    for ( size_t i=0; i < HASHED_SIZED_PTR_LIST_SIZE(hashedSizedPtrList); i++ )
    {
        U64_LIST_ITEM(ret, i) = HASHED_SIZED_PTR_LIST_ITEM(hashedSizedPtrList, i).keyFastHash;
    }

    return ret;

}


/*****************************
 *  ***  record_id_types *****
 *****************************/


_nodebug_inline record_id_t_list   record_id_t_list_alloc( size_t numRecordIds )
{
    record_id_t_list ret;

    ret.numRecordIds = numRecordIds;

    ret.recordIds = je_malloc(sizeof(uint64_t) * numRecordIds);

    return ret;
}

_nodebug_inline record_id_t_list   record_id_t_list_create( record_id_t *recordIds, size_t numRecordIds )
{
    record_id_t_list ret;

    ret.numRecordIds = numRecordIds;
    ret.recordIds = recordIds;

    return ret;
}

#ifndef EAGLE_TYPES_INLINING
record_id_t_list   record_id_t_list_create_fromitems( size_t numItems, ... )
{
    record_id_t_list ret;

    ret = record_id_t_list_alloc(numItems);

    va_list args;

    va_start(args, numItems);

    for(size_t i=0; i < numItems; i++ )
    {
        ret.recordIds[i] = va_arg(args, record_id_t);
    }
    va_end(args);

    return ret;
}
#endif

_nodebug_inline void      record_id_t_list_free( record_id_t_list recordIdList )
{
    if ( recordIdList.numRecordIds > 0 && recordIdList.recordIds != NULL )
        je_free( recordIdList.recordIds ); // DONT FREE THE GLOBAL RECORD IDS!!!!

}

_nodebug_inline record_ids_association_info record_ids_association_info_create( record_id_t *recordIds, size_t recordIdsSize, size_t numAssociatedValues,
        record_id_t **assocValueIdxToMatchedIds, size_t *numMatchedIdsByValueIdx )
{
    record_ids_association_info ret;

    ret.recordIds = recordIds;
    ret.recordIdsSize = recordIdsSize;
    ret.numAssociatedValues = numAssociatedValues;
    ret.assocValueIdxToMatchedIds = assocValueIdxToMatchedIds;
    ret.numMatchedIdsByValueIdx   = numMatchedIdsByValueIdx;

    return ret;

}

_nodebug_inline record_ids_association_info record_ids_association_info_create_empty( void )
{
    record_ids_association_info ret;

    memset( &ret, 0x0, sizeof(record_ids_association_info) );

    return ret;

}

_nodebug_inline void record_ids_association_info_free( record_ids_association_info recordIdsAssociationInfo )
{
    je_free( recordIdsAssociationInfo.recordIds );
    je_free( recordIdsAssociationInfo.assocValueIdxToMatchedIds);
    je_free( recordIdsAssociationInfo.numMatchedIdsByValueIdx );
}

_nodebug_inline range_span32 range_span32_create( uint32_t spanStart, uint32_t spanEnd )
{
    range_span32 ret = { .spanStart = spanStart, .spanEnd = spanEnd };

    return ret;
}


// vim: set ts=4 st=4 sw=4 expandtab :
