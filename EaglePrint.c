/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EaglePrint.c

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
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdarg.h>
#include <string.h>
#include <threads.h>
#include <unistd.h>

#include "EagleTypes.h"

#include "EaglePrint.h"

#include "jemalloc_or_slow.h"

PrintableType PT_NEWLINE = { .itemType=PRINTABLE_ITEM_SIZED_PTR, .itemValue = (PrintableItemValue) { .asSizedPtr = (sized_ptr_t) { .ptrSize=1, .ptr="\n" } } };

void _default_print_to_stdout( void *extraData, sized_ptr_t data );
void _default_print_to_stderr( void *extraData, sized_ptr_t data );
sized_ptr_t _pt_format_string(size_t numItems, va_list args );


static PrintFunction DefaultClientOutputStd = { .extraData=NULL, .func = _default_print_to_stdout };
static PrintFunction DefaultClientOutputError = { .extraData=NULL, .func = _default_print_to_stderr };


_Thread_local PrintFunction * ClientOutputStd    = & DefaultClientOutputStd;
_Thread_local PrintFunction * ClientOutputError  = & DefaultClientOutputError;


void pt_register_client_output_std_handler( PrintFunction *newPrintFunction )
{
    ClientOutputStd = newPrintFunction;
}

void pt_register_client_output_err_handler( PrintFunction *newPrintFunction )
{
    ClientOutputError = newPrintFunction;
}


void _default_print_to_stdout(void *extraData, sized_ptr_t data)
{
    write( STDOUT_FILENO, data.ptr, data.ptrSize );
}

void _default_print_to_stderr(void *extraData, sized_ptr_t data)
{
    write( STDERR_FILENO, data.ptr, data.ptrSize );
}

void _pt_print_client_output(size_t numItems, ...)
{
    sized_ptr_t printableStr;

    va_list args;

    va_start(args, numItems);

    printableStr = _pt_format_string(numItems, args);

    ClientOutputStd->func( ClientOutputStd->extraData, printableStr );

    je_free( SIZED_PTR(printableStr) );


}

void _pt_print_client_error(size_t numItems, ...)
{
    sized_ptr_t printableStr;

    va_list args;

    va_start(args, numItems);

    printableStr = _pt_format_string(numItems, args);

    ClientOutputError->func( ClientOutputError->extraData, printableStr );

    je_free( SIZED_PTR(printableStr) );


}




PrintableType pt_create_cstr(char *value)
{
    PrintableType ret;

    ret.itemType = PRINTABLE_ITEM_CSTR;
    ret.itemValue.asCStr = value;

    return ret;
}

PrintableType pt_create_sized_ptr_t(sized_ptr_t value)
{
    PrintableType ret;

    ret.itemType = PRINTABLE_ITEM_SIZED_PTR;
    ret.itemValue.asSizedPtr = value;

    return ret;
}

PrintableType pt_create_int64(int64_t value)
{
    PrintableType ret;

    ret.itemType = PRINTABLE_ITEM_INT64;
    ret.itemValue.asInt64 = value;

    return ret;
}

PrintableType pt_create_uint64(uint64_t value)
{
    PrintableType ret;

    ret.itemType = PRINTABLE_ITEM_UINT64;
    ret.itemValue.asUint64 = value;

    return ret;
}

// All va_args must be PrintableType
void _pt_print_stderr(size_t numItems, ... )
{
    sized_ptr_t printableStr;

    va_list args;

    va_start(args, numItems);

    printableStr = _pt_format_string(numItems, args);

    write( STDERR_FILENO, SIZED_PTR(printableStr), SIZED_PTR_SIZE(printableStr));
    je_free( SIZED_PTR(printableStr) );

}

void _pt_print_stdout(size_t numItems, ... )
{
    sized_ptr_t printableStr;

    va_list args;

    va_start(args, numItems);

    printableStr = _pt_format_string(numItems, args);

    write( STDOUT_FILENO, SIZED_PTR(printableStr), SIZED_PTR_SIZE(printableStr));
    sized_ptr_t_free( SIZED_PTR(printableStr) );
}

sized_ptr_t simple_ustoa(uint64_t value, char* buffer)
{
    char *ptr = buffer + 32 - 1;

    do {
        *ptr-- = '0' + (value % 10);
        value /= 10;
    } while (value != 0);

    ptr++;

    return sized_ptr_t_create(ptr, 32 - (ptr - buffer));
}

sized_ptr_t simple_stoa(int64_t value, char* buffer)
{
    char *ptr = buffer + 32 - 1;

    // 1 if signed, 0 if unsigned
    uint64_t signBitTo1 = ((uint64_t)value) >> 63;

    // Clear sign, we will apply later
    value = (value ^ (value >> 63)) - (value >> 63 );

    do {
        *ptr-- = '0' + (value % 10);
        value /= 10;
    } while (value != 0);

    // hahaha
    *ptr = (char)('-' * signBitTo1);

    // no branches
    ptr += signBitTo1 ^ 1;

    return sized_ptr_t_create(ptr, 32 - (ptr - buffer));
}


sized_ptr_t _pt_format_string(size_t numItems, va_list args )
{
    PrintableType printItems[numItems];

    size_t totalSize = 0;

    for(size_t i=0; i < numItems; i++ )
    {
        printItems[i] = va_arg(args, PrintableType);

        switch( printItems[i].itemType )
        {
            case PRINTABLE_ITEM_CSTR:
            {
                // convert cstr to sized ptr so we only have to strlen once... this is the only strlen in the project :'(
                char *oldValue;
                sized_ptr_t newValue;

                oldValue = printItems[i].itemValue.asCStr;
                newValue = sized_ptr_t_create(oldValue, strlen(oldValue));
                printItems[i].itemValue.asSizedPtr = newValue;
                printItems[i].itemType = PRINTABLE_ITEM_SIZED_PTR;

                totalSize += SIZED_PTR_SIZE(newValue);
                break;
            }

            case PRINTABLE_ITEM_SIZED_PTR:
            {
                // Already in printItems
                totalSize += SIZED_PTR_SIZE( printItems[i].itemValue.asSizedPtr );
                break;
            }

            case PRINTABLE_ITEM_UINT64:
            {

                uint64_t oldUintValue;
                sized_ptr_t newUintValue;

//                char *newUintStr;
                char *newUintStr;
                newUintStr = alloca(33);
                newUintStr[32] = '\0';

                oldUintValue = printItems[i].itemValue.asUint64;
                newUintValue = simple_ustoa( oldUintValue, newUintStr );

                printItems[i].itemValue.asSizedPtr = newUintValue;
                printItems[i].itemType = PRINTABLE_ITEM_SIZED_PTR;

                totalSize += SIZED_PTR_SIZE(newUintValue);

                break;
            }

            case PRINTABLE_ITEM_INT64:
            {

                int64_t oldIntValue;
                sized_ptr_t newIntValue;

                char *newIntStr;

                newIntStr = alloca(33);
                newIntStr[32] = '\0';

                oldIntValue = printItems[i].itemValue.asInt64;

                newIntValue = simple_stoa( oldIntValue, newIntStr );

                printItems[i].itemValue.asSizedPtr = newIntValue;
                printItems[i].itemType = PRINTABLE_ITEM_SIZED_PTR;

                totalSize += SIZED_PTR_SIZE(newIntValue);

                break;
            }

        } // switch
    } // loop over each arg

    va_end(args);

    char *retStr;
    char *curRetStrPtr;

    retStr = je_malloc( sizeof(char) * (totalSize + 1) );
    curRetStrPtr = retStr;

    for ( size_t i=0; i < numItems; i++ )
    {
        sized_ptr_t thisPart = printItems[i].itemValue.asSizedPtr;
        size_t      thisPartSize = SIZED_PTR_SIZE(thisPart);

        memcpy( curRetStrPtr, SIZED_PTR(thisPart), thisPartSize );
        curRetStrPtr += thisPartSize;
    }

    *curRetStrPtr = '\0';

    return sized_ptr_t_create(retStr, totalSize);
}

sized_ptr_t pt_format_string(size_t numItems, ... )
{
    va_list args;

    va_start(args, numItems);

    return _pt_format_string(numItems, args);
}

// FUNCTIONS FOR USE INSIDE GDB, NOT CODE:

void pt_print_uint_sptr(sized_ptr_t sptr)
{
    pt_print_stdoutln(1, PT_UINT64( * SIZED_PTR_AS(sptr, uint64_t *) ) );
}

void pt_print_uint_ptr(void *ptr)
{
    pt_print_stdoutln(1, PT_UINT64( *((uint64_t *)ptr) ) );
}

void pt_print_str_ptr(void *ptr)
{
    pt_print_stdoutln(1, (char*)ptr );
}

void pt_print_str_sptr(sized_ptr_t sptr)
{
    pt_print_stdoutln(1, PT_SIZED_PTR(sptr));
}
// vim: set ts=4 st=4 sw=4 expandtab :
