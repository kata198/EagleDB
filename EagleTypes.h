/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleTypes.h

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
#ifndef _EAGLE_TYPES_H
#define _EAGLE_TYPES_H


#include "jemalloc_or_slow.h"

#ifndef ALLOC_SLOW
  #undef _nodebug_inline
  #define _nodebug_inline  inline __attribute__((always_inline))
#else
  #undef _nodebug_inline
  #define _nodebug_inline
#endif


#include "eagle_opt.h"
#include "eagle_hash.h"


#include <stdint.h>
#include <stdarg.h>
#include <string.h>

typedef uint64_t record_id_t;

typedef struct sized_ptr_t
{
    void    *ptr;
    size_t  ptrSize;
} sized_ptr_t;

typedef struct
{
    sized_ptr_t *items;

    size_t numItems;

}  sized_ptr_t_list;


typedef struct
{
    sized_ptr_t_list *lists;

    size_t numLists;

} sized_ptr_t_lists;

typedef typeof(uint64_t (const void *, size_t )) HASH_FUNCTION_TYPE;
typedef typeof(uint64_t (sized_ptr_t )) HASH_FUNCTION_TYPE_SPTR;

typedef struct
{
    void       *ptr;
    size_t     ptrSize;

    // fasthash at the end so earlier fields matched sized_ptr_t

    // Data hashes
    Multi64Hashes ptrMultiHash;

    // Field key hash ( field name )
    uint64_t   keyFastHash; // TODO: I believe this can be removed to save space. Everything should refactor to the linear list fastHashFieldNamePositions. Will break dump data compatability.

} hashed_sized_ptr_t;

typedef struct
{
    hashed_sized_ptr_t *items;

    size_t numItems;

}  hashed_sized_ptr_t_list;

typedef struct
{
    size_t numBytes;

    char data[];

} bytes_t;

typedef struct
{
    size_t numItems;

    bytes_t **items;

} bytes_t_list;

typedef struct uint64_t_list
{
    uint64_t *items;
    size_t numItems;

} uint64_t_list;



typedef struct
{
    record_id_t *recordIds;
    size_t numRecordIds;

} record_id_t_list;


struct EagleSet_PositiveUnique64Map;

typedef struct
{
    record_id_t  *recordIds;
    size_t        recordIdsSize;

    size_t        numAssociatedValues;

    record_id_t **assocValueIdxToMatchedIds; // We don't know the association between the record ids in the index and their position in the matched record ids list
    size_t       *numMatchedIdsByValueIdx;

} record_ids_association_info;



// FIELD DATA and EagleTable related
typedef sized_ptr_t FieldData;

// EAGLE TABLE RECORD
typedef hashed_sized_ptr_t_list EagleTableRecord_Fields;
typedef hashed_sized_ptr_t EagleTableRecord_Field;

// See defines below hashed sized ptr defs



typedef sized_ptr_t_lists QueryResults;


typedef struct {
    uint32_t spanStart;
    uint32_t spanEnd;

} range_span32;


typedef union {
    uint64_t  asUint;
    int64_t   asInt;
    double    asDouble;

} NumericValue64;


/*****************************
 *  ****** SIZED PTR *******
 *****************************/



#define SIZED_PTR(x)        ( (x).ptr )
#define SIZED_PTR_SIZE(x)   ( (x).ptrSize )
#define SIZED_PTR_AS(x, _asType )    ( (_asType)((x).ptr) )

#define SIZED_PTR_IS_NULL(x)          ( (x).ptr == NULL )

extern sized_ptr_t SIZED_PTR_NULL;

_nodebug_inline sized_ptr_t     sized_ptr_t_create( void *ptr, size_t ptrSize );

_nodebug_inline void      sized_ptr_t_free( sized_ptr_t *item );

_nodebug_inline uint64_t  sized_ptr_t_as_uint64(sized_ptr_t item, bool *outIsNull, bool *outIsSuccess);
_nodebug_inline int64_t   sized_ptr_t_as_int64(sized_ptr_t item, bool *outIsNull, bool *outIsSuccess);
_nodebug_inline double   sized_ptr_t_as_double(sized_ptr_t item, bool *outIsNull, bool *outIsSuccess);


_nodebug_inline void      sized_ptr_t_convert_tolowercase(sized_ptr_t sizedPtr);

//////////////////////////////////////////
///       sized_ptr_t_list             ///
//////////////////////////////////////////

extern sized_ptr_t_list SIZED_PTR_LIST_NULL;

#define SIZED_PTR_LIST_SIZE(_sized_ptr_t_list)           ( (_sized_ptr_t_list).numItems )

#define SIZED_PTR_LIST_ALL(_sized_ptr_t_list)           ( (_sized_ptr_t_list).items )

#define SIZED_PTR_LIST_ITEM(_sized_ptr_t_list, _idx)     ( (_sized_ptr_t_list).items[(_idx)] )

#define SIZED_PTR_LIST_ITEM_PTR(_sized_ptr_t_list, _idx)     ( SIZED_PTR_LIST_ITEM((_sized_ptr_t_list), (_idx)).ptr )

#define SIZED_PTR_LIST_ITEM_SIZE(_sized_ptr_t_list, _idx) ( SIZED_PTR_LIST_ITEM((_sized_ptr_t_list), (_idx)).ptrSize )

#define SIZED_PTR_LIST_ITEM_AS(_sized_ptr_t_list, _idx, _asType) ( (_asType)( SIZED_PTR_LIST_ITEM((_sized_ptr_t_list), (_idx) ).ptr ) )

#define SIZED_PTR_LIST_IS_NULL(_sized_ptr_t_list)  ( (_sized_ptr_t_list).numItems == 0 )

_nodebug_inline sized_ptr_t_list   sized_ptr_t_list_alloc( size_t numItems );

_nodebug_inline sized_ptr_t_list   sized_ptr_t_list_create( size_t numItems, sized_ptr_t *items );

sized_ptr_t_list   sized_ptr_t_list_create_from_items( size_t numItems, ... );

_nodebug_inline void      sized_ptr_t_list_free( sized_ptr_t_list sizedPtrList );

//////////////////////////////////////////
///       sized_ptr_t_lists            ///
//////////////////////////////////////////

extern sized_ptr_t_lists SIZED_PTR_LISTS_NULL;


#define SIZED_PTR_LISTS_SIZE(_sized_ptr_t_lists)           ( (_sized_ptr_t_lists).numLists )

#define SIZED_PTR_LISTS_ALL(_sized_ptr_t_lists)           ( (_sized_ptr_t_lists).lists )

#define SIZED_PTR_LISTS_LIST(_sized_ptr_t_lists, _idx)     ( (_sized_ptr_t_lists).lists[(_idx)] )

#define SIZED_PTR_LISTS_LIST_ALL(_sized_ptr_t_lists, _idx)     ( SIZED_PTR_LIST_ALL((_sized_ptr_t_lists).lists[(_idx)]) )

#define SIZED_PTR_LISTS_LIST_ITEM(_sized_ptr_t_lists, _idx, _subIdx)     ( SIZED_PTR_LIST_ITEM( (_sized_ptr_t_lists).lists[(_idx)], (_subIdx) ) )

#define SIZED_PTR_LISTS_LIST_ITEM_SIZE(_sized_ptr_t_lists, _idx, _subIdx)     ( SIZED_PTR_LIST_ITEM_SIZE( (_sized_ptr_t_lists).lists[(_idx)], (_subIdx) ) )

#define SIZED_PTR_LISTS_LIST_ITEM_AS(_sized_ptr_t_lists, _idx, _subIdx, _asType)     ( SIZED_PTR_LIST_ITEM_AS( (_sized_ptr_t_lists).lists[(_idx)], (_subIdx), (_asType) ) )

#define SIZED_PTR_LISTS_IS_NULL(_sized_ptr_t_lists)  ( (_sized_ptr_t_lists).lists == NULL )
#define SIZED_PTR_LISTS_LIST_IS_NULL(_sized_ptr_t_lists, _idx)  ( SIZED_PTR_LIST_IS_NULL( (_sized_ptr_t_lists).list[(_idx)]) )
#define SIZED_PTR_LISTS_LIST_ITEM_IS_NULL(_sized_ptr_t_lists, _idx, _subIdx)  ( SIZED_PTR_LISTS_LIST_ITEM((_sized_ptr_t_lists), _idx, _subIdx) == NULL  )

_nodebug_inline sized_ptr_t_lists   sized_ptr_t_lists_alloc( size_t numLists );

_nodebug_inline sized_ptr_t_lists   sized_ptr_t_lists_create( size_t numLists, sized_ptr_t_list *lists);

_nodebug_inline void      sized_ptr_t_lists_free( sized_ptr_t_lists sizedPtrLists );

/* *****************************
     *** SIZED HASHED PTR ***
********************************/



#define HASHED_SIZED_PTR(x)               ( (x).ptr )
#define HASHED_SIZED_PTR_SIZE(x)          ( (x).ptrSize )
#define HASHED_SIZED_PTR_HASH_KEY(x)      ( (x).keyFastHash )
#define HASHED_SIZED_PTR_HASH_DATA(x)     ( (& (x))->ptrMultiHash )
#define HASHED_SIZED_PTR_AS(x, _asType )  ( (_asType)((x).ptr) )
#define HASHED_SIZED_PTR_AS_SIZED_PTR(x)  ( *((sized_ptr_t*) & (x)) )
//#define HASHED_SIZED_PTR_AS_SIZED_PTR(x)  ( sized_ptr_t_create( (x).ptr, (x).ptrSize) )

#define HASHED_SIZED_PTR_IS_NULL(x)          ( (x).ptr == NULL )


extern hashed_sized_ptr_t HASHED_SIZED_PTR_NULL;

_nodebug_inline hashed_sized_ptr_t    hashed_sized_ptr_t_create( HASH_FUNCTION_TYPE hashFunction, void *ptr, size_t ptrSize );

_nodebug_inline void      hashed_sized_ptr_t_free( hashed_sized_ptr_t item );

//_nodebug_inline sized_ptr_t       hashed_sized_ptr_t_as_sptr( hashed_sized_ptr_t hashedSizedPtr );

// EAGLE TABLE RECORD HELPERS
#define TABLE_RECORD_FIELD_VALUE( _x)              HASHED_SIZED_PTR((_x))
#define TABLE_RECORD_FIELD_VALUE_AS( _x, _asType)  HASHED_SIZED_PTR_AS((_x), _asType)
#define TABLE_RECORD_FIELD_VALUE_SIZE( _x)               HASHED_SIZED_PTR_SIZE((_x))
#define TABLE_RECORD_FIELD_HASH_KEY(_x)            HASHED_SIZED_PTR_HASH_KEY( (_x) )
#define TABLE_RECORD_FIELD_HASH_DATA(_x)            HASHED_SIZED_PTR_HASH_DATA( (_x) )
#define TABLE_RECORD_FIELD_IS_NULL( _x)            HASHED_SIZED_PTR_IS_NULL((_x))
#define TABLE_RECORD_FIELD_AS_SIZED_PTR(x)  ( *((sized_ptr_t*) & (x)) )
//#define TABLE_RECORD_FIELD_AS_SIZED_PTR(x)  ( sized_ptr_t_create( (x).ptr, (x).ptrSize) )

extern EagleTableRecord_Field TABLE_RECORD_FIELD_NULL;


extern hashed_sized_ptr_t_list HASHED_SIZED_PTR_LIST_NULL;

#define HASHED_SIZED_PTR_LIST_SIZE(_hashed_sized_ptr_t_list)           ( (_hashed_sized_ptr_t_list).numItems )

#define HASHED_SIZED_PTR_LIST(_hashed_sized_ptr_t_list)     ( (_hashed_sized_ptr_t_list).items )

#define HASHED_SIZED_PTR_LIST_ITEM(_hashed_sized_ptr_t_list, _idx)     ( (_hashed_sized_ptr_t_list).items[(_idx)] )

#define HASHED_SIZED_PTR_LIST_ITEM_PTR(_hashed_sized_ptr_t_list, _idx)     ( HASHED_SIZED_PTR_LIST_ITEM((_hashed_sized_ptr_t_list), (_idx)).ptr )

#define HASHED_SIZED_PTR_LIST_ITEM_HASH_KEY(_hashed_sized_ptr_t_list, _idx) ( HASHED_SIZED_PTR_LIST_ITEM((_hashed_sized_ptr_t_list), (_idx)).keyFastHash )

#define HASHED_SIZED_PTR_LIST_ITEM_HASH_DATA(_hashed_sized_ptr_t_list, _idx) ( HASHED_SIZED_PTR_LIST_ITEM((_hashed_sized_ptr_t_list), (_idx)).ptrMultiHash )

#define HASHED_SIZED_PTR_LIST_ITEM_SIZE(_hashed_sized_ptr_t_list, _idx) ( HASHED_SIZED_PTR_LIST_ITEM((_hashed_sized_ptr_t_list), (_idx)).ptrSize )

#define HASHED_SIZED_PTR_LIST_ITEM_AS(_hashed_sized_ptr_t_list, _idx, _asType) ( (_asType)( HASHED_SIZED_PTR_LIST_ITEM((_hashed_sized_ptr_t_list), (_idx) ).ptr ) )

#define HASHED_SIZED_PTR_LIST_IS_NULL(_hashed_sized_ptr_t_list)  ( (_hashed_sized_ptr_t_list).numItems == 0 )

_nodebug_inline hashed_sized_ptr_t_list   hashed_sized_ptr_t_list_alloc( size_t numItems );
_nodebug_inline void hashed_sized_ptr_t_list_realloc( hashed_sized_ptr_t_list *hashedSizedPtrList, size_t newNumItems );

// Create from hashed_sized_ptr_t
hashed_sized_ptr_t_list   hashed_sized_ptr_t_list_create( size_t numItems, ... );

#if 0
// Create from sized_ptr_t and calculate hash
hashed_sized_ptr_t_list   hashed_sized_ptr_t_list_create_and_hash( HASH_FUNCTION_TYPE_SPTR hashFunction, size_t numItems, ... );
#endif

_nodebug_inline uint64_t_list       hashed_sized_ptr_t_list_gather_fasthashes( hashed_sized_ptr_t_list hashedSizedPtrList);

_nodebug_inline void       hashed_sized_ptr_t_list_gather_fasthashes_into( hashed_sized_ptr_t_list hashedSizedPtrList, uint64_t **outFastHashContainer);

_nodebug_inline void      hashed_sized_ptr_t_list_free( hashed_sized_ptr_t_list hashedSizedPtrList );

_nodebug_inline void      hashed_sized_ptr_t_list_free_and_data( hashed_sized_ptr_t_list hashedSizedPtrList );

void      hashed_sized_ptr_t_list_free_and_data_from_ptr( void *hashedSizedPtrList );



#if 0
_nodebug_inline hashed_sized_ptr_t_list   hashed_sized_ptr_t_list_create_from( HASH_FUNCTION_TYPE_SPTR hashFunction, sized_ptr_t_list sizedPtrList );
#endif

// forward declaration
struct uint64_t_list;

_nodebug_inline hashed_sized_ptr_t_list   hashed_sized_ptr_t_list_create_with_fasthashes( struct uint64_t_list fastHashes, sized_ptr_t_list sizedPtrList );
_nodebug_inline hashed_sized_ptr_t_list   hashed_sized_ptr_t_list_create_with_fasthashes_use_items( struct uint64_t_list fastHashes, sized_ptr_t_list sizedPtrList, hashed_sized_ptr_t *items );


_nodebug_inline hashed_sized_ptr_t_list   hashed_sized_ptr_t_list_copy_data( hashed_sized_ptr_t_list sourceList );


/*****************************
 *     ****** BYTES *******
 *****************************/


#define BYTES_DATA(_bytes_t)     ((_bytes_t).data)
#define BYTES_SIZE(_bytes_t)     ((_bytes_t).numBytes)
#define BYTES_AS(_bytes_t, _asType) ( (_asType) (BYTES_DATA((_bytes_t)) ) )

_nodebug_inline bytes_t*   bytes_t_alloc( size_t numBytes );

_nodebug_inline bytes_t*   bytes_t_create( char *fromBytes, size_t fromBytesSize );

_nodebug_inline void      bytes_t_free( bytes_t *item );



#define BYTES_LIST_ITEM(_bytes_t_list, _idx)     ( (_bytes_t_list).items[(_idx)][0] )

#define BYTES_LIST_ITEM_SIZE(_bytes_t_list, _idx) ( BYTES_LIST_ITEM((_bytes_t_list), (_idx)).numBytes )

#define BYTES_LIST_ITEM_DATA(_bytes_t_list, _idx, _asType) ( BYTES_LIST_ITEM((_bytes_t_list), (_idx) ).bytes )

#define BYTES_LIST_ITEM_DATA_AS(_bytes_t_list, _idx, _asType) ( (_asType)( BYTES_LIST_ITEM((_bytes_t_list), (_idx) ).bytes ) )


_nodebug_inline bytes_t_list   bytes_t_list_alloc( size_t numItems );

_nodebug_inline bytes_t_list   bytes_t_list_create( size_t numItems, ... );

_nodebug_inline void      bytes_t_list_free( bytes_t_list bytesTList );


/*****************************
 *   ****** uint64_t *******
 *****************************/



_nodebug_inline uint64_t_list uint64_t_list_alloc( size_t numItems );

_nodebug_inline void uint64_t_list_free( uint64_t_list u64List );

#define U64_LIST_ITEM(_u64list, _idx)  ( (_u64list).items[(_idx)] )
#define U64_LIST_ALL(_u64list)         ( (_u64list).items )
#define U64_LIST_SIZE(_u64list) ((_u64list).numItems)

#define U64_LIST_IS_NULL(_u64list) ( (_u64list).items == NULL )

_nodebug_inline uint64_t_list uint64_t_list_create( size_t numItems, uint64_t *numList );

uint64_t_list uint64_t_list_create_from_items( size_t numItems , ... );

_nodebug_inline uint64_t_list uint64_t_list_hashes_from_hashed_sized_ptr_t_list( hashed_sized_ptr_t_list hashedSizedPtrList );

extern uint64_t_list U64_LIST_NULL;

/*****************************
 *  ***  record_id_types *****
 *****************************/



extern record_id_t_list RECORD_ID_LIST_NULL;

#define RECORD_ID_LIST_SIZE(_record_id_t_list)           ( (_record_id_t_list).numRecordIds )

#define RECORD_ID_LIST_ALL(_record_id_t_list)            ( (_record_id_t_list).recordIds )

#define RECORD_ID_LIST_ITEM(_record_id_t_list, _idx)     ( (_record_id_t_list).recordIds[(_idx)] )

#define RECORD_ID_LIST_IS_NULL(_record_id_t_list)  ( (_record_id_t_list).numRecordIds == 0 )

_nodebug_inline record_id_t_list   record_id_t_list_alloc( size_t numRecordIds );

_nodebug_inline record_id_t_list   record_id_t_list_create( record_id_t *recordIds, size_t numRecordIds );

record_id_t_list   record_id_t_list_create_fromitems( size_t numRecordIds, ... );

_nodebug_inline void      record_id_t_list_free( record_id_t_list sizedPtrList );


#ifndef ALLOC_SLOW
  #ifndef _FROM_EAGLETYPES_C
    #define EAGLE_TYPES_INLINING 1
    #include "EagleTypes.c"
  #endif
#endif


_nodebug_inline record_ids_association_info record_ids_association_info_create( record_id_t *recordIds, size_t recordIdsSize, size_t numAssociatedValues,
        record_id_t **assocValueIdxToMatchedIds, size_t *numMatchedIdsByValueIdx );

_nodebug_inline record_ids_association_info record_ids_association_info_create_empty( void );
_nodebug_inline void record_ids_association_info_free( record_ids_association_info recordIdsAssociationInfo );


_nodebug_inline range_span32 range_span32_create( uint32_t spanStart, uint32_t spanEnd );

#endif
