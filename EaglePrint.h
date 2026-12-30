/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EaglePrint.h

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

    EaglePrint - Change the game and reinvent how we print format strings. Also automatic handling of server/client communication.

    printf and related family is so slow, and all relies on NULL-terminated strings which are very unfriendly to performance.
    Even if the functions themselves execute quickly (they don't), they trash the branch predictor.

    printf is some of the slowest functions you can use in C. Evolve. Unfurl.
                Welcome to EaglePrint!

    Ok, so basically you just pass it what you want to print, as many args, in order. No format strings.

    Example:

        pt_print_client_error( PT_STATSTR("There was an error with "), PT_SIZED_PTR(fieldName), PT_STATSTR(" because x is not 5 it is "), PT_INT64(x) );

    Oh! It also has a handler system which allows registering and unregistering print handler. So one print function can print to stderr in one mode, or
        it can print to the client socket, and the call is the same. Most all of the writing to socket happens through pt_print, it's just so good. Learn to love it.

    pt_print_stderr, pt_print_client_error, pt_print_stdoutln, etc.


**********************************************************************************/
#ifndef _EAGLE_PRINT_H
#define _EAGLE_PRINT_H


#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#include <threads.h>

#include "EagleTypes.h"

typedef enum
{
    PRINTABLE_ITEM_CSTR        = 0,
    PRINTABLE_ITEM_SIZED_PTR   = 1,
    PRINTABLE_ITEM_INT64       = 2,
    PRINTABLE_ITEM_UINT64      = 3

} PrintableItemType;

typedef union
{
        char         *asCStr;
        sized_ptr_t   asSizedPtr;
        int64_t       asInt64;
        uint64_t      asUint64;

} PrintableItemValue;

typedef struct
{
    PrintableItemType itemType;

    PrintableItemValue itemValue;

} PrintableType;


PrintableType pt_create_cstr(char *value);
PrintableType pt_create_sized_ptr_t(sized_ptr_t value);
PrintableType pt_create_int64(int64_t value);
PrintableType pt_create_uint64(uint64_t value);

#define PT_STATSTR(_x)        ( pt_create_sized_ptr_t( sized_ptr_t_create( (_x), sizeof(_x) - 1) ) )
#define PT_CSTR(_x)           ( pt_create_cstr( (_x) ) )
#define PT_SIZED_PTR(_x)      ( pt_create_sized_ptr_t((_x) ) )
#define PT_INT64(_x)          ( pt_create_int64((_x) ) )
#define PT_UINT64(_x)         ( pt_create_uint64( (_x) ) )


typedef typeof( void ( void *extraData, sized_ptr_t printMe ) ) PRINT_FUNCTION;


typedef struct
{
    PRINT_FUNCTION *func;

    void *extraData;

} PrintFunction;

extern PrintFunction PRINT_FUNCTION_NULL;

inline __attribute__((always_inline)) PrintFunction print_function_create( PRINT_FUNCTION func, void *extraData )
{
    PrintFunction ret = { .func=func, .extraData=extraData };

    return ret;

}

extern _Thread_local PrintFunction * ClientOutputStd;
extern _Thread_local PrintFunction * ClientOutputError;

// Probably the extern is better, so it is only created once?
//#define PT_NEWLINE  ( (PrintableType) { .itemType=PRINTABLE_ITEM_SIZED_PTR, .itemValue = (PrintableItemValue) { .asSizedPtr = (sized_ptr_t) { .ptrSize=1, .ptr="\n" } } } )

extern PrintableType PT_NEWLINE;

#define PP_NARG(...) \
         PP_NARG_(__VA_ARGS__, PP_RSEQ_N())
#define PP_NARG_(...) \
         PP_ARG_N(__VA_ARGS__)
#define PP_ARG_N( \
          _1, _2, _3, _4, _5, _6, _7, _8, _9,_10, \
         _11,_12,_13,_14,_15,_16,_17,_18,_19,_20, \
         _21,_22,_23,_24,_25,_26,_27,_28,_29,_30, \
         _31,_32,_33,_34,_35,_36,_37,_38,_39,_40, \
         _41,_42,_43,_44,_45,_46,_47,_48,_49,_50, \
         _51,_52,_53,_54,_55,_56,_57,_58,_59,_60, \
         _61,_62,_63,N,...) N
#define PP_RSEQ_N() \
         63,62,61,60, \
         59,58,57,56,55,54,53,52,51,50, \
         49,48,47,46,45,44,43,42,41,40, \
         39,38,37,36,35,34,33,32,31,30, \
         29,28,27,26,25,24,23,22,21,20, \
         19,18,17,16,15,14,13,12,11,10, \
          9, 8, 7, 6, 5, 4, 3, 2, 1, 0

// TODO: Use the above plus preprocessor to remove need to specify numItems

void pt_register_client_output_std_handler( PrintFunction *newPrintFunction );
void pt_register_client_output_err_handler( PrintFunction *newPrintFunction );


void _pt_print_client_output(size_t numItems, ...);
void _pt_print_client_error(size_t numItems, ...);

#define pt_print_client_output(...)     _pt_print_client_output( PP_NARG(__VA_ARGS__), __VA_ARGS__ )
#define pt_print_client_error(...)     _pt_print_client_error( PP_NARG(__VA_ARGS__), __VA_ARGS__ )


#define pt_print_client_outputln(...)   _pt_print_client_output( PP_NARG(__VA_ARGS__) + 1, __VA_ARGS__, PT_NEWLINE )
#define pt_print_client_errorln(...)   _pt_print_client_error( PP_NARG(__VA_ARGS__) + 1, __VA_ARGS__, PT_NEWLINE )

// All va_args must be PrintableType
void _pt_print_stderr(size_t numItems, ... );
void _pt_print_stdout(size_t numItems, ... );

#define pt_print_stderr(...)           _pt_print_stderr( PP_NARG(__VA_ARGS__), __VA_ARGS__ )
#define pt_print_stdout(...)           _pt_print_stdout( PP_NARG(__VA_ARGS__), __VA_ARGS__ )

#define pt_print_stderrln(...)           _pt_print_stderr( PP_NARG(__VA_ARGS__) + 1, __VA_ARGS__, PT_NEWLINE )
#define pt_print_stdoutln(...)           _pt_print_stdout( PP_NARG(__VA_ARGS__) + 1, __VA_ARGS__ , PT_NEWLINE)


sized_ptr_t simple_ustoa(uint64_t value, char* buffer);
sized_ptr_t simple_stoa(int64_t value, char* buffer);

sized_ptr_t pt_format_string(size_t numItems, ... );

void pt_print_uint_ptr(void *ptr);
void pt_print_uint_sptr(sized_ptr_t sptr);

void pt_print_str_ptr(void *ptr);
void pt_print_str_sptr(sized_ptr_t sptr);

#endif
