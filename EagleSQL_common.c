/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleSQL_common.c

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

    EagleSQL_common - The common core of the Eagle SQL engine.

        This handles all the parsing of SQL into types that Eagle can use, many of the rules of validation, printing results, etc.

        It is used both by the combined client eagle_sql_cli and EagleServer.

        SQL-stuff should go here, and anything client-side parsing should go here (even though we parse server side)


        Much of this code could use a rewrite, a lot of it is copied-and-pasted around, and a lot of it has changed or been partially refactored throughout development.
        
        It is efficient and performs fine, doesn't show up in profiling at all... but is a bit of a pain to maintain. Uses a ton of gotos and long methods, and weird unpredictable methods.

        Coding style is kinda mixed in this file as well, just because I was so used to camel case function names like parseSomething(). 

        But it does the job very well! Commands are parsed and a common execute**Prefix** command is issued. 

        
      Eventually I plan on designing and implemnting a semi programming language as an extension of SQL, which will be referenced here... something that can do basic determinstic actions off results returned,
        so drivers can be automated instead of a servlet doing "fetch values.... update values....... do this... do that..." just do it all within the engine.


    Used by EagleServer.c and eagle_sql_cli.c and probably by proxy on other EagleServer* and EagleSQL* functions

**********************************************************************************/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <ctype.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <errno.h>
#include <stdbool.h>
#include <signal.h>

#include "EagleTypes.h"
#include "EagleSort.h"

#include "EagleFortunes.h"

#include "EagleSQL.h"

#include "EagleSet.h"
#include "HashMap.h"

#include "EagleDB.h"
#include "EagleGlobal.h"

#include "EagleFilter.h"
#include "EagleQueryComponent.h"
#include "EagleJoin.h"

#include "jemalloc_or_slow.h"

#include "EaglePrint.h"

#include "EaglePrint.h"

#include "EagleServer.h"

#include "EagleSQL_common.h"

#include "EagleSchema.h"

//#define USE_THREADS 1

#ifdef USE_THREADS

  #define NUM_THREADS 8
  #include <ThreadPool.h>

#endif

#include "EagleDatabaseStore.h"

#define SHOW_RECORD_ID_AFTER_INSERT 0

#define MAX_NUM_JOINS 8
#define MAX_NUM_TABLES (MAX_NUM_JOINS + 1)

bool PRINT_NUM_ROWS_RETURNED = true;

// Database file name
char *LOADED_DB_FILENAME = NULL;

bool DID_ANY_WRITES = false;

static _Atomic uint32_t NUM_WRITERS_ACTIVE = 0;


PrintFunction PRINT_FUNCTION_NULL = { .func=NULL, .extraData=NULL };

typedef struct
{
    EagleSearchResult *searchResult;
    EagleSchema_Field_Type *fieldTypes;

} EagleSearchResult_Stored;

sized_ptr_t read_file(char *filename);
void * big_buffer_alloc(char **bigBufferPtr, size_t size);

static int executeSelect(EagleDB *db, sized_ptr_t cmd, char **bigBuffer, EagleSearchResult_Stored *storeSearchResult, bool printResults);
static int executeInclude(EagleDB *db, sized_ptr_t cmd, char **bigBuffer);
int executeCommand(EagleDB *db, sized_ptr_t cmd, char **bigBuffer);


static void handle_write_command_entry( void );

static EagleSchema_Field_Type parseFieldTypeFromStr( sized_ptr_t fieldTypeStr, bool *outSuccess );

// Resolves table aliases
static bool _populate_field_component_field_hashed_use_table( EagleQueryComponent_Field_Hashed *hashedFieldComponentPtr, const uint64_t *tableNameFastHashes, const uint64_t *tableAliasFastHashes, uint32_t numTables );

// Value parsing
static int parse_quoted_value(const char **cursor, sized_ptr_t *outSizedPtr, char **bigBuffer);
static int parse_unquoted_value(const char **cursor, uint64_t *outNumber, bool *isNull, EagleSchema_Field_Type *outFieldType);
static int parse_numeric_value(const char **cursor, uint64_t *outNumber, EagleSchema_Field_Type *outFieldType);
static int parse_calculation(const char **cursor, EagleQueryComponent originComponent, char *originComponentStart, EagleQueryComponent *outComponent, bool *outDidParseAsCalculation, char **bigBuffer);

static void handle_write_command_entry( void )
{
    DID_ANY_WRITES = true;

    eagledb_global_spin_until_writes_allowed();

    atomic_fetch_add( & NUM_WRITERS_ACTIVE, 1 );

}

static void handle_write_command_exit( void )
{

    atomic_fetch_sub( & NUM_WRITERS_ACTIVE, 1 );
}

static void set_db_readonly_drain_writers( void )
{
    eagledb_global_set_global_readonly(); // This will call the handler, if installed

    DID_ANY_WRITES = true;

}

void eaglesql_drain_writers( void )
{
    _Atomic uint32_t numWriters;
    do
    {
        usleep ( 1000 );

        numWriters = NUM_WRITERS_ACTIVE;

    } while ( numWriters > 0 );

}

static void set_db_rw( void )
{
    eagledb_global_set_global_rw();
}

/* -------------------------------------------------------------------------- */
/* Small helpers                                                              */
/* -------------------------------------------------------------------------- */

static size_t find_uint64_in_list8(uint64_t needle, uint64_t *haystack, size_t numItems, bool *outDidFind)
{
    bool didFind = false;

    size_t retIdx = 0;


    for ( size_t idx=0 ; idx < numItems; idx++ )
    {
        if ( haystack[idx] == needle)
        {
            didFind = true;
            retIdx = idx;
            break;
        }
    }

    *outDidFind = didFind;

    return retIdx;
}

static bool does_uint64_list_contain(uint64_t needle, uint64_t *haystack, size_t numItems)
{
    bool didFind = false;


    for ( size_t idx=0 ; idx < numItems; idx++ )
    {
        if ( haystack[idx] == needle)
        {
            return true;
        }
    }

    return false;
}

static void skipWhitespace(const char **cursor)
{
    const char *curCursor = *cursor;

    while (isspace((unsigned char)*curCursor)) {
        (curCursor)++;
    }

    if ( curCursor[0] == '-' && curCursor[1] == '-' )
    {
        while( *curCursor != '\0' )
            (curCursor++);

        skipWhitespace(&curCursor);
    }


    *cursor = curCursor;

}

// TODO: Make these use sized_ptr_t to avoid strlen
static int matchKeyword(const char **cursor, const char *keyword)
{
    const char *start;
    size_t len;

    skipWhitespace(cursor);
    start = *cursor;
    len = strlen(keyword);

    if (    strncasecmp(start, keyword, len) == 0 &&
            (start[len] == '\0' || !isalnum((unsigned char)start[len]))
       )
    {
        *cursor = start + len;
        return 1;
    }
    return 0;
}

static int isNextKeyword(const char *cursor, const char *keyword)
{
    const char *start;
    size_t len;

    skipWhitespace( & cursor);
    start = cursor;
    len = strlen(keyword);

    if (
            strncasecmp(start, keyword, len) == 0 &&
            (start[len] == '\0' || !isalnum((unsigned char)start[len]))
        )
    {
        return 1;
    }
    return 0;

}

static int matchChar(const char **cursor, char c)
{
    skipWhitespace(cursor);
    if (**cursor == c) {
        (*cursor)++;
        return 1;
    }
    return 0;
}

#if 0 // SHUT UP! I'M SO TIRED OF THIS WARNING. I'LL USE THE FUNCTION WHEN I WANT TO USE IT!!!
static int isNextChar(const char *cursor, char c)
{
    skipWhitespace(&cursor);
    if (*cursor == c) {
        return 1;
    }
    return 0;
}
#endif

// TODO: Support more than 1 item
static void handle_free_these_after_query(sized_ptr_t_list freeTheseAfterQuery)
{
    if ( ! SIZED_PTR_LIST_IS_NULL( freeTheseAfterQuery ) )
    {
        size_t numToFree;
        numToFree = SIZED_PTR_LIST_SIZE(freeTheseAfterQuery);
        for ( size_t i=0; i < numToFree; i++ )
        {
            je_free( SIZED_PTR_LIST_ITEM_PTR(freeTheseAfterQuery, i) );
        }
        je_free( SIZED_PTR_LIST_ALL( freeTheseAfterQuery ) );
    }

}

static sized_ptr_t parseIdentifier(const char **cursor)
{

    const char *start;
    sized_ptr_t ret;

    skipWhitespace(cursor);
    start = *cursor;

    if (!isalpha((unsigned char)*start) && *start != '_') {
        return SIZED_PTR_NULL;
    }

    while (isalnum((unsigned char)**cursor) || **cursor == '_') {
        (*cursor)++;
    }

    ret = sized_ptr_t_create( (char*)start, (size_t)(*cursor - start)) ;
    sized_ptr_t_convert_tolowercase(ret);

    return ret;
}


static EagleQueryComponent parseQueryComponent(const char **cursor, sized_ptr_t defaultTableName, bool tryParseCalculation, bool *isSuccessPtr, char **bigBuffer)
{

    EagleQueryComponent fieldComponent;

    fieldComponent.componentType = EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED;

    const char *start;
    const char *curCursor;

    sized_ptr_t part1;
    sized_ptr_t part2;

    skipWhitespace(cursor);
    start = *cursor;
    curCursor = start;

    bool calculationExpressionPossible;

    calculationExpressionPossible = true;

    if ( unlikely(*start == '\'' || *start == '"') )
    {
        // Parse a constant string
        sized_ptr_t quotedStringValue;

        if ( ! parse_quoted_value( cursor, &quotedStringValue, bigBuffer ) )
        {
            pt_print_client_errorln( PT_STATSTR("Failed to post quoted string (missing end quote?). Around:\n\t"), PT_CSTR(start) );
            goto __fail;
        }

        // If it's a string, it can only be a constant for now. No string functions, yet.

        *isSuccessPtr = true;
        return eagle_query_component_constant_create( quotedStringValue, EAGLE_SCHEMA_FIELD_TYPE_BYTES );
    }
    // TODO: We need to check the length of start here so we don't read past the provided buffer
    else if ( isdigit(*start) || (*start == '-' && (isdigit(start[1]) ) ) || (*start == '.' && isdigit(start[1]) ) ) // TODO: Or it starts with '.' when we add FLOAT, or starts with - when negative
    {
        EagleSchema_Field_Type numFieldType;

        uint64_t *tmpIntStorage;
        tmpIntStorage = big_buffer_alloc( bigBuffer, sizeof(uint64_t) ); // TODO: Handle negative numbers

        if ( ! parse_numeric_value( cursor, tmpIntStorage, &numFieldType ) )
        {
            pt_print_client_errorln( PT_STATSTR("Failed to process numeric value, around:\n\t"), PT_CSTR(start) );
            goto __fail;
        }

        *isSuccessPtr = true;

        EagleQueryComponent constantComponent;
        constantComponent = eagle_query_component_constant_create( sized_ptr_t_create( tmpIntStorage, sizeof(uint64_t) ), numFieldType );

        if ( likely(tryParseCalculation ))
        {

            EagleQueryComponent calculationComponent;
            bool didParseAsCalculation;

            if ( ! parse_calculation ( cursor, constantComponent, start, &calculationComponent, & didParseAsCalculation, bigBuffer ) )
            {
                pt_print_client_errorln( PT_STATSTR("Failed to parse calculation around:\n\t"), PT_CSTR(start));
                goto __fail;
            }

            // cursor got modified already

            if ( didParseAsCalculation )
                return calculationComponent;
            else
                return constantComponent;

        }
        else
        {
            return constantComponent;
        }

    }


    if ( unlikely(!isalpha((unsigned char)*start) && *start != '_'))
    {
        goto __fail;
    }

    while (isalnum((unsigned char)*curCursor) || *curCursor == '_')
    {
        (curCursor)++;
    }



    // Check if we have a function like MAX(name) applied
    size_t firstLen = (size_t)(curCursor - start);

    while( isspace(*curCursor) )
        (curCursor)++;

    part1 = sized_ptr_t_create( (char*)start, firstLen);

    char *innerStart;

    if ( likely( *curCursor != '(' ) )
    {
        innerStart = start;

        // No function applied, return what we have
        sized_ptr_t_convert_tolowercase(part1);

        // Check if a table name is provided
        if ( matchChar(& curCursor, '.' ) )
        {
            part2 = parseIdentifier( &curCursor );

            if ( SIZED_PTR_IS_NULL(part2 ) )
            {
                pt_print_client_error(
                    PT_STATSTR("PARSE ERROR: Trailing . after component "),
                    PT_SIZED_PTR(part1),
                    " . Missing tableName.fieldName ?\n");

                goto __fail;
            }

            fieldComponent = eagle_query_component_field_hashed_create_from_sptrs(part1, part2, EAGLE_QUERY_COMPONENT_FIELD_NORMAL);
            /*
            *isSuccessPtr = true;

            *cursor = curCursor;

            return fieldComponent;
            */
        }
        else
        {
            // Otherwise, null it and we will fill later.

            fieldComponent = eagle_query_component_field_hashed_create_from_sptrs(defaultTableName, part1, EAGLE_QUERY_COMPONENT_FIELD_NORMAL);
            /*
            *isSuccessPtr = true;

            *cursor = curCursor;

            return fieldComponent;
            */
        }
        if ( ! tryParseCalculation )
        {
            *isSuccessPtr = true;
            *cursor = curCursor;

            return fieldComponent;
        }


        // Check if we can continue onto a calculation
        EagleQueryComponent calculationComponent;
        bool didParseAsCalculation;

        if ( ! parse_calculation ( &curCursor, fieldComponent, innerStart, &calculationComponent, & didParseAsCalculation, bigBuffer ) )
        {
            pt_print_client_errorln( PT_STATSTR("Failed to parse calculation around:\n\t"), PT_CSTR(innerStart));
            goto __fail;
        }

        *isSuccessPtr = true;
        *cursor = curCursor;

        if ( didParseAsCalculation )
            return calculationComponent;
        else
            return fieldComponent;

    }
    else
        innerStart = & start[firstLen + 1 ];


    // Otherwise, we have to apply an aggregate function
    EagleQueryComponent_Field_AggregateType aggregateType;

    aggregateType = EAGLE_QUERY_COMPONENT_FIELD_NORMAL;

    curCursor++;

    if ( strncasecmp(start, "COUNT", firstLen ) == 0 )
    {
        aggregateType = EAGLE_QUERY_COMPONENT_FIELD_COUNT;

#if 0
        if ( matchChar(&curCursor, '*') )
        {

            if ( ! matchChar(&curCursor, ')' ) )
            {
                *cursor = curCursor;
                fputs( "Failed to find end paren ')' in COUNT(*", stderr);
                return SIZED_PTR_NULL;
            }
            // force * because we only allow it here
            return sized_ptr_t_create( "*", 1);
        }
#endif
    }
    else if ( strncasecmp(start, "MIN", firstLen) == 0 )
    {
        aggregateType = EAGLE_QUERY_COMPONENT_FIELD_MIN;
    }
    else if ( strncasecmp(start, "MAX", firstLen) == 0 )
    {
        aggregateType = EAGLE_QUERY_COMPONENT_FIELD_MAX;
    }
    else if ( strncasecmp(start, "AVG", firstLen) == 0 )
    {
        aggregateType = EAGLE_QUERY_COMPONENT_FIELD_AVG;
    }
    else if ( strncasecmp(start, "SUM", firstLen) == 0 )
    {
        aggregateType = EAGLE_QUERY_COMPONENT_FIELD_SUM;
    }
    else
    {
        pt_print_client_error(
            PT_STATSTR("PARSE ERROR: Unknown aggregate function: '"),
            PT_SIZED_PTR(part1),
            PT_STATSTR("' in query component.\n")
        );
        goto __fail;
    }

    // TODO: We need to check for digits and strings here as well
    sized_ptr_t aggregateFunctionName;
    bool isStar = false;

    aggregateFunctionName = part1;

    if ( matchChar( &curCursor, '*') )
    {
        part1 = sized_ptr_t_create("*", 1);
        isStar = true;
    }
    else
    {
        part1 = parseIdentifier(&curCursor);

        if ( SIZED_PTR_IS_NULL(part1) )
        {
            pt_print_client_error(
                PT_STATSTR("PARSE ERROR: Failed to extract first part of select component within aggregate function: "),
                PT_SIZED_PTR(aggregateFunctionName),
                PT_STATSTR("\n")
            );
            goto __fail;
        }
    }

    if ( matchChar( &curCursor, '.') )
    {
        if ( isStar )
        {
            pt_print_client_error(
                PT_STATSTR("PARSE ERROR: Got invalid '*.' as aggregate value.\n")
            );
            goto __fail;
        }
        // parse a table name
        part2 = parseIdentifier(&curCursor);
        if ( SIZED_PTR_IS_NULL(part2) )
        {
            pt_print_client_error(
                PT_STATSTR("PARSE ERROR: Missing field name after the . in select component aggregate function '"),
                PT_SIZED_PTR(aggregateFunctionName),
                PT_STATSTR("' !\n")
            );
            goto __fail;
        }

        fieldComponent = eagle_query_component_field_hashed_create_from_sptrs(part1, part2, aggregateType);
    }
    else
    {
        fieldComponent = eagle_query_component_field_hashed_create_from_sptrs( defaultTableName, part1, aggregateType);
    }



    if ( ! matchChar(&curCursor, ')' ) )
    {
        // There is either no close, or at least 2 calculation tokens present here.

        if ( tryParseCalculation )
        {

            EagleQueryComponent calculationComponent;
            bool didParseAsCalculation;

            if ( ! parse_calculation ( &curCursor, fieldComponent, innerStart, &calculationComponent, & didParseAsCalculation, bigBuffer ) )
            {
                pt_print_client_errorln( PT_STATSTR("Failed to parse calculation around:\n\t"), PT_CSTR(start));
                goto __fail;
            }

            if ( didParseAsCalculation )
            {
                calculationComponent.asCalculation.aggregateType = fieldComponent.asFieldHashed.aggregateType; // Copy the aggregate function off the first field

                if ( matchChar( &curCursor, ')' ) ) // check again that we closed the aggregate, otherwise we properly processed a calc but still invalid syntax
                {
                    *isSuccessPtr = true;
                    *cursor = curCursor;
                    return calculationComponent;
                }
            }

        }

        // TODO: Fix aggregates within calculations
        pt_print_client_error(
            PT_STATSTR("PARSE ERROR: Failed to find end paren ')' for aggregate function in in select component "),
            PT_SIZED_PTR( aggregateFunctionName ),
            PT_STATSTR("("),
            PT_SIZED_PTR( part1 ),
            PT_STATSTR("\n")
        );
        goto __fail;
    }

    *cursor = curCursor;
    *isSuccessPtr = true;

    return fieldComponent;

__fail:

    *cursor = curCursor;

    fieldComponent.componentType = 0;
    *isSuccessPtr = false;
    return fieldComponent;

}

static sized_ptr_t _recreate_quoted_value_unescaped(const char *start, size_t len, char quote, char **bigBuffer )
{
    char *output;

    output = big_buffer_alloc( bigBuffer, len );

    char prevCh;
    char curCh;

    prevCh = start[0];

    size_t destIdx = 1;
    size_t startIdx = 1;

    output[0] = prevCh;

    for ( startIdx = 1; startIdx < len; startIdx++ )
    {
        curCh = start[startIdx];

        if ( unlikely(curCh == quote ) )
        {
            if ( prevCh == quote )
            {
                prevCh = curCh;
                continue;
            }
        }

        output[ destIdx ++ ] = curCh;

        prevCh = curCh;
    }

    return (sized_ptr_t) { .ptr = output, .ptrSize = destIdx };

}

static int parse_quoted_value(const char **cursor, sized_ptr_t *outSizedPtr, char **bigBuffer)
{
    skipWhitespace(cursor);

    char *curCursor = (char*) *cursor;

    char quote = *curCursor;
    const char *start;
    size_t len = 0;

    (curCursor)++; // pass the quote char
    start = curCursor;

    bool hasQuoteEscape = false; // hack: Prefer the static string splitting unless we have to create a value

    while (*curCursor != '\0')
    {
        if ( *curCursor == quote )
        {
            if ( curCursor[1] == quote )
            {
                curCursor += 2;
                hasQuoteEscape = true;
                continue;
            }
            break;
        }
        (curCursor)++;
    }
    if (*curCursor != quote)
    {
        pt_print_client_error( PT_STATSTR("Unterminated string literal") );
        *cursor = curCursor;
        return 0;
    }

    if ( unlikely( hasQuoteEscape ) )
        *outSizedPtr = _recreate_quoted_value_unescaped( start, (size_t)(curCursor - start), quote, bigBuffer );
    else
        *outSizedPtr = sized_ptr_t_create( start, (size_t)(curCursor - start) );

    *cursor = curCursor + 1; // eat closing quote

    return 1;
}

static int parse_unquoted_value(const char **cursor, uint64_t *outNumber, bool *isNull, EagleSchema_Field_Type *outFieldType)
{
    skipWhitespace(cursor);

    if ( matchKeyword(cursor, "null") )
    {
        *isNull = true;
        *outFieldType = EAGLE_SCHEMA_FIELD_TYPE_NULL;
        return 1;
    }
    *isNull = false;


    char *end = NULL;

    char curCh;

    curCh = **cursor;

    errno = 0;
    if ( unlikely(curCh == '-'))
    {

        int64_t sval = strtoll(*cursor, &end, 10);
        if (end == *cursor || errno == ERANGE)
        {
            return 0;
        }

        if ( unlikely( *end == '.' ) )
        {
            goto _convert_double;
        }

        *outNumber   = (uint64_t)sval;
        *cursor      = end;
        *outFieldType = EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED;
        return 1;
    }
    else if ( unlikely(curCh == '.' ))
    {
        _convert_double:

        double dval = strtod(*cursor, &end);
        if (end == *cursor || errno == ERANGE)
        {
            return 0;
        }

        double *outNumberAsDouble = (double *)outNumber;
        *outNumberAsDouble = dval;

        *cursor      = end;
        *outFieldType = EAGLE_SCHEMA_FIELD_TYPE_FLOAT;
        return 1;
    }
    else
    {
        uint64_t uval = strtoull(*cursor, &end, 10);


        if (end == *cursor || errno == ERANGE)
        {
            return 0;
        }

        if ( unlikely( *end == '.' ) )
        {
            goto _convert_double;
        }

        *outNumber   = (uint64_t)uval;
        *cursor      = end;
        *outFieldType = EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED;
        return 1;
    }

}

static int parse_numeric_value(const char **cursor, uint64_t *outNumber, EagleSchema_Field_Type *outFieldType)
{
    skipWhitespace(cursor);

    char *end = NULL;

    char curCh;

    curCh = **cursor;

    errno = 0;
    if ( unlikely(curCh == '-'))
    {

        int64_t sval = strtoll(*cursor, &end, 10);
        if (end == *cursor || errno == ERANGE)
        {
            return 0;
        }

        if ( unlikely( *end == '.' ) )
        {
            goto _convert_double;
        }

        *outNumber   = (uint64_t)sval;
        *cursor      = end;
        *outFieldType = EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED;
        return 1;
    }
    else if (unlikely(curCh == '.') )
    {
        _convert_double:

        double dval = strtod(*cursor, &end);
        if (end == *cursor || errno == ERANGE)
        {
            return 0;
        }

        double *outNumberAsDouble = (double*) outNumber;

        *outNumberAsDouble   = dval;
        *cursor      = end;
        *outFieldType = EAGLE_SCHEMA_FIELD_TYPE_FLOAT;
        return 1;
    }
    else
    {
        unsigned long long val = strtoull(*cursor, &end, 10);


        if (end == *cursor || errno == ERANGE)
        {
            return 0;
        }

        if ( unlikely( *end == '.' ) )
        {
            goto _convert_double;
        }

        *outNumber   = (uint64_t)val;
        *cursor      = end;
        *outFieldType = EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED;
        return 1;
    }

}

static int parse_calculation(const char **cursor, EagleQueryComponent originComponent, char *originComponentStart, EagleQueryComponent *outComponent, bool *outDidParseAsCalculation, char **bigBuffer)
{

    bool isCalculationStillGoing;


    const char *tmpCursor = (char*) *cursor;

    skipWhitespace( & tmpCursor);

    // Short-circuit if we don't find an operation right away, so we don't waste memory.
    switch(*tmpCursor)
    {
        case '+':
        case '-':
        case '*':
        case '/':
            break;

        default:
            *outDidParseAsCalculation = false;
            return 1;
    }

    // Start on the stack sized by MAX_NUM_FIELDS, we will allocate on bigBuffer and copy when we know the real size
    range_span32 tmpFieldSpans[ MAX_NUM_FIELDS ];
    EagleQueryComponent_Field_Hashed tmpReferencedFields[ MAX_NUM_FIELDS ];

    size_t numReferencedFields = 0;

    // Check if our origin is a field reference, and if so start the chain
    if ( likely(originComponent.componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED ))
    {
        // Load our first range
        tmpFieldSpans[0] = range_span32_create( 0,  *cursor - originComponentStart );

        // Convert the field to a hashed field, and load it in
//        eagle_query_component_field_convert_to_hashed( & originComponent );

        tmpReferencedFields[0] = originComponent.asFieldHashed;

        numReferencedFields++;
    }


    size_t numElements;

    numElements = 1; // We have at least the origin, we need >=2 to be a valid calculation

    char *prevValidCursor;
    do
    {

        prevValidCursor = tmpCursor;

        isCalculationStillGoing = false;

        char nextOperation;

        skipWhitespace( & tmpCursor);

        nextOperation = *tmpCursor;

        switch( nextOperation )
        {
            case '+':
            case '-':
            case '/':
            case '*':
                // If we hit an operation
                isCalculationStillGoing = true;

                //Swallow the operation
                tmpCursor += 1;

                skipWhitespace ( &tmpCursor ); // Move past any whitespace before starting the span

                //Try to parse the next component

                char *componentStrStart; // Tag our start for the range

                componentStrStart = tmpCursor;

                EagleQueryComponent nextComponent;
                bool didParseNextComponent;

                nextComponent = parseQueryComponent( &tmpCursor, SIZED_PTR_NULL, false, &didParseNextComponent, bigBuffer );

                if ( likely(didParseNextComponent ) )
                {
                    if ( likely(nextComponent.componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED ))
                    {
                        // Load the next range
                        tmpFieldSpans[ numReferencedFields ] = range_span32_create( componentStrStart - originComponentStart, tmpCursor - originComponentStart );

                        // Convert the field to a hashed field, and load it in
//                        eagle_query_component_field_convert_to_hashed( & nextComponent );

                        tmpReferencedFields[ numReferencedFields ] = nextComponent.asFieldHashed;

                        numReferencedFields++;
                    }
                    numElements += 1;
                }
                else
                {
                    pt_print_client_errorln ( PT_STATSTR("Failed to parse necessary component after operation (+,-,*,/). Error is around:\n\t"), PT_CSTR(componentStrStart) );
                    *outDidParseAsCalculation = false;
                    return 0;
                }


                break;

            default:
                // Did not match an operation, we are done.
                isCalculationStillGoing = false;
                break;

        }

    } while ( isCalculationStillGoing );

    // We have completed scanning this member, let's see if it is a valid calculation or just a value

    if ( numElements < 2 )
    {
        *outDidParseAsCalculation = false;
        return 1;
    }

    // This is a calculation, copy our data and create our object.

    sized_ptr_t calcStr;

    calcStr = sized_ptr_t_create( originComponentStart, prevValidCursor - originComponentStart );

    EagleQueryComponent calculationComponent;


    calculationComponent = eagle_query_component_calculation_create( calcStr, EAGLE_QUERY_COMPONENT_FIELD_NORMAL );

    calculationComponent.asCalculation.numReferencedFields = numReferencedFields;

    if ( unlikely( numReferencedFields == 0 ) )
    {
        calculationComponent.asCalculation.referencedFields = NULL;
        calculationComponent.asCalculation.referencedFieldSpans = NULL;
    }
    else
    {
        // Allocate off bigbuffer and create our objects

        calculationComponent.asCalculation.referencedFields = big_buffer_alloc( bigBuffer, sizeof(EagleQueryComponent_Field_Hashed ) * numReferencedFields );
        calculationComponent.asCalculation.referencedFieldSpans = big_buffer_alloc( bigBuffer, sizeof(range_span32) * numReferencedFields );
        calculationComponent.asCalculation.referencedFieldTypes = big_buffer_alloc( bigBuffer, align_size64( sizeof(EagleSchema_Field_Type) * numReferencedFields) );

        memcpy ( calculationComponent.asCalculation.referencedFields, tmpReferencedFields, sizeof(EagleQueryComponent_Field_Hashed) * numReferencedFields );
        memcpy ( calculationComponent.asCalculation.referencedFieldSpans, tmpFieldSpans, sizeof(range_span32) * numReferencedFields );

        // Zero all field types for now, we will fill them in later when we are sure of the table name situation
        memset( calculationComponent.asCalculation.referencedFieldTypes, 0x0, align_size64( sizeof(EagleSchema_Field_Type) * numReferencedFields) );

    }

    *outComponent = calculationComponent;
    *outDidParseAsCalculation = true;

    // Update the cursor since we moved to new valid position
    *cursor = tmpCursor;

    return 1;
}

/* Map a comparison operator token to the Eagle enum.  Advances cursor. */
static int parseComparisonOp(const char **cursor, EagleFilter_Comparison_Operation_Type *outOp)
{
    skipWhitespace(cursor);

    char *tmpCursor = (char*) *cursor;

    if ((tmpCursor)[0] == '<' && (tmpCursor)[1] == '>') {
        *outOp = EAGLEFILTER_COMPARISON_OPERATION_NOTEQUALS;
        *cursor += 2;
        return 1;
    }
    if ((tmpCursor)[0] == '<' && (tmpCursor)[1] == '=') {
        *outOp = EAGLEFILTER_COMPARISON_OPERATION_LTE;
        *cursor += 2;
        return 1;
    }
    if ((tmpCursor)[0] == '>' && (tmpCursor)[1] == '=') {
        *outOp = EAGLEFILTER_COMPARISON_OPERATION_GTE;
        *cursor += 2;
        return 1;
    }
    if ((tmpCursor)[0] == '<') {
        *outOp = EAGLEFILTER_COMPARISON_OPERATION_LT;
        *cursor += 1;
        return 1;
    }
    if ((tmpCursor)[0] == '>') {
        *outOp = EAGLEFILTER_COMPARISON_OPERATION_GT;
        *cursor += 1;
        return 1;
    }
    if ((tmpCursor)[0] == '=') { // TODO: I think we can just do "IS NULL" here instead of out-of-band
        *outOp = EAGLEFILTER_COMPARISON_OPERATION_EQUALS;
        *cursor += 1;
        return 1;
    }

    if ( matchKeyword(cursor, "LIKE" ) )
    {
        *outOp = EAGLEFILTER_COMPARISON_OPERATION_LIKE;
        return 1;
    }


    if ( matchKeyword(cursor, "IN" ) )
    {
        *outOp = EAGLEFILTER_COMPARISON_OPERATION_IN;
        return 1;
    }


    if ( matchKeyword(cursor, "NOT" ) )
    {
        if ( matchKeyword(cursor, "LIKE") )
        {
            *outOp = EAGLEFILTER_COMPARISON_OPERATION_NOTLIKE;
            return 1;
        }

        else if ( matchKeyword(cursor, "IN") )
        {
            *outOp = EAGLEFILTER_COMPARISON_OPERATION_NOTIN;
            return 1;
        }
    }

    // TODO: Add IS NULL and IS NOT NULL

    return 0;
}


static inline EagleFilter makeComparison(EagleFilter_Comparison_Operation_Type op,
               sized_ptr_t tableName,
               sized_ptr_t fieldName,
               EagleSchema_Field_Type fieldType,
               sized_ptr_t rightValue,
               uint64_t *numberStorage,

               uint64_t *tableNameFastHashes,
               uint64_t *tableAliasFastHashes,
               uint32_t numTables,

               bool     *outFoundTable
)
{

    // If we have a number type, throw it in a sized_ptr container. Otherwise, it is already the container
    if ( fieldType != EAGLE_SCHEMA_FIELD_TYPE_BYTES && fieldType != EAGLE_SCHEMA_FIELD_TYPE_NULL )
    {
        rightValue = sized_ptr_t_create( numberStorage, sizeof(uint64_t) );
    }

    EagleQueryComponent leftSide;

    leftSide = eagle_query_component_field_hashed_create_from_sptrs( tableName, fieldName, EAGLE_QUERY_COMPONENT_FIELD_NORMAL);

    *outFoundTable = _populate_field_component_field_hashed_use_table( & leftSide.asFieldHashed, tableNameFastHashes, tableAliasFastHashes, numTables );

/*    bool foundTable =  _populate_field_component_field_hashed_use_table( & nextFieldComponent.asFieldHashed, tableAliasFastHashes, tableNameFastHashes, numJoins + 1 );

    if ( unlikely(!foundTable ) )
    {
        goto _fail;
    }
*/

    return eaglefilter_comparison_create(
        op,
        leftSide,
        eagle_query_component_constant_create( rightValue, fieldType )
    );
}


EagleSearchResult_Stored runSubQueryAtCursor(EagleDB *db, const char **cursor, char **bigBuffer, bool *outSuccess)
{
    char *tmpCursor = (char*)*cursor; // don't move our current cursor


    // We have a subquery, so find the closing paren and set it to NULL so we can
    //  cleanly pass it into executeSelect
    size_t parenLevel = 1;

    EagleSearchResult_Stored storedResult = {0};

    EagleSearchResult *selectResult;

    // TODO: Make sure we are not in a string
    while( 1 )
    {

        switch( *tmpCursor )
        {
            case 0:
            {
                pt_print_client_error(PT_STATSTR("Failed to find closing paren for subquery ( SELECT\n"));
                *outSuccess = false;
                return storedResult;
                break;
            }
            case '(':
                parenLevel++;
                break;

            case ')':
                parenLevel--;
                if ( parenLevel == 0 )
                {
                    *tmpCursor = '\0';
                    goto __after_null_loop;
                }
                break;
        }
        (tmpCursor)++;
    } // while(1)

    __after_null_loop:


    int executeSuccess;

    executeSuccess = executeSelect(db, sized_ptr_t_create((char*) *cursor, tmpCursor - *cursor), bigBuffer, &storedResult, false);

    if ( unlikely( ! executeSuccess ) )
    {
        *outSuccess = false;
        return storedResult;
    }

    // Revert our temporary null, and move cursor past the subselect
    *tmpCursor = ')';
    *cursor = tmpCursor + 1;


    *outSuccess = true;

    return storedResult;
}


size_t peekahead_get_group_size( char *tmpCursor, bool *outFoundEndParen )
{
    size_t numValuesInList = 0;

    char inString = 0;
    bool foundEndParen = false;

    while( 1 )
    {
        char thisChar = *tmpCursor;

        switch( thisChar )
        {
            case '\0':
                goto __after_end_paren_search;
                break;
            case '\'':
            case '\"':
            {
                if ( !inString )
                {
                    inString = thisChar;
                    tmpCursor++;
                    break;
                }
                else if ( inString == thisChar )
                {
                    inString = 0;
                    tmpCursor++;
                    break;
                }
                tmpCursor++;
                break;

            }
            case '\\':
            {
                if ( !inString )
                {
                    // TODO: Warn that there is a rogue escape character outside the string?
                    goto __after_end_paren_search;
                    break;
                }

                tmpCursor++;

                thisChar = *tmpCursor;
                if ( thisChar == '\0' ) // ensure \\ at the end of the line doesn't cause read past the end
                    goto __after_end_paren_search;

                tmpCursor++;

                break;
            }
            case ',':
            {
                if ( ! inString )
                {
                    numValuesInList++;
                }

                tmpCursor++;

                break;
            }
            // TODO: Handle a grouping ( ) without matching the first )... meaningless, but complete.
            case ')':
            {
                if ( !inString )
                {
                    numValuesInList++;
                    foundEndParen = true;
                    goto __after_end_paren_search;
                    break;
                }

                tmpCursor++;
                break;
            }

            default:
            {
                tmpCursor++;
                break;
            }

        }
    }

    __after_end_paren_search:

    *outFoundEndParen = foundEndParen;

    return numValuesInList;

}

// TODO: Pass tableNameFastHash and use it instead of rehashing tableName for every case?
static EagleFilter* parse_where_expression(EagleDB *db, const char **cursor, sized_ptr_t defaultTableName, uint64_t *tableNameFastHashes, uint64_t *tableAliasFastHashes, uint32_t numTables,
                                            EagleQueryComponent_List selectComponentsList, uint64_t *componentAliases, 
                                            bool *success, char **bigBuffer, sized_ptr_t_list *freeTheseAfterQuery)
{
    EagleFilter *rootGroup;

    EagleFilter_Merge_Type currentMergeTypeLeft;


    EagleFilter *groupStack[32];
    EagleFilter_Merge_Type mergeTypeLeftStack[32];
    size_t      stackLevel;

    stackLevel = 0;

    currentMergeTypeLeft = EAGLEFILTER_MERGE_TYPE_NONE;
    mergeTypeLeftStack[0] = EAGLEFILTER_MERGE_TYPE_NONE;


    rootGroup = big_buffer_alloc(bigBuffer, sizeof(EagleFilter));
    *rootGroup = eaglefilter_group_create();
    rootGroup->group.groupMembers = big_buffer_alloc(bigBuffer, sizeof(EagleFilter_Group_Member) * 16);

    groupStack[0] = rootGroup;

    //printf("Parsing where from: %s\n", *cursor);

    // Eat the paren if it is there
    skipWhitespace(cursor);
    //printf("Parsing AFTER ( : %s\n", *cursor);

    EagleFilter *curGroup;

    bool foundTable;

    size_t numFields;

    numFields = EAGLE_QUERY_COMPONENT_LIST_SIZE( selectComponentsList );

    do
    {
    __where_loop_start:

        curGroup = groupStack[stackLevel];

        skipWhitespace(cursor);

        if ( **cursor ==  '(')
        {
            // Opening a new group
            *cursor += 1;

            do
            {
                stackLevel += 1;
                mergeTypeLeftStack[stackLevel] = currentMergeTypeLeft;

                curGroup = big_buffer_alloc(bigBuffer, sizeof(EagleFilter));
                *curGroup = eaglefilter_group_create();
                curGroup->group.groupMembers = big_buffer_alloc(bigBuffer, sizeof(EagleFilter_Group_Member) * 16);

                groupStack[stackLevel] = curGroup;

            } while ( matchChar(cursor, '(') );

            continue;
        }
        else if ( **cursor == ')' )
        {
            // Closing a group
            *cursor += 1;

            do
            {

                if ( unlikely(stackLevel == 0 ) )
                {
                    pt_print_client_error(PT_STATSTR( "Closed a WHERE group ')' which doesn't exist!\n"));
                    goto _fail;
                }

                eaglefilter_group_append( groupStack[stackLevel - 1], mergeTypeLeftStack[stackLevel], * groupStack[stackLevel] );

                stackLevel -= 1;

                // Check if we have more conditionals to process
                if ( matchKeyword(cursor, "AND") )
                {
                    currentMergeTypeLeft = EAGLEFILTER_MERGE_TYPE_AND;
                    goto __where_loop_start;
                }
                else if ( matchKeyword(cursor, "OR" ) )
                {
                    currentMergeTypeLeft = EAGLEFILTER_MERGE_TYPE_OR;
                    goto __where_loop_start;
                }
                else
                {
                    // No more conditionals to process

                    // Check if we are done with the where
                    if ( stackLevel == 0 )
                        goto __after_loop;

                    if( **cursor == ';' || **cursor == '\0' )
                    {
                        pt_print_client_error(PT_STATSTR( "WHERE clause ended, but still " ), PT_UINT64(stackLevel), PT_STATSTR(" open groups! Missing ')' ?\n"));
                        goto _fail;
                    }
                }

            } while( matchChar(cursor, ')') );

        }
        // No group work, process a comparson


        EagleFilter thisFilter = { .filterType=0 };

        sized_ptr_t fieldName;

        EagleFilter_Comparison_Operation_Type op;

        sized_ptr_t strVal;

        sized_ptr_t *inGroupMembers;

        /* comparison: [table.]field op ( constant | [table.]field )
         * Qualified names are required for cross-table ON clauses.
         */
        sized_ptr_t leftTableName;

        fieldName = parseIdentifier(cursor);
        if ( unlikely(SIZED_PTR_IS_NULL(fieldName)) )
        {
            pt_print_client_error(PT_STATSTR( "Expected field name in comparison. At: " ), PT_CSTR(*cursor), PT_STATSTR("\n"));
            goto _fail;
        }

        if (matchChar(cursor, '.'))
        {
            leftTableName = fieldName;
            fieldName = parseIdentifier(cursor);

            if ( unlikely(SIZED_PTR_IS_NULL(fieldName)) )
            {
                pt_print_client_error(PT_STATSTR( "Expected field name after table. on left-hand side\n"));
                goto _fail;
            }
        }
        else
        {

            if ( componentAliases != NULL )
            {
                size_t aliasedComponentIdx;
                bool didMatchAlias;

                uint64_t fieldNameFastHash;

                fieldNameFastHash = FAST_HASH_FUNC_SPTR( fieldName );

                aliasedComponentIdx = find_uint64_in_list8( fieldNameFastHash, componentAliases, numFields, &didMatchAlias );

                if ( didMatchAlias )
                {
                    /* We hit a valid alias, inherit the alias tableName and fieldName */
                    EagleQueryComponent *refedComponent;

                    refedComponent = & selectComponentsList.components[ aliasedComponentIdx ];

                    if ( unlikely(refedComponent->componentType != EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED || refedComponent->asFieldHashed.aggregateType > EAGLE_QUERY_COMPONENT_FIELD_NORMAL) )
                    {
                        pt_print_client_error( PT_STATSTR("Parse Error: Invalid alias in WHERE filter: Must be an alias of a field. Aggregates/Calculations are not possible for WHERE, they go in HAVING.\n") );
                        goto _fail;
                    }
                    leftTableName = refedComponent->asFieldHashed.tableName;
                    fieldName     = refedComponent->asFieldHashed.fieldName;
                }
                else
                {
                    leftTableName = defaultTableName;
                }
            }
            else
            {
                leftTableName = defaultTableName;
            }

        }


//        pt_print_stderr(PT_STATSTR("Got tableName='"), PT_SIZED_PTR(leftTableName), PT_STATSTR("'  and fieldName='"), PT_SIZED_PTR(fieldName), PT_STATSTR("'.\n"));

        skipWhitespace(cursor);

        if ( unlikely(matchKeyword(cursor, "IS")) )
        {
            if ( matchKeyword(cursor, "NOT") )
            {
                if ( !matchKeyword(cursor, "NULL" ) )
                {
                    pt_print_client_error(PT_STATSTR( "EXPECTED 'NULL' after IS NOT\n"));
                    goto _fail;
                }

                op = EAGLEFILTER_COMPARISON_OPERATION_NOTEQUALS;
            }
            else if ( matchKeyword(cursor, "NULL") )
            {
                op = EAGLEFILTER_COMPARISON_OPERATION_EQUALS;
            }
            else
            {
                pt_print_client_error(PT_STATSTR( "Expected IS to be followed by NULL or NOT NULL\n"));
                goto _fail;
            }
            /* IS NULL / IS NOT NULL path */
            thisFilter = makeComparison(op, leftTableName, fieldName, EAGLE_SCHEMA_FIELD_TYPE_NULL, SIZED_PTR_NULL, NULL, tableNameFastHashes, tableAliasFastHashes, numTables, & foundTable );

            if ( unlikely(! foundTable ) )
            {
                goto _fail;
            }

        }
        else  // real value
        {

            if (!parseComparisonOp(cursor, &op))
            {
                pt_print_client_error(PT_STATSTR( "Expected comparison operator after field name\n"));
                goto _fail;
            }

            // Check for subquery
            if ( unlikely(matchChar(cursor, '(') ))
            {
                if ( likely( isNextKeyword(*cursor, "SELECT") ) )
                {
                    EagleSearchResult_Stored storedResult;


                    storedResult = runSubQueryAtCursor(db,  cursor, bigBuffer, success);

                    if ( ! *success )
                    {
                        pt_print_client_error(PT_STATSTR("Failed to run select."));
                        goto _fail;
                    }

                    EagleSearchResult *searchResult;
                    EagleSchema_Field_Type *fieldTypes;

                    searchResult = storedResult.searchResult;
                    fieldTypes   = storedResult.fieldTypes;


                    size_t numSearchRows = 0;
                    size_t numSearchCols = 0;
                    EagleTableRecord_Field **searchRows = NULL;

                    if ( searchResult )
                    {
                        searchRows = searchResult->rows;

                        numSearchRows = searchResult->numRows;
                        numSearchCols = searchResult->numCols;
                    }

                    // TODO: If we are IN/NOT IN, remove these checks

                    if ( op != EAGLEFILTER_COMPARISON_OPERATION_IN && op != EAGLEFILTER_COMPARISON_OPERATION_NOTIN )
                    {

                        if ( unlikely( numSearchRows != 1 ) )
                        {
                            pt_print_client_error(PT_STATSTR("Expected 1 row result from subquery, got "), PT_UINT64(numSearchRows), PT_STATSTR("\n"));

                            if ( searchResult )
                                eagle_search_result_free(searchResult);

                            goto _fail;
                        }

                        if ( unlikely( numSearchCols ) != 1 )
                        {
                            pt_print_client_error(PT_STATSTR("Expected 1 column in row result from subquery, got: "), PT_UINT64(numSearchCols), PT_STATSTR("\n"));

                            if ( searchResult )
                                eagle_search_result_free(searchResult);

                            goto _fail;
                        }

                        sized_ptr_t subqueryValueOrig = TABLE_RECORD_FIELD_AS_SIZED_PTR( searchRows[0][0] );

                        sized_ptr_t subqueryValueCopy;

                        subqueryValueCopy.ptrSize = subqueryValueOrig.ptrSize;
                        subqueryValueCopy.ptr = big_buffer_alloc( bigBuffer,  subqueryValueOrig.ptrSize );
                        memcpy(subqueryValueCopy.ptr, subqueryValueOrig.ptr, subqueryValueOrig.ptrSize);

                        EagleQueryComponent thisComparisonHashedField;

                        thisComparisonHashedField = eagle_query_component_field_hashed_create_from_sptrs(leftTableName, fieldName, EAGLE_QUERY_COMPONENT_FIELD_NORMAL);

                        foundTable = _populate_field_component_field_hashed_use_table( & thisComparisonHashedField.asFieldHashed, tableNameFastHashes, tableAliasFastHashes, numTables );

                        thisFilter = eaglefilter_comparison_create( op,
                                thisComparisonHashedField,
                                eagle_query_component_constant_create(subqueryValueCopy, fieldTypes[0])
                        );

                        eagle_search_result_free(searchResult);

                        if ( unlikely(!foundTable ) )
                            goto _fail;

                    }
                    else
                    {
                        if ( unlikely( numSearchCols ) != 1 )
                        {
                            pt_print_client_errorln(PT_STATSTR("Expected 1 column in row result from subquery, got: "), PT_UINT64(numSearchCols));

                            if ( searchResult )
                                eagle_search_result_free(searchResult);

                            goto _fail;
                        }

                        if ( numSearchRows < 64 )
                            inGroupMembers = big_buffer_alloc( bigBuffer, sizeof(sized_ptr_t) * numSearchRows);
                        else
                        {
                            inGroupMembers = je_malloc( sizeof(sized_ptr_t) * numSearchRows );

                            if ( SIZED_PTR_LIST_IS_NULL( *freeTheseAfterQuery ) )
                                *freeTheseAfterQuery = sized_ptr_t_list_alloc(1);

                            SIZED_PTR_LIST_ITEM( *freeTheseAfterQuery, 0) = sized_ptr_t_create( inGroupMembers, sizeof(void*) );

                        }

                        for ( size_t rowNum=0; rowNum < numSearchRows; rowNum++ )
                        {
                            sized_ptr_t subqueryValueOrig = TABLE_RECORD_FIELD_AS_SIZED_PTR( searchRows[ rowNum][0] );

                            sized_ptr_t subqueryValueCopy;

                            subqueryValueCopy.ptrSize = subqueryValueOrig.ptrSize;
                            subqueryValueCopy.ptr = big_buffer_alloc( bigBuffer,  subqueryValueOrig.ptrSize );
                            memcpy(subqueryValueCopy.ptr, subqueryValueOrig.ptr, subqueryValueOrig.ptrSize);

                            inGroupMembers[ rowNum ] = subqueryValueCopy;
                        }

                        EagleQueryComponent thisComparisonHashedField;

                        thisComparisonHashedField = eagle_query_component_field_hashed_create_from_sptrs(leftTableName, fieldName, EAGLE_QUERY_COMPONENT_FIELD_NORMAL);
                        foundTable = _populate_field_component_field_hashed_use_table( & thisComparisonHashedField.asFieldHashed, tableNameFastHashes, tableAliasFastHashes, numTables );

                        thisFilter = eaglefilter_comparison_create( op,
                                thisComparisonHashedField,
                                eagle_query_component_constant_list_create( numSearchRows, inGroupMembers) // TODO: Does this constant list need field types?
                        );

                        eagle_search_result_free(searchResult);

                        if ( unlikely(!foundTable ) )
                        {
                            goto _fail;
                        }

                    }


                }
                else if ( op == EAGLEFILTER_COMPARISON_OPERATION_IN || op == EAGLEFILTER_COMPARISON_OPERATION_NOTIN )
                {

                    bool foundEndParen;
                    size_t numValuesInList;

                    numValuesInList = peekahead_get_group_size( *cursor, &foundEndParen );

                    if ( foundEndParen == false )
                    {
                        pt_print_client_errorln(PT_STATSTR("Failed to find end paren ')' for WHERE IN/NOT IN clause."));
                        *success = false;
                        return 0;
                    }

                    if ( numValuesInList < 64 )
                        inGroupMembers = big_buffer_alloc( bigBuffer, sizeof(sized_ptr_t) * numValuesInList );
                    else
                    {
                        inGroupMembers = je_malloc( sizeof(sized_ptr_t) * numValuesInList );
                        if ( SIZED_PTR_LIST_IS_NULL( *freeTheseAfterQuery ) )
                            *freeTheseAfterQuery = sized_ptr_t_list_alloc(1);

                        SIZED_PTR_LIST_ITEM( *freeTheseAfterQuery, 0) = sized_ptr_t_create( inGroupMembers, sizeof(void*) );
                    }


                    for ( size_t thisGroupMemberIdx = 0; thisGroupMemberIdx < numValuesInList; thisGroupMemberIdx++ )
                    {
                        skipWhitespace(cursor);
                        if ( **cursor == '\'' || **cursor == '"' )
                        {
                            if ( unlikely( ! parse_quoted_value(cursor, & inGroupMembers[ thisGroupMemberIdx ], bigBuffer) ) )
                            {
                                pt_print_client_errorln(PT_STATSTR( "Missing/Empty value in IN/NOT IN list"));
                                *success = false;
                                return NULL;
                            }

                        }
                        // TODO: Need to check length. Can we just have a function for this? Just call parse_unquoted_value directly?
                        else if ( isdigit((unsigned char)**cursor) ||
                            (**cursor == '-' && isdigit((unsigned char)(*cursor)[1])) ||
                            (**cursor == '.' && isdigit((unsigned char)(*cursor)[1]))
                        )
                        {
                            bool valueIsNull;
                            uint64_t *numValBuffer;
                            EagleSchema_Field_Type valueType; // Can we use this?

                            numValBuffer = big_buffer_alloc(bigBuffer, sizeof(uint64_t));

                            if ( ! parse_unquoted_value( cursor, numValBuffer, &valueIsNull, &valueType ) )
                            {
                                pt_print_client_errorln(PT_STATSTR("2Missing/Empty value in IN/NOT IN list"));
                                *success = false;
                                return NULL;
                            }

                            if ( unlikely(valueIsNull) )
                            {
                                inGroupMembers[ thisGroupMemberIdx ] = SIZED_PTR_NULL;
                            }
                            else
                            {
                                SIZED_PTR_SIZE(inGroupMembers[ thisGroupMemberIdx ] ) = sizeof(uint64_t);
                                SIZED_PTR(inGroupMembers[ thisGroupMemberIdx ]) = numValBuffer;
                            }
                        }

                        // Match the comma if it is there... we should not allow a trailing comma, but whatever.
                        matchChar( cursor, ',');

                    } // for all members

                    if ( ! matchChar( cursor, ')' ) )
                    {
                        pt_print_client_errorln(PT_STATSTR("Something went wrong, and we failed to match the closing paren in IN/NOT IN list."));
                        *success = false;
                        return 0;
                    }

                    EagleQueryComponent thisComparisonHashedField;

                    thisComparisonHashedField = eagle_query_component_field_hashed_create_from_sptrs(leftTableName, fieldName, EAGLE_QUERY_COMPONENT_FIELD_NORMAL);
                    foundTable = _populate_field_component_field_hashed_use_table( & thisComparisonHashedField.asFieldHashed , tableNameFastHashes, tableAliasFastHashes, numTables );

                    thisFilter = eaglefilter_comparison_create( op,
                            thisComparisonHashedField,
                            eagle_query_component_constant_list_create(numValuesInList, inGroupMembers)
                    );

                    if ( unlikely(!foundTable ) )
                    {
                        goto _fail;
                    }

                }

                else
                {
                    pt_print_client_errorln(PT_STATSTR("Expected subgroup/subquery to start with SELECT or be a list within IN/NOT IN"));
                    goto _fail;
                }

//                thisFilter = makeComparison(op, leftTableName, fieldName, false, SIZED_PTR_NULL, numValBuffer);

            }
            else
            {
                if ( op == EAGLEFILTER_COMPARISON_OPERATION_IN || op == EAGLEFILTER_COMPARISON_OPERATION_NOTIN )
                {
                    pt_print_client_errorln(PT_STATSTR("Expected IN / NOT IN filter to contain a right-side group like FIELD IN (1, 2, 3)."));
                    goto _fail;
                }

                skipWhitespace(cursor);

                if ( **cursor == '\'' || **cursor == '"' )
                {
                    if ( unlikely( ! parse_quoted_value(cursor, &strVal, bigBuffer) ) )
                    {
                        pt_print_client_errorln(PT_STATSTR("Expected value after comparison operator"));
                        goto _fail;
                    }

                    thisFilter = makeComparison(op, leftTableName, fieldName, EAGLE_SCHEMA_FIELD_TYPE_BYTES, strVal, NULL , tableNameFastHashes, tableAliasFastHashes, numTables, & foundTable );
                    if ( unlikely(! foundTable ) )
                    {
                        goto _fail;
                    }
                }
                else if ( isdigit((unsigned char)**cursor) ||
                    (**cursor == '-' && isdigit((unsigned char)(*cursor)[1])))
                {
                    bool valueIsNull;
                    uint64_t *numValBuffer;

                    if ( unlikely( op == EAGLEFILTER_COMPARISON_OPERATION_LIKE || op == EAGLEFILTER_COMPARISON_OPERATION_NOTLIKE ) )
                    {
                        pt_print_client_errorln(PT_STATSTR("LIKE filter requires a string argument."));
                        goto _fail;
                    }

                    numValBuffer = big_buffer_alloc(bigBuffer, sizeof(uint64_t));
                    EagleSchema_Field_Type valueType; // Can we use this?

                    if ( ! parse_unquoted_value( cursor, numValBuffer, &valueIsNull, &valueType ) )
                    {
                        pt_print_client_errorln(PT_STATSTR("Expected value after comparison operator"));
                        goto _fail;
                    }

                    if ( unlikely( valueIsNull ) )
                    {
                        valueType = EAGLE_SCHEMA_FIELD_TYPE_NULL;
                        thisFilter = makeComparison( op, leftTableName, fieldName, valueType, SIZED_PTR_NULL, NULL, tableNameFastHashes, tableAliasFastHashes, numTables, &foundTable );
                    }
                    else
                    {
                        thisFilter = makeComparison( op, leftTableName, fieldName, valueType, SIZED_PTR_NULL, numValBuffer, tableNameFastHashes, tableAliasFastHashes, numTables, &foundTable );
                    }

                    if ( unlikely(! foundTable ) )
                    {
                        goto _fail;
                    }
                }
                else
                {
                    // TODO: Rewrite this. Is this reachable?
                    /* field reference on the right */
                    sized_ptr_t rightTableName = defaultTableName;
                    sized_ptr_t rightFieldName = parseIdentifier(cursor);
                    if (SIZED_PTR_IS_NULL(rightFieldName)) {
                        pt_print_client_errorln(PT_STATSTR("Expected value or field after comparison operator"));
                        *success = false;
                        return NULL;
                    }
                    if (matchChar(cursor, '.')) {
                        rightTableName = rightFieldName;
                        rightFieldName = parseIdentifier(cursor);
                        if (SIZED_PTR_IS_NULL(rightFieldName)) {
                            pt_print_client_errorln(PT_STATSTR("Expected field name after table. on right-hand side"));
                            *success = false;
                            return NULL;
                        }
                    }

                    EagleQueryComponent thisComparisonHashedFieldLeft;
                    EagleQueryComponent thisComparisonHashedFieldRight;

                    thisComparisonHashedFieldLeft = eagle_query_component_field_hashed_create_from_sptrs(leftTableName, fieldName, EAGLE_QUERY_COMPONENT_FIELD_NORMAL);
                    foundTable = _populate_field_component_field_hashed_use_table( & thisComparisonHashedFieldLeft.asFieldHashed, tableNameFastHashes, tableAliasFastHashes, numTables );

                    if ( unlikely( ! foundTable ) )
                        goto _fail;

                    thisComparisonHashedFieldRight = eagle_query_component_field_hashed_create_from_sptrs(rightTableName, rightFieldName, EAGLE_QUERY_COMPONENT_FIELD_NORMAL);
                    foundTable = _populate_field_component_field_hashed_use_table( & thisComparisonHashedFieldRight.asFieldHashed, tableNameFastHashes, tableAliasFastHashes, numTables );


                    thisFilter = eaglefilter_comparison_create(
                        op,
                        thisComparisonHashedFieldLeft,
                        thisComparisonHashedFieldRight
                    );

                    if ( unlikely( !foundTable ) )
                        goto _fail;

                }
            } // not a subquery, in filter
        } // matched paren

        eaglefilter_group_append( curGroup, currentMergeTypeLeft, thisFilter );

        skipWhitespace(cursor);

        if ( matchKeyword(cursor, "AND") )
        {
            currentMergeTypeLeft = EAGLEFILTER_MERGE_TYPE_AND;
        }
        else if ( matchKeyword(cursor, "OR" ) )
        {
            currentMergeTypeLeft = EAGLEFILTER_MERGE_TYPE_OR;
        }
        else
        {
            // Check if we are done with the where
            if ( stackLevel == 0 )
                break;

            skipWhitespace(cursor);

            if( **cursor == ';' || **cursor == '\0' )
            {
                pt_print_client_error(PT_STATSTR("WHERE clause ended2, but still "), PT_UINT64(stackLevel), PT_STATSTR("open groups! Missing ')' or comparison AND/OR ?\n"));
                *success = false;
                return NULL;
            }
        }

    } while ( 1 );


__after_loop:

    *success = true;

#if 0
    // If we only have one filter group, return just that group.
    if ( rootGroup->group.numGroupMembers == 1 )
    {
        EagleFilter *singleMember = & rootGroup->group.groupMembers[0].member;
        if ( singleMember->filterType == EAGLEFILTER_TYPE_GROUP )
            return singleMember;
    }
#endif
    return rootGroup;


_fail:
    *success = false;
    return NULL;

}


static void print_select_results(EagleTableRecord_Field **rows, size_t numRows,
                   size_t numFields,
                   EagleSchema_Field_Type *fieldTypes
)

{
    size_t row;
    size_t col;

    char outputBuffer[1024 * 1024 * 3];

    char *outputBufferPtr = outputBuffer;
    char numberBuff[33];

#if 0
    printf("Fetched %lu rows.\n", numRows);
    return;
#endif

    numberBuff[32] = 0; // pre-null terminate

    if (numRows == 0 || rows == NULL) {
        #ifndef OUTPUT_LIKE_SQLITE3
          pt_print_client_output( sized_ptr_t_create("No Results\n", 11));
        #endif
        if ( PRINT_NUM_ROWS_RETURNED )
          pt_print_client_error(PT_STATSTR("No Results\n") );
        return;
    }

    for (row = 0; row < numRows; row++)
    {

        if ( rows[row] == NULL )
            continue;

        for (col = 0; col < numFields; col++)
        {
        /* field name */

            if ( likely(TABLE_RECORD_FIELD_VALUE_SIZE(rows[row][col]) != 0 ))
            {
                switch(fieldTypes[col])
                {
                    case EAGLE_SCHEMA_FIELD_TYPE_BYTES:

                        memcpy(outputBufferPtr, TABLE_RECORD_FIELD_VALUE(rows[row][col]), TABLE_RECORD_FIELD_VALUE_SIZE(rows[row][col]));
                        outputBufferPtr += TABLE_RECORD_FIELD_VALUE_SIZE(rows[row][col]);

                        break;

                    case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED:

                        int64_t ival = *TABLE_RECORD_FIELD_VALUE_AS(rows[row][col], int64_t *);

                        sized_ptr_t numberBuffConvertedSigned;

                        numberBuffConvertedSigned = simple_stoa(ival, numberBuff);

                        memcpy(outputBufferPtr, SIZED_PTR(numberBuffConvertedSigned), SIZED_PTR_SIZE(numberBuffConvertedSigned));
                        outputBufferPtr += SIZED_PTR_SIZE(numberBuffConvertedSigned);

                        break;

                    case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED:

                        uint64_t uval = *TABLE_RECORD_FIELD_VALUE_AS(rows[row][col], uint64_t *);

                        sized_ptr_t numberBuffConvertedUnsigned;

                        numberBuffConvertedUnsigned = simple_ustoa(uval, numberBuff);

                        memcpy(outputBufferPtr, SIZED_PTR(numberBuffConvertedUnsigned), SIZED_PTR_SIZE(numberBuffConvertedUnsigned));
                        outputBufferPtr += SIZED_PTR_SIZE(numberBuffConvertedUnsigned);

                        break;

                    case EAGLE_SCHEMA_FIELD_TYPE_FLOAT:
                    {

                        double dval = *TABLE_RECORD_FIELD_VALUE_AS(rows[row][col], double *);

                        int strLen;

                        strLen = snprintf( numberBuff, 32, "%f", dval); // TODO: Create a really good custom double -> str function

                        memcpy(outputBufferPtr, numberBuff, strLen );
                        outputBufferPtr += strLen;

                        break;
                    }
                    case EAGLE_SCHEMA_FIELD_TYPE_NULL:
                        break; // fall through
                }

            }
            // else it is a null value

            if (col + 1 < numFields) {
                *outputBufferPtr = '|';
                outputBufferPtr += 1;
            }


        }
        *outputBufferPtr = '\n';
        outputBufferPtr++;

        if ( outputBufferPtr - outputBuffer > 1024 * 1024 * 2 )
        {
            // Filling up buffer, print what we got.
            pt_print_client_output(PT_SIZED_PTR( sized_ptr_t_create( outputBuffer, outputBufferPtr - outputBuffer) ) );
            *outputBuffer = '\0';
            outputBufferPtr = outputBuffer;
        }
    }

#ifndef OUTPUT_LIKE_SQLITE3
    {
        char countBuf[64];
        int len = snprintf(countBuf, sizeof(countBuf), "(%lu rows returned)\n", (unsigned long)numRows);
        write(STDOUT_FILENO, countBuf, (size_t)len);
    }
#endif
    pt_print_client_output(PT_SIZED_PTR( sized_ptr_t_create( outputBuffer, outputBufferPtr - outputBuffer) ) );

    if ( PRINT_NUM_ROWS_RETURNED )
      pt_print_client_error(PT_STATSTR("\n=====("), PT_UINT64( (uint64_t)numRows ), PT_STATSTR(" rows returned.)=====\n"));

}

static EagleSearchResult *_get_constant_only_fake_result( EagleQueryComponent *selectComponents, size_t numFields )
{
    EagleSearchResult *ret;

    ret = eagle_search_result_alloc( 1, numFields );

    EagleTableRecord_Field *firstRow;

    firstRow = ret->rows[0];

    for ( size_t i=0; i < numFields; i++ )
    {
        memcpy( & firstRow[i], & selectComponents[i].asConstant.data, sizeof(sized_ptr_t) );
    }

    return ret;
}

static bool _populate_field_component_field_hashed_use_table( EagleQueryComponent_Field_Hashed *hashedFieldComponentPtr, const uint64_t *tableNameFastHashes, const uint64_t *tableAliasFastHashes, uint32_t numTables )
{

    if ( likely( hashedFieldComponentPtr->useTableFastHash == 0 ) )
    {
        uint64_t thisComponentTableNameHash;

        thisComponentTableNameHash = hashedFieldComponentPtr->tableNameFastHash;

        bool didMatch = false;
        uint32_t matchIdx = 0;

        for ( uint32_t i=0; i < numTables; i++ )
        {
            if ( thisComponentTableNameHash == tableAliasFastHashes[i] )
            {
                didMatch = true;
                matchIdx = i;
                break;
            }
        }
        if ( unlikely( ! didMatch ) )
        {
            pt_print_client_errorln ( PT_STATSTR("Parse error: Failed to match table name \"" ), PT_SIZED_PTR( hashedFieldComponentPtr->tableName ),
                                        PT_STATSTR("\" to any active table or alias. (If an alias was given to a table, it must be used for all references)\n")
            );
            return false;
        }

        // Resolve the alias
        hashedFieldComponentPtr->useTableFastHash = tableNameFastHashes[ matchIdx ];

    }

    return true;
}


static int executeSelect(EagleDB *db, sized_ptr_t cmd, char **bigBuffer, EagleSearchResult_Stored *storeSearchResult, bool printResults)
{
    const char *cursor = (const char*) SIZED_PTR(cmd);
    size_t numFields = 0;
    EagleFilter *filterPtr = NULL;

    sized_ptr_t_list freeTheseAfterQuery = SIZED_PTR_LIST_NULL;

    sized_ptr_t tableName;

    EagleTableRecord_Field **rows;
    size_t numRows = 0;

    bool success = false;

    if (!matchKeyword(&cursor, "SELECT")) {
        pt_print_client_errorln(PT_STATSTR("Expected SELECT but got: "), PT_SIZED_PTR(cmd));
        return 0;
    }

    sized_ptr_t fieldNames[MAX_NUM_FIELDS];
    EagleSchema_Field_Type fieldTypes[MAX_NUM_FIELDS];

    EagleQueryComponent selectComponents[MAX_NUM_FIELDS];
    bool wasParseQuerySuccess;

    EagleSearchResult *searchResult;


    uint32_t numConstantFields = 0;
    uint32_t numRealFields = 0;

    char *componentStartPtr;

    uint64_t componentAliases[MAX_NUM_FIELDS];
    memzero64( componentAliases, sizeof(uint64_t) * MAX_NUM_FIELDS );

    uint32_t numComponentAliases = 0;

    do
    {

        /* Check for NUM2STR( ... ) or UNUM2STR( ... ) console conversion */
        skipWhitespace(&cursor);

        bool fieldWasConstant;

        bool fieldCouldBeCalculation = false;

        componentStartPtr = cursor;

        selectComponents[numFields] = parseQueryComponent( &cursor, SIZED_PTR_NULL, true, &wasParseQuerySuccess, bigBuffer);

        if ( !wasParseQuerySuccess )
        {
            pt_print_client_errorln(PT_STATSTR("Failed to parse select component at index: "), PT_UINT64(numFields) );
            goto _fail;
        }


        const char *tmpCursor;

        tmpCursor = cursor;

        if ( likely(! matchKeyword(&tmpCursor, "FROM") ) )
        {

    // MARK: current work alias
            bool aliasRequired = false;

            aliasRequired = !!( matchKeyword( &cursor, "AS") );

            sized_ptr_t aliasName;

            aliasName = parseIdentifier( &cursor);
            if ( SIZED_PTR_IS_NULL( aliasName ) )
            {
                if ( aliasRequired )
                {
                    pt_print_client_error( PT_STATSTR("PARSE ERROR: 'as' not followed by an alias identifier.\n") );
                    goto _fail;
                }
            }
            else
            {
                uint64_t aliasFastHash;

                aliasFastHash = FAST_HASH_FUNC_SPTR( aliasName );

                bool foundExistingAlias;
                size_t prevAliasIdx;

                foundExistingAlias = does_uint64_list_contain( aliasFastHash, componentAliases, numFields );

                if ( unlikely( foundExistingAlias ) )
                {
                    pt_print_client_error( PT_STATSTR("PARSE ERROR: Duplicate alias name on different fields: \""), PT_SIZED_PTR(aliasName), PT_STATSTR("\"\n"));
                    goto _fail;
                }

                componentAliases[numFields] = aliasFastHash;

                numComponentAliases += 1;

            }

        }


        switch( selectComponents[numFields].componentType )
        {
            case EAGLE_QUERY_COMPONENT_TYPE_FIELD:
            case EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED:
            {
                fieldWasConstant = false;
                // Load as a field, we will replace if it can be converted to a Calculation
                fieldNames[numFields] = selectComponents[numFields].asFieldHashed.fieldName;
                numRealFields += 1;

                fieldCouldBeCalculation = true;

                break;
            }

            case EAGLE_QUERY_COMPONENT_TYPE_CONSTANT:
            {
                fieldWasConstant = true;
                // Load it in as a constant for now, we will replace if it can be converted to a Calculation

                if ( selectComponents[numFields].asConstant.dataType == EAGLE_SCHEMA_FIELD_TYPE_BYTES )
                    fieldCouldBeCalculation = false; // no calculation support on bytes
                else
                    fieldCouldBeCalculation = true;

                //fieldTypes[numFields] = selectComponents[numFields].asConstant.dataType;
                numConstantFields += 1;

                break;
            }
            case EAGLE_QUERY_COMPONENT_TYPE_CALCULATION:
            {
                numRealFields += 1; // TODO: Handle `select 1 + 1` forms. This just prevents us from short-circuiting the call until that is implemented.
                break;
            }
            default:
                pt_print_client_errorln( PT_STATSTR("Failed to parse a valid query component type. Got: "), PT_UINT64((uint64_t) selectComponents[numFields].componentType ) );
                break;
        }

        numFields++;
        if (numFields >= MAX_NUM_FIELDS)
        {
            pt_print_client_error(PT_STATSTR("Too many columns in SELECT list\n"));
            goto _fail;
        }



    } while (matchChar(&cursor, ','));

    if (!matchKeyword(&cursor, "FROM"))
    {
        if ( numConstantFields && ! numRealFields )
        {
            searchResult = _get_constant_only_fake_result( selectComponents, numFields );
            numRows = 1;
            goto __process_search_result;
        }


        pt_print_client_errorln(PT_STATSTR("Missing FROM after SELECT column list"));
        pt_print_client_errorln(PT_CSTR(cursor));
        pt_print_client_errorln(PT_STATSTR("-----"));
        goto _fail;
    }

    EagleQueryComponent_List selectComponentsList =
        eagle_query_component_list_create(selectComponents, numFields);

    uint64_t *componentAliasesPtr;

    componentAliasesPtr = numComponentAliases > 0 ? componentAliases : NULL;

    // MARK alias

    /* Optional JOIN clauses (max 8). Explicit JOIN ... ON form.
     * Uses the corrected EagleJoin that carries joinTableName.
     */
    EagleJoin joins[ MAX_NUM_JOINS ];
    size_t numJoins = 0;
    EagleJoin_List joinList = {0};
    EagleJoin_List *joinsPtr = NULL;


    uint64_t tableNameFastHashes [ MAX_NUM_TABLES ];
    uint64_t tableAliasFastHashes[ MAX_NUM_TABLES ];
    memset(tableAliasFastHashes, 0x0, sizeof(uint64_t) * MAX_NUM_TABLES );

    /* Optional GROUP BY */

    EagleQueryComponent_List *groupByComponents = NULL;
    size_t numGroupByComponents = 0;


    tableName = parseIdentifier(&cursor);
    if (SIZED_PTR_IS_NULL(tableName))
    {
        pt_print_client_errorln(PT_STATSTR("Missing table name in SELECT"));
        goto _fail;
    }

    uint64_t tableNameFastHash;

    tableNameFastHash = FAST_HASH_FUNC_SPTR(tableName);
    tableNameFastHashes[0] = tableNameFastHash;


    bool mainTableHasPossibleAlias;

    sized_ptr_t tableNameAlias;

    skipWhitespace( &cursor );

    const char *_tmpCursor = cursor;

    tableNameAlias = parseIdentifier( &_tmpCursor );

    bool isAliasName = false;
    bool hasMainTableAlias = false;

    bool foundTable;

    if ( likely( ! SIZED_PTR_IS_NULL(tableNameAlias) ) )
    {

        size_t aliasSize = SIZED_PTR_SIZE(tableNameAlias);

        char   *possibleAliasName = SIZED_PTR( tableNameAlias );


        // TODO: Make this better
        switch(aliasSize)
        {
            case 4:
            {
                isAliasName = !( strncmp(possibleAliasName, "left", 4) == 0 || strncmp(possibleAliasName, "join", 4) == 0 );
                break;
            }
            case 5:
            {
                isAliasName = !( strncmp(possibleAliasName, "where", 5) == 0 ||
                                 strncmp(possibleAliasName, "inner", 5) == 0 || strncmp(possibleAliasName, "right", 5) == 0 ||
                                 strncmp(possibleAliasName, "group", 5) == 0 || strncmp(possibleAliasName, "order", 5) == 0 ||
                                 strncmp(possibleAliasName, "limit", 5) == 0
                );
                break;
            }
            default:
                isAliasName = true;
                break;

        }



    } // if parsed a next token after table name

    if ( isAliasName )
    {

        uint64_t hashedTableAliasName;

        hashedTableAliasName = FAST_HASH_FUNC_SPTR( tableNameAlias );

        tableAliasFastHashes[0] = hashedTableAliasName;

        cursor = _tmpCursor;
    }
    else
    {
        tableAliasFastHashes[0] = tableNameFastHash;

        tableNameAlias = tableName; // default first table alias to tableName

    }

    while (numJoins < MAX_NUM_JOINS)
    {
        EagleJoin_JoinType joinType;
        sized_ptr_t joinedTableName;
        bool joinSuccess = false;

        skipWhitespace(&cursor);

        if (matchKeyword(&cursor, "INNER") && matchKeyword(&cursor, "JOIN"))
        {
            joinType = EAGLE_JOIN_TYPE_INNER;
        }
        else if (matchKeyword(&cursor, "LEFT") && matchKeyword(&cursor, "JOIN"))
        {
            joinType = EAGLE_JOIN_TYPE_OUTER_LEFT;
        }
        else if (matchKeyword(&cursor, "RIGHT") && matchKeyword(&cursor, "JOIN"))
        {
            joinType = EAGLE_JOIN_TYPE_OUTER_RIGHT;
            pt_print_client_errorln(PT_STATSTR("RIGHT joins are not yet supported. Rewrite your query. Dont be lazy."));
            goto _fail;
        }
        else if (matchKeyword(&cursor, "JOIN"))
        {
            joinType = EAGLE_JOIN_TYPE_INNER;
        }
        else
        {
            break;
        }

        joinedTableName = parseIdentifier(&cursor);
        if (SIZED_PTR_IS_NULL(joinedTableName))
        {
            pt_print_client_errorln(PT_STATSTR("Expected table name after JOIN"));
            goto _fail;
        }

        uint64_t joinedTableNameFastHash;

        joinedTableNameFastHash = FAST_HASH_FUNC_SPTR(joinedTableName );

        tableNameFastHashes[ 1 + numJoins ] = joinedTableNameFastHash;


        const char *_tmpCursor = cursor;

        sized_ptr_t joinedTableNameAlias;


        joinedTableNameAlias = parseIdentifier( &_tmpCursor );

        if ( unlikely( SIZED_PTR_IS_NULL(joinedTableNameAlias) ) )
        {
            pt_print_client_errorln( PT_STATSTR("Expected alias or ON keyword after JOIN table name\n") );
            goto _fail;
        }


        size_t aliasSize = SIZED_PTR_SIZE(joinedTableNameAlias);

        char   *possibleAliasName = SIZED_PTR( joinedTableNameAlias );

        bool isAliasName = ! ( aliasSize == 2 && strncmp(possibleAliasName, "on", 2) == 0 );

        bool hasJoinAlias = isAliasName;

        if ( isAliasName )
        {

            tableAliasFastHashes[ 1 + numJoins ] = FAST_HASH_FUNC_SPTR(  joinedTableNameAlias);
            // TODO: Check for duplicates
            // TODO: Also ensure table alias names don't match any other table names or query component alias names

            cursor = _tmpCursor;
        }
        else
        {
            tableAliasFastHashes[ 1 + numJoins ] = joinedTableNameFastHash;
            joinedTableNameAlias = joinedTableName;

        }
        if (!matchKeyword(&cursor, "ON"))
        {
            pt_print_client_errorln(PT_STATSTR("Expected ON after JOIN table name"));
            goto _fail;
        }

        /* ON expression – unqualified fields default to the joined table */

        EagleFilter *joinFilterPtr;

        // numJoins + 2 here because we've added ourselves
        joinFilterPtr = parse_where_expression(db, &cursor, hasJoinAlias ? SIZED_PTR_NULL : joinedTableName, tableNameFastHashes, tableAliasFastHashes, numJoins + 2, selectComponentsList, componentAliasesPtr, &joinSuccess, bigBuffer, &freeTheseAfterQuery);
        if (joinSuccess == false) {
            goto _fail;
        }

        joins[numJoins] = eagle_join_create_with_tablehash(joinType, joinedTableNameAlias, tableAliasFastHashes[1 + numJoins], joinedTableNameFastHash, *joinFilterPtr);
        numJoins++;
    }

    if (numJoins > 0) {
        joinList = eagle_join_list_create(numJoins, joins);
        joinsPtr = &joinList;
    }

    // TODO: Is this still needed? We need to remove it, refactor above.

    // Default to left table when none is provided. Should we error instead if on join? It's ambiguous with leaf nodes. we error elsewhere now
    for ( size_t i=0; i < numFields; i++ )
    {

        EagleQueryComponent_Type componentType;

        componentType = selectComponents[i].componentType;

        switch ( componentType )
        {
            case EAGLE_QUERY_COMPONENT_TYPE_FIELD:
            case EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED:
                if ( SIZED_PTR_IS_NULL( selectComponents[i].asFieldHashed.tableName ) )
                {
                    if ( numJoins > 0 )
                    {
                        pt_print_client_error( PT_STATSTR("Parse error: In multi-table, all fields must be qualified tableName.fieldName or with an alias. Field \""),
                                PT_SIZED_PTR( selectComponents[i].asFieldHashed.fieldName ),
                                PT_STATSTR("\" is ambiguous!\n")
                        );
                        goto _fail;
                    }
                    // If we are in single table mode, just fill in the table names
                    selectComponents[i].asFieldHashed.tableName = tableName;
                    selectComponents[i].asFieldHashed.tableNameFastHash = tableNameFastHash;
                    selectComponents[i].asFieldHashed.useTableFastHash  = tableAliasFastHashes[0];
                }

                // MARK last spot
                if ( ! _populate_field_component_field_hashed_use_table( & selectComponents[i].asFieldHashed, tableNameFastHashes, tableAliasFastHashes, numJoins + 1 ) )
                    goto _fail;

                break;

            case EAGLE_QUERY_COMPONENT_TYPE_CALCULATION:
            {

                EagleQueryComponent_Calculation thisCalculation;

                thisCalculation = selectComponents[i].asCalculation;

                for ( size_t referencedFieldNum = 0; referencedFieldNum < thisCalculation.numReferencedFields; referencedFieldNum++ )
                {

                    EagleSchema_Field_Type refedFieldType;

                    EagleQueryComponent_Field_Hashed *refedFieldPtr;

                    refedFieldPtr = & ( thisCalculation.referencedFields[ referencedFieldNum ] );

                    if ( unlikely(SIZED_PTR_IS_NULL( refedFieldPtr->tableName ) ))
                    {
                        if ( numJoins > 0 )
                        {
                            pt_print_client_error( PT_STATSTR("Parse error: In multi-table, all fields must be qualified tableName.fieldName or with an alias. Inside a calculation, field \""),
                                    PT_SIZED_PTR( refedFieldPtr->fieldName ),
                                    PT_STATSTR("\" is ambiguous!\n")
                            );
                            goto _fail;
                        }
                        // if single table mode, copy the left table name
                        refedFieldPtr->tableName         = tableName;
                        refedFieldPtr->tableNameFastHash = tableNameFastHash;
                        refedFieldPtr->useTableFastHash  = tableAliasFastHashes[0];
                    }

                    if ( ! _populate_field_component_field_hashed_use_table( refedFieldPtr, tableNameFastHashes, tableAliasFastHashes, numJoins + 1 ) )
                    {
                        goto _fail;
                    }

                    bool didFindTable;

                    refedFieldType = eagledb_schema_get_field_type( db, refedFieldPtr->useTableFastHash, refedFieldPtr->fieldNameFastHash, &didFindTable );

                    if ( unlikely(! didFindTable ) )
                    {
                        pt_print_client_error( PT_STATSTR("Parse error: Failed to find a valid table within Calculation that matched "), PT_SIZED_PTR( refedFieldPtr->tableName), PT_STATSTR("!\n"));
                        goto _fail;
                    }

                    thisCalculation.referencedFieldTypes[ referencedFieldNum ] = refedFieldType;

                }

            }

            default:
                continue;
                break;
        }

    }


    if (matchKeyword(&cursor, "WHERE")) {

        filterPtr = parse_where_expression(db, &cursor, hasMainTableAlias && numJoins > 0 ? SIZED_PTR_NULL : tableNameAlias, tableNameFastHashes, tableAliasFastHashes, numJoins + 1, selectComponentsList, componentAliasesPtr, &success, bigBuffer, &freeTheseAfterQuery);
        if (success == false) {
            goto _fail;
        }
    }


    if ( matchKeyword(&cursor, "GROUP") )
    {
        if ( !matchKeyword(&cursor, "BY") )
        {
            pt_print_client_errorln(PT_STATSTR("Expected BY after GROUP"));
            goto _fail;
        }

        EagleQueryComponent *groupByComponentsData;

        groupByComponentsData = alloca( sizeof(EagleQueryComponent) * MAX_NUM_FIELDS );

        do
        {

            bool groupByComponentSuccess;
            EagleQueryComponent groupByComponent;

            groupByComponent = parseQueryComponent( &cursor, tableName, false, &groupByComponentSuccess , bigBuffer);
            if ( ! groupByComponentSuccess )
            {
                pt_print_client_errorln(PT_STATSTR("Expected field name after ',' in GROUP BY"));
                goto _fail;
            }

            groupByComponentsData[ numGroupByComponents ] = groupByComponent;

            numGroupByComponents++;

        } while ( matchChar( &cursor, ',') );


        groupByComponents = alloca( sizeof(EagleQueryComponent_List) );

        *groupByComponents = eagle_query_component_list_create( groupByComponentsData, numGroupByComponents );

    }


    EagleSortBy_Field_List *sortByFieldsPtr = NULL;

    /* Optional ORDER BY / SORT BY and LIMIT (SELECT only) */
    size_t limitNumResults = 0;

    skipWhitespace(&cursor);

    if ( matchKeyword(&cursor, "ORDER") )
    {


        if ( ! matchKeyword(&cursor, "BY") )
        {
            pt_print_client_errorln(PT_STATSTR("Expected BY after ORDER"));
            goto _fail;
        }
        sortByFieldsPtr = alloca(sizeof(EagleSortBy_Field_List));

        /* ORDER BY fieldName [ASC|DESC]
         * Defaults to signed numeric sort (EAGLE_SORT_BY_TYPE_NUMERIC_SIGNED)
         */

        EagleSortBy_Field         *sortByFieldsData;
        bool sortByDescending = false;

        size_t numSortByFields = 1;

        bool wasFieldParseSuccess;
        EagleQueryComponent sortField;




        sortField = parseQueryComponent(&cursor, SIZED_PTR_NULL, false, &wasFieldParseSuccess , bigBuffer);
        if ( ! wasFieldParseSuccess ) {
            pt_print_client_errorln(PT_STATSTR("Expected field name after ORDER BY"));
            goto _fail;
        }

        if ( unlikely(SIZED_PTR_IS_NULL( sortField.asFieldHashed.tableName ) ) )
        {
            // Check if this is a field alias
            if ( numComponentAliases == 0  || ! does_uint64_list_contain( sortField.asFieldHashed.fieldNameFastHash, componentAliases, numFields ) )
            {

                if ( numJoins > 0 )
                {
                    pt_print_client_errorln( PT_STATSTR("PARSE ERROR: When multiple tables are present, bare field names are ambiguous with possible leaf data. Qualify sort fields as tableName.fieldName or use aliases.\n"));
                    goto _fail;
                }
                else
                {
                    goto _single_table_fill1;
                }

            }
            else
            {
                _single_table_fill1:
                sortField.asFieldHashed.tableName = tableName;
                sortField.asFieldHashed.tableNameFastHash = tableNameFastHash;
            }

        }
        foundTable =  _populate_field_component_field_hashed_use_table( & sortField.asFieldHashed, tableNameFastHashes, tableAliasFastHashes, numJoins + 1 );

        if ( unlikely(!foundTable ) )
        {
            goto _fail;
        }

        sortByDescending = false;

        // Check for local sort order
        if ( ! matchKeyword( &cursor, "ASC") )
        {
            if ( matchKeyword( &cursor, "DESC") )
                sortByDescending = true;
        }


        if ( matchChar(&cursor, ',') )
        {

            sortByFieldsData = alloca( sizeof(EagleSortBy_Field) * MAX_NUM_FIELDS ); // or count the ,s before the next )

            sortByFieldsData[0] = eagle_sort_by_field_create_from_hashed_field( sortField.asFieldHashed, sortByDescending );


            do
            {
                EagleQueryComponent nextFieldComponent;


                nextFieldComponent = parseQueryComponent( &cursor, SIZED_PTR_NULL, false, &wasFieldParseSuccess, bigBuffer );
                if ( ! wasFieldParseSuccess )
                {
                    pt_print_client_errorln(PT_STATSTR("Malformed or missing field name after , in ORDER BY list"));
                    goto _fail;
                }

                if ( unlikely(SIZED_PTR_IS_NULL( nextFieldComponent.asFieldHashed.tableName ) ) )
                {
                    // Check if this is a field alias
                    if ( numComponentAliases == 0  || ! does_uint64_list_contain( nextFieldComponent.asFieldHashed.fieldNameFastHash, componentAliases, numFields ) )
                    {

                        if ( numJoins > 0 )
                        {
                            pt_print_client_errorln( PT_STATSTR("PARSE ERROR: When multiple tables are present, bare field names are ambiguous with possible leaf data. Qualify sort fields as tableName.fieldName or use aliases.\n"));
                            goto _fail;
                        }
                        else
                        {
                            goto _single_table_fill2;
                        }
                    }
                    else
                    {
                        _single_table_fill2:
                        nextFieldComponent.asFieldHashed.tableName = tableName;
                        nextFieldComponent.asFieldHashed.tableNameFastHash = tableNameFastHash;
//                        nextFieldComponent.asFieldHashed.useTableFastHash  = tableNameFastHash;
                    }

                }

                foundTable =  _populate_field_component_field_hashed_use_table( & nextFieldComponent.asFieldHashed, tableNameFastHashes, tableAliasFastHashes, numJoins + 1 );

                if ( unlikely(!foundTable ) )
                {
                    goto _fail;
                }

                sortByDescending = false;

                // Check for local sort order
                if ( ! matchKeyword( &cursor, "ASC") )
                {
                    if ( matchKeyword( &cursor, "DESC") )
                        sortByDescending = true;
                }

                sortByFieldsData[ numSortByFields ] = eagle_sort_by_field_create_from_hashed_field(nextFieldComponent.asFieldHashed, sortByDescending );

                numSortByFields++;


            } while( matchChar(&cursor, ',') );

        }
        else
        {
            sortByFieldsData = alloca( sizeof(EagleSortBy_Field) * 1 );

            sortByFieldsData[0] = eagle_sort_by_field_create_from_hashed_field( sortField.asFieldHashed, sortByDescending );
        }


        sortByFieldsPtr = alloca( sizeof(EagleSortBy_Field_List) );
        *sortByFieldsPtr = eagle_sort_by_field_list_create( numSortByFields, sortByFieldsData );

    }

    /* Optional LIMIT n   (0 = unlimited / not specified) */
    skipWhitespace(&cursor);
    if (matchKeyword(&cursor, "LIMIT"))
    {
        skipWhitespace(&cursor);
        char *endPtr = NULL;
        errno = 0;
        unsigned long long limVal = strtoull(cursor, &endPtr, 10);
        if (endPtr == cursor || errno == ERANGE)
        {
            pt_print_client_errorln(PT_STATSTR("Expected numeric value after LIMIT"));
            goto _fail;
        }
        limitNumResults = (size_t)limVal;
        cursor = endPtr;
    }

    skipWhitespace(&cursor);
    if (*cursor != '\0' && *cursor != ';') {

        pt_print_client_errorln(PT_STATSTR("Unexpected trailing tokens after SELECT (missing semicolon?) : "), PT_CSTR(cursor) ); // TODO: validate cursor has an end
        goto _fail;
    }



/*
    // TODO: Probably need these for subqueries as well
    eagledb_schema_get_field_types(db, selectFields, fieldTypes);

    for ( size_t i=0; i < numFields; i++ )
    {
        // Set the aggregates to all return a signed integer.
        //   TODO: AVG needs to use double. Can we be smarter about unsigned?
        if ( unlikely(selectComponents[i].componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD && selectComponents[i].asField.aggregateType > EAGLE_QUERY_COMPONENT_FIELD_NORMAL ) )
        {
            if ( selectComponents[i].asField.aggregateType == EAGLE_QUERY_COMPONENT_FIELD_AVG )
                fieldTypes[i] = EAGLE_SCHEMA_FIELD_TYPE_FLOAT;
            else
                fieldTypes[i] = EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED; // TODO: AVG needs a double type
        }
    }

*/


    searchResult = eagledb_search_with_filters(db,
                          tableName,
                          selectComponentsList,
                          componentAliasesPtr,
                          tableAliasFastHashes,
                          filterPtr,
                          joinsPtr,
                          sortByFieldsPtr,
                          groupByComponents,
                          limitNumResults,
                          fieldTypes
    );

    __process_search_result:

    if ( searchResult )
    {
        rows = searchResult->rows;
        numRows = searchResult->numRows;
    }

//    if ( hasFilter && filter.itemType == EAGLEFILTER_TYPE_MERGE_GROUP && filter.mergeGroup.groupMembers != NULL )
//        je_free(filter.mergeGroup.groupMembers);


//    if ( hasFilter && filter.itemType == EAGLEFILTER_TYPE_MERGE_GROUP && filter.mergeGroup.groupMembers != NULL )
//        je_free(filter.mergeGroup.groupMembers);

    /* print still uses the plain field names (for optional labels) and the
     * integer flags we built while parsing the SELECT list.
     */

#if 0
    printFilter(filterPtr);
#endif



    if ( likely(storeSearchResult == NULL ) )
    {

        if ( searchResult )
        {

            if ( printResults )
            {
                print_select_results(rows, numRows, numFields, fieldTypes);
            }

            eagle_search_result_free(searchResult);
        }

    }
    else
    {
        storeSearchResult->searchResult = searchResult;
        storeSearchResult->fieldTypes   = big_buffer_alloc( bigBuffer, sizeof(EagleSchema_Field_Type) * numFields );
        memcpy( storeSearchResult->fieldTypes, fieldTypes, sizeof(EagleSchema_Field_Type) * numFields );

    }

    handle_free_these_after_query( freeTheseAfterQuery);

    return 1;

_fail:

    handle_free_these_after_query( freeTheseAfterQuery);

    return 0;
}




static int executeCreateTable(EagleDB *db, sized_ptr_t cmd)
{
    const char *cursor = (const char*)SIZED_PTR(cmd);
    sized_ptr_t tableName;

    EagleSchema_Field_Collection *schemaFieldCollection = NULL;

    if (!matchKeyword(&cursor, "CREATE") || !matchKeyword(&cursor, "TABLE")) {
        pt_print_client_error(PT_STATSTR("Expected CREATE TABLE\n"));
        return 0;
    }

    tableName = parseIdentifier(&cursor);
    if ( SIZED_PTR_IS_NULL(tableName) ) {
        pt_print_client_error(PT_STATSTR("Missing table name in INSERT\n"));
        return 0;
    }

    do // do while 0 so we can break and keep optimizations
    {

        if ( matchChar( &cursor, '(' ) )
        {
            if ( matchChar( &cursor, ')' ) )
                break; // empty CREATE TABLE whatever()

            // We have a list of fields here

            sized_ptr_t  *fieldNames;
            EagleSchema_Field_Type *fieldTypes;

            sized_ptr_t fieldTypeStr;
            bool        didConvertStrToType;

            size_t numSchemaFields;

            fieldNames = alloca( sizeof(sized_ptr_t) * MAX_NUM_FIELDS );
            fieldTypes = alloca( sizeof(EagleSchema_Field_Type) * MAX_NUM_FIELDS );

            numSchemaFields = 0;

            do
            {
                fieldNames[ numSchemaFields ] = parseIdentifier(&cursor);
                if ( SIZED_PTR_IS_NULL(fieldNames[ numSchemaFields ]) )
                {
                    pt_print_client_error(PT_STATSTR("Missing field name in CREATE TABLE( [field1] [field1Type], [field2] [field2Type] )\n"));
                    return 0;
                }

                fieldTypeStr = parseIdentifier(&cursor);
                if ( SIZED_PTR_IS_NULL( fieldTypeStr ) )
                {
                    pt_print_client_error(PT_STATSTR("Missing field type for field in CREATE TABLE ( [field1] [field1Type], [field2] [field2Type] )\n"));
                    return 0;
                }

                fieldTypes[ numSchemaFields ] = parseFieldTypeFromStr( fieldTypeStr, &didConvertStrToType );

                if ( !didConvertStrToType )
                {
                    pt_print_client_error(PT_STATSTR("Unknown field type in CREATE TABLE! Supported types are: 'bytes (string/text/bytea/blob), integer (int/integer/numeric), uinteger (uint/unumeric), float (float, double, real)' \n"));
                    return 0;
                }

                numSchemaFields++;


            } while ( matchChar( &cursor, ',') );

            if ( ! matchChar( &cursor, ')' ) )
            {
                pt_print_client_error(PT_STATSTR("Missing close paren ')' on CREATE TABLE statement.\n") );
                return 0;
            }

            schemaFieldCollection = alloca( sizeof(EagleSchema_Field_Collection) + sizeof(EagleSchema_Field_Collection_Item) * numSchemaFields );

            sized_ptr_t_list fieldNamesList;

            fieldNamesList = sized_ptr_t_list_create( numSchemaFields, fieldNames);

            eagleschema_field_collection_create( fieldNamesList, fieldTypes, schemaFieldCollection );



        } // Has inner args

    } while(0);

    skipWhitespace( &cursor );

    if ( *cursor != ';' && *cursor != '\0' )
    {
        pt_print_client_errorln(PT_STATSTR("Junk at the end of CREATE TABLE statement: "), PT_CSTR(cursor)); // Validate cursor is null-terminated
        return 0;

    }

    eagledb_create_table(db, tableName, SIZED_PTR_LIST_NULL, NULL, schemaFieldCollection);

    return 1;

//fail:
    return 0;
}

static int executeDropTable(EagleDB *db, sized_ptr_t cmd)
{
    const char *cursor = (const char*) SIZED_PTR(cmd);
    sized_ptr_t tableName;

    if (!matchKeyword(&cursor, "DROP") || !matchKeyword(&cursor, "TABLE"))
    {
        pt_print_client_error(PT_STATSTR("Expected DROP TABLE\n"));
        return 0;
    }

    tableName = parseIdentifier(&cursor);
    if (SIZED_PTR_IS_NULL(tableName))
    {
        pt_print_client_error(PT_STATSTR("Missing table name in DROP TABLE\n"));
        return 0;
    }

    bool success = eagledb_drop_table(db, tableName);
    if (!success)
    {
//        pt_print_client_error(PT_STATSTR("Failed to drop table.\n"));
        return 0;
    }

    return 1;
}

static int executeOptimizeTable(EagleDB *db, sized_ptr_t cmd)
{
    const char *cursor = (const char*)SIZED_PTR(cmd);
    sized_ptr_t tableName;

    if (!matchKeyword(&cursor, "OPTIMIZE") || !matchKeyword(&cursor, "TABLE"))
    {
        pt_print_client_error(PT_STATSTR("Expected OPTIMIZE TABLE\n"));
        return 0;
    }

    tableName = parseIdentifier(&cursor);
    if (SIZED_PTR_IS_NULL(tableName))
    {
        pt_print_client_error(PT_STATSTR("Missing table name in DROP TABLE\n"));
        return 0;
    }

    bool success;

    success = eagledb_optimize_table(db, tableName);

    if ( success )
    {
        puts("Optimized table.\n");
    }

    return 1;
}

static int executeSave(EagleDB *db, sized_ptr_t cmd)
{
    const char *cursor = (const char*) SIZED_PTR(cmd);

    if (!matchKeyword(&cursor, "SAVE"))
    {
        pt_print_client_error(PT_STATSTR("Expected SAVE\n"));
        return 0;
    }

    /* SAVE AS is dispatched separately by the command router. */
    if (LOADED_DB_FILENAME == NULL)
    {
        pt_print_client_error(PT_STATSTR("No database filename set. Use SAVE AS <file> first.\n"));
        return 0;
    }

    eagle_database_store_save(db, LOADED_DB_FILENAME);
    return 1;
}

static int executeSaveAs(EagleDB *db, sized_ptr_t cmd)
{
    const char *cursor = (const char*) SIZED_PTR(cmd);
    const char *filenameStart = NULL;
    size_t filenameLen = 0;
    char *filenameCopy = NULL;

    if (!matchKeyword(&cursor, "SAVE") || !matchKeyword(&cursor, "AS"))
    {
        pt_print_client_error(PT_STATSTR("Expected SAVE AS\n"));
        return 0;
    }

    skipWhitespace(&cursor);

    if (*cursor == '\0' || *cursor == ';') {
        pt_print_client_error(PT_STATSTR("Missing filename after SAVE AS\n"));
        return 0;
    }

    if (*cursor == '\'' || *cursor == '"')
    {
        char quote = *cursor;
        cursor++; // quote
        filenameStart = cursor;

        while (*cursor != '\0' && *cursor != quote) {
            cursor++;
        }
        if (*cursor != quote)
        {
            pt_print_client_error(PT_STATSTR("Unterminated quote in SAVE AS filename\n"));
            return 0;
        }
        filenameLen = (size_t ) (cursor - filenameStart);
        cursor++;
    }
    else
    {
        filenameStart = cursor;
        while (*cursor != '\0' && *cursor != ';' && !isspace((unsigned char)*cursor))
        {
            cursor++;
        }
        filenameLen = (size_t) (cursor - filenameStart);
    }

    if (filenameLen == 0)
    {
        pt_print_client_error(PT_STATSTR("Empty filename after SAVE AS\n"));
        return 0;
    }

    filenameCopy = je_malloc(filenameLen + 1);

    memcpy(filenameCopy, filenameStart, filenameLen);
    filenameCopy[filenameLen] = '\0';

    if (LOADED_DB_FILENAME != NULL)
    {
        je_free(LOADED_DB_FILENAME);
    }
    LOADED_DB_FILENAME = filenameCopy;

    eagle_database_store_save(db, filenameCopy);


    return 1;
}

static int executeHelp(void)
{

    static const char helpText[] =
        "\n"
        "Eagle SQL Client — available commands\n"
        "\n"
        "  SELECT col (alias), ... FROM table (tablealias) (INNER/LEFT JOIN...) (WHERE ...) (ORDER/GROUP BY ...) (LIMIT n)\n"
        "      Query a table\n"
        "\n"
        "  INSERT INTO table (col, ...) VALUES (val, ...)\n"
        "      Insert a single row.\n"
        "  INSERT INTO table (col, ...) VALUES (val, ...) (val2, ...) (val3, ...)\n"
        "      Insert several rows\n"
        "  INSERT INTO table (col, ...) SELECT (val, ...)\n"
        "      Insert several rows from results of a selection\n"
        "\n"
        "  UPDATE table SET col=val, ... (WHERE ...)\n"
        "      Update matching rows.\n"
        "\n"
        "  DELETE FROM table [WHERE ...]\n"
        "      Delete matching rows.\n"
        "\n"
        "  CREATE TABLE name\n"
        "      Create an empty table.\n"
        "  CREATE TABLE name ( field1 field1ype, field2 field2type, ...)\n"
        "      Create a table with a set of default typed fields (string/bytes|integer/numeric|uinteger/unumeric|float/real)\n"
        "\n"
        "  DROP TABLE name\n"
        "      Drop a table.\n"
        "\n"
        "  ADD INDEX ON table fieldname type\n"
        "      Add an index on fieldname, using a given index type (bytes/numeric/unumeric/float)\n"
        "\n"
        "  REMOVE INDEX ON table field\n"
        "      Remove an index.\n"
        "\n"
        "  ADD GENERATOR ON table fieldname (sequence|uuid)\n"
        "      Add a generator to a given table, using a given field name. Generator type may be sequence for incrementing integers, or uuid for generated uuids.\n"
        "        Can inherit existing field data if existing fieldname is given\n"
        "\n"
        "  REMOVE GENERATOR ON table fieldname\n"
        "      Removes a generator from a given table, using a given field name.\n"
        "\n"
        "  ADD FIELD TYPE ON table fieldname (bytes|integer|uinteger|float)\n"
        "      Add a schema field type definition to a field on table. Will error if a field type is already set.\n"
        "        Does not perform conversions or change index type (todo).\n"
        "      Use SET FIELD TYPE to set unconditionally\n"
        "\n"
        "  SET FIELD TYPE ON table fieldname (bytes|integer|uinteger|float)\n"
        "      Sets a schema field type definition to a field on table, overwriting whatever previous value was present.\n"
        "        Does not perform conversions or change index type (todo).\n"
        "      Use ADD FIELD TYPE for additional safety\n"
        "\n"
        "  REMOVE FIELD TYPE ON table fieldname (bytes|integer|uinteger|float)\n"
        "      Removes a schema field type definition to a field on table, reverting it to default which will be used as 'bytes'.\n"
        "        Does not perform conversions or change index type (todo).\n"
        "\n"
        "  OPTIMIZE TABLE name\n"
        "      Optimizes a table. Rebuilds and optimizes table\n"
        "\n"
        "  SAVE\n"
        "      Write the current database to the sticky filename.\n"
        "\n"
        "  SAVE AS filename\n"
        "      Write the current database to <filename> and make it the new\n"
        "      sticky name.  (Quoted or unquoted names are accepted.)\n"
        "\n"
        "  ECHO text\n"
        "      Echos the text back to the client. Useful for debugging.\n"
        "\n"
        "  INCLUDE filename.sql\n"
        "      Includes and executes another sql file at this point. \n"
        "      Only valid for the standalone client.\n"
        "\n"
        "  HELP\n"
        "      Show this list.\n"
        "\n"
        "  quit  /  exit  /  q\n"
        "      Exit the client.  If a sticky filename is set, the database is\n"
        "      automatically saved before exit.\n"
        "\n"
        "  FORTUNE\n"
        "      Spin the wheel and find out?\n"
        "\n";

    pt_print_client_output(PT_SIZED_PTR( sized_ptr_t_create(helpText, sizeof(helpText)) ) );

    return 1;
}

static int executeAddIndex(EagleDB *db, const char *cursor)
{
    sized_ptr_t tableName;
    sized_ptr_t indexedFieldName;
    EagleTableIndex_Type indexType;

    sized_ptr_t indexedFieldTypeStr;

    // NOTE: Already matched "ADD INDEX" by the time we got here

    if ( !matchKeyword(&cursor, "ON"))
    {
        pt_print_client_error(PT_STATSTR("Expected ADD INDEX ON [tableName] [indexFieldName] [indexType]\n"));
        return 0;
    }

    // [tableName]
    tableName = parseIdentifier(&cursor);
    if ( SIZED_PTR_IS_NULL(tableName))
    {
        pt_print_client_error(PT_STATSTR("Missing table name in ADD INDEX ON\n"));
        return 0;
    }


    // [indexFieldName]
    indexedFieldName = parseIdentifier(&cursor);
    if ( SIZED_PTR_IS_NULL(indexedFieldName) )
    {
        pt_print_client_error(PT_STATSTR("Missing field name in ADD INDEX\n"));
        return 0;
    }

    // [indexType]
    indexedFieldTypeStr = parseIdentifier(&cursor);
    if ( SIZED_PTR_IS_NULL(indexedFieldTypeStr) )
    {
        pt_print_client_error(PT_STATSTR("Missing index type in ADD INDEX\n"));
        return 0;
    }


    // TODO: Pick one!
    if ( strncasecmp(indexedFieldTypeStr.ptr, "bytes", indexedFieldTypeStr.ptrSize) == 0 ||
                strncasecmp(indexedFieldTypeStr.ptr, "string", indexedFieldTypeStr.ptrSize) == 0 ||
                strncasecmp(indexedFieldTypeStr.ptr, "text", indexedFieldTypeStr.ptrSize) == 0
    )
    {
        indexType = EAGLETABLE_INDEX_TYPE_BYTES;

    }
    // These will capture "numeric" and "int" TODO: Something better than .ptrSize, even though it works in our favour now, "int6" shouldn't work.
    else if ( strncasecmp(indexedFieldTypeStr.ptr, "numeric64", indexedFieldTypeStr.ptrSize) == 0  ||
                strncasecmp(indexedFieldTypeStr.ptr, "int64", indexedFieldTypeStr.ptrSize) == 0 )
    {
        indexType =  EAGLETABLE_INDEX_TYPE_NUMERIC64_SIGNED;

    }
    else if ( strncasecmp(indexedFieldTypeStr.ptr, "unumeric64", indexedFieldTypeStr.ptrSize) == 0  ||
                strncasecmp(indexedFieldTypeStr.ptr, "uint64", indexedFieldTypeStr.ptrSize) == 0 )
    {
        indexType =  EAGLETABLE_INDEX_TYPE_NUMERIC64_UNSIGNED;

    }
    else if ( strncasecmp(indexedFieldTypeStr.ptr, "float", indexedFieldTypeStr.ptrSize) == 0 ||
                strncasecmp(indexedFieldTypeStr.ptr, "real", indexedFieldTypeStr.ptrSize) == 0 ||
                strncasecmp(indexedFieldTypeStr.ptr, "double", indexedFieldTypeStr.ptrSize) == 0
    )
    {
        indexType = EAGLETABLE_INDEX_TYPE_NUMERIC64_FLOAT;
    }


    else
    {
        pt_print_client_error(PT_STATSTR("Unknown index type in ADD INDEX\n"));
        return 0;
    }

    bool success = eagledb_add_index_by_name(db, tableName, indexType, indexedFieldName);
    if ( !success )
    {
//        pt_print_client_error(PT_STATSTR("Failed to add index."));
        return 0;
    }

    return 1;

//fail:
    return 0;
}

static int executeRemoveIndex(EagleDB *db, const char *cursor)
{
    sized_ptr_t tableName;
    sized_ptr_t indexedFieldName;

    // Already matched "REMOVE INDEX"
    if (!matchKeyword(&cursor, "ON")) {
        pt_print_client_error(PT_STATSTR("Expected REMOVE INDEX ON [tableName] [indexFieldName]\n"));
        return 0;
    }

    tableName = parseIdentifier(&cursor);
    if ( SIZED_PTR_IS_NULL(tableName)) {
        pt_print_client_error(PT_STATSTR("Missing table name in REMOVE INDEX ON\n"));
        return 0;
    }


    indexedFieldName = parseIdentifier(&cursor);
    if ( SIZED_PTR_IS_NULL(indexedFieldName) ) {
        pt_print_client_error(PT_STATSTR("Missing field name in REMOVE INDEX ON\n"));
        return 0;
    }


    bool success = eagledb_remove_index_by_name(db, tableName, indexedFieldName);
    if ( !success )
    {
//        pt_print_client_error(PT_STATSTR("Failed to remove index."));
        return 0;
    }


    return 1;

//fail:
    return 0;
}


static int executeAddGenerator(EagleDB *db, const char *cursor)
{
    sized_ptr_t tableName;
    sized_ptr_t generatorFieldName;


    EagleGenerator_Type generatorType;

    sized_ptr_t generatorFieldTypeStr;

    // NOTE: Already matched "ADD GENERATOR" by the time we got here

    if ( !matchKeyword(&cursor, "ON")) {
        pt_print_client_error(PT_STATSTR("Expected ADD GENERATOR ON [tableName] [fieldName] [(sequence|uuid)]\n"));
        return 0;
    }

    // [tableName]
    tableName = parseIdentifier(&cursor);
    if ( SIZED_PTR_IS_NULL(tableName)) {
        pt_print_client_error(PT_STATSTR("Missing table name in ADD GENERATOR ON\n"));
        return 0;
    }


    // [ generatorFieldName ]
    generatorFieldName = parseIdentifier(&cursor);
    if ( SIZED_PTR_IS_NULL(generatorFieldName) ) {
        pt_print_client_error(PT_STATSTR("Missing field name in ADD GENERATOR\n"));
        return 0;
    }


    // [ generatorType ]
    generatorFieldTypeStr = parseIdentifier(&cursor);
    if ( SIZED_PTR_IS_NULL(generatorFieldTypeStr) )
    {
        pt_print_client_error(PT_STATSTR("Missing index type in ADD GENERATOR\n"));
        return 0;
    }

    if ( strncasecmp(generatorFieldTypeStr.ptr, "seq", generatorFieldTypeStr.ptrSize) == 0 ||
         strncasecmp(generatorFieldTypeStr.ptr, "sequence", generatorFieldTypeStr.ptrSize) == 0
    )
        generatorType = EAGLE_GENERATOR_TYPE_SEQUENCE;

    else if ( strncasecmp(generatorFieldTypeStr.ptr, "uuid", generatorFieldTypeStr.ptrSize) == 0 )
        generatorType = EAGLE_GENERATOR_TYPE_UUID;
    else
    {
        pt_print_client_error(PT_STATSTR("Unknown generator type! Supported types are: 'sequence (or seq), uuid' \n"));
        return 0;
    }

    bool success;

    if ( generatorType == EAGLE_GENERATOR_TYPE_SEQUENCE )
    {
        success = eagledb_add_generator_sequence_by_name( db, tableName, generatorFieldName );
    }
    else
        success = eagledb_add_generator_uuid_by_name( db, tableName, generatorFieldName );

    if ( !success )
    {
//        pt_print_client_error(PT_STATSTR("Failed to add index."));
        return 0;
    }

    return 1;

}


static int executeRemoveGenerator(EagleDB *db, const char *cursor)
{
    sized_ptr_t tableName;
    sized_ptr_t generatorFieldName;


    EagleGenerator_Type generatorType;

    sized_ptr_t generatorFieldTypeStr;

    // NOTE: Already matched "REMOVE GENERATOR" by the time we got here

    if ( !matchKeyword(&cursor, "ON"))
    {
        pt_print_client_error(PT_STATSTR("Expected REMOVE GENERATOR ON [tableName] [fieldName] [(sequence|uuid)]\n"));
        return 0;
    }

    // [tableName]
    tableName = parseIdentifier(&cursor);
    if ( SIZED_PTR_IS_NULL(tableName))
    {
        pt_print_client_error(PT_STATSTR("Missing table name in REMOVE GENERATOR ON\n"));
        return 0;
    }


    // [ generatorFieldName ]
    generatorFieldName = parseIdentifier(&cursor);
    if ( SIZED_PTR_IS_NULL(generatorFieldName) )
    {
        pt_print_client_error(PT_STATSTR("Missing field name in REMOVE GENERATOR\n"));
        return 0;
    }


    // [ generatorType ]
    generatorFieldTypeStr = parseIdentifier(&cursor);
    if ( SIZED_PTR_IS_NULL(generatorFieldTypeStr) )
    {
        pt_print_client_error(PT_STATSTR("Missing index type in REMOVE GENERATOR\n"));
        return 0;
    }

    if ( strncasecmp(generatorFieldTypeStr.ptr, "seq", generatorFieldTypeStr.ptrSize) == 0 ||
         strncasecmp(generatorFieldTypeStr.ptr, "sequence", generatorFieldTypeStr.ptrSize) == 0
    )
        generatorType = EAGLE_GENERATOR_TYPE_SEQUENCE;

    else if ( strncasecmp(generatorFieldTypeStr.ptr, "uuid", generatorFieldTypeStr.ptrSize) == 0 )
        generatorType = EAGLE_GENERATOR_TYPE_UUID;
    else
    {
        pt_print_client_error(PT_STATSTR("Unknown generator type! Supported types are: 'sequence (or seq), uuid' \n"));
        return 0;
    }

    bool success;

    if ( generatorType == EAGLE_GENERATOR_TYPE_SEQUENCE )
    {
        success = eagledb_remove_generator_sequence_by_name( db, tableName, generatorFieldName );
    }
    else
        success = eagledb_remove_generator_uuid_by_name( db, tableName, generatorFieldName );

    if ( !success )
    {
//        pt_print_client_error(PT_STATSTR("Failed to add index."));
        return 0;
    }

    return 1;


}

static EagleSchema_Field_Type parseFieldTypeFromStr( sized_ptr_t fieldTypeStr, bool *outSuccess )
{
    EagleSchema_Field_Type fieldType = 0;
    bool success = false;

    char *fieldTypeStrData = SIZED_PTR_AS(fieldTypeStr, char *);
    size_t fieldTypeStrLen    = SIZED_PTR_SIZE(fieldTypeStr);


    if ( strncasecmp(fieldTypeStrData, "bytes", fieldTypeStrLen) == 0 ||
         strncasecmp(fieldTypeStrData, "string", fieldTypeStrLen) == 0 ||
         strncasecmp(fieldTypeStrData, "text", fieldTypeStrLen) == 0 ||
         strncasecmp(fieldTypeStrData, "clob", fieldTypeStrLen) == 0 ||
         strncasecmp(fieldTypeStrData, "blob", fieldTypeStrLen) == 0 ||
         strncasecmp(fieldTypeStrData, "bytea", fieldTypeStrLen) == 0
        )
    {
        fieldType = EAGLE_SCHEMA_FIELD_TYPE_BYTES;
        success = true;
    }
    else if ( strncasecmp(fieldTypeStrData, "integer", fieldTypeStrLen) == 0 ||
              strncasecmp(fieldTypeStrData, "int", fieldTypeStrLen) == 0 ||
              strncasecmp(fieldTypeStrData, "numeric", fieldTypeStrLen) == 0
            )
    {
        fieldType = EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED;
        success = true;
    }
    else if ( strncasecmp(fieldTypeStrData, "uinteger", fieldTypeStrLen) == 0 ||
              strncasecmp(fieldTypeStrData, "uint", fieldTypeStrLen) == 0 ||
              strncasecmp(fieldTypeStrData, "unumeric", fieldTypeStrLen) == 0
            )
    {
        fieldType = EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED;
        success = true;
    }
    else if ( strncasecmp(fieldTypeStrData, "float", fieldTypeStrLen) == 0  ||
              strncasecmp(fieldTypeStrData, "double", fieldTypeStrLen) == 0 ||
              strncasecmp(fieldTypeStrData, "real", fieldTypeStrLen) == 0
            )
    {
        fieldType = EAGLE_SCHEMA_FIELD_TYPE_FLOAT;
        success = true;
    }


    *outSuccess = success;
    return fieldType;

}

static int executeAddFieldType(EagleDB *db, const char *cursor)
{
    EagleQueryComponent fieldComponent;
    sized_ptr_t tableName;
    sized_ptr_t fieldName;


    EagleSchema_Field_Type fieldType;

    sized_ptr_t fieldTypeStr;

    if ( !matchKeyword(&cursor, "ON"))
    {
        pt_print_client_error(PT_STATSTR("Expected ADD FIELD TYPE ON [tableName] [fieldName] [type]\n"));
        return 0;
    }


    // [tableName]
    tableName = parseIdentifier(&cursor);
    if ( SIZED_PTR_IS_NULL(tableName))
    {
        pt_print_client_error(PT_STATSTR("Missing table name in ADD FIELD TYPE ON [tableName] [fieldName] [type]\n"));
        return 0;
    }


    // [ fieldName ]
    fieldName = parseIdentifier(&cursor);
    if ( SIZED_PTR_IS_NULL(fieldName) )
    {
        pt_print_client_error(PT_STATSTR("Missing field name in ADD FIELD TYPE ON [tableName] [fieldName] [type]\n"));
        return 0;
    }


    // [ fieldType ]
    fieldTypeStr = parseIdentifier(&cursor);
    if ( SIZED_PTR_IS_NULL(fieldTypeStr) )
    {
        pt_print_client_error(PT_STATSTR("Missing field type in ADD FIELD TYPE ON [tableName] [fieldName] [type]\n"));
        return 0;
    }

    bool parsedFieldTypeSuccess;

    fieldType = parseFieldTypeFromStr( fieldTypeStr, &parsedFieldTypeSuccess );

    if ( !parsedFieldTypeSuccess )
    {
        pt_print_client_error(PT_STATSTR("Unknown field type! Supported types are: 'bytes (string/text), integer (int/numeric), uinteger (uint/numeric), float (double/real)' \n"));
        return 0;
    }

    fieldComponent.componentType = EAGLE_QUERY_COMPONENT_TYPE_FIELD;

    fieldComponent.asField.fieldName = fieldName;
    fieldComponent.asField.tableName = tableName;

    bool success;

    success = eagledb_schema_add_field_type_on_table( db, fieldComponent, fieldType );

    if ( !success )
    {
        return 0;
    }

    return 1;

}

static int executeSetFieldType(EagleDB *db, const char *cursor)
{
    EagleQueryComponent fieldComponent;
    sized_ptr_t tableName;
    sized_ptr_t fieldName;


    EagleSchema_Field_Type fieldType;

    sized_ptr_t fieldTypeStr;

    if ( !matchKeyword(&cursor, "ON"))
    {
        pt_print_client_error(PT_STATSTR("Expected SET FIELD TYPE ON [tableName] [fieldName] [type]\n"));
        return 0;
    }


    // [tableName]
    tableName = parseIdentifier(&cursor);
    if ( SIZED_PTR_IS_NULL(tableName))
    {
        pt_print_client_error(PT_STATSTR("Missing table name in SET FIELD TYPE ON [tableName] [fieldName] [type]\n"));
        return 0;
    }


    // [ fieldName ]
    fieldName = parseIdentifier(&cursor);
    if ( SIZED_PTR_IS_NULL(fieldName) )
    {
        pt_print_client_error(PT_STATSTR("Missing field name in SET FIELD TYPE ON [tableName] [fieldName] [type]\n"));
        return 0;
    }


    // [ fieldType ]
    fieldTypeStr = parseIdentifier(&cursor);
    if ( SIZED_PTR_IS_NULL(fieldTypeStr) )
    {
        pt_print_client_error(PT_STATSTR("Missing field type in SET FIELD TYPE ON [tableName] [fieldName] [type]\n"));
        return 0;
    }

    bool parsedFieldTypeSuccess;

    fieldType = parseFieldTypeFromStr( fieldTypeStr, &parsedFieldTypeSuccess );

    if ( !parsedFieldTypeSuccess )
    {
        pt_print_client_error(PT_STATSTR("Unknown field type! Supported types are: 'bytes (string/text), integer (int/numeric), uinteger (uint/numeric)' \n"));
        return 0;
    }

    fieldComponent.componentType = EAGLE_QUERY_COMPONENT_TYPE_FIELD;

    fieldComponent.asField.fieldName = fieldName;
    fieldComponent.asField.tableName = tableName;

    bool success;

    success = eagledb_schema_set_field_type_on_table( db, fieldComponent, fieldType );

    if ( !success )
    {
        return 0;
    }

    return 1;

}

static int executeRemoveFieldType(EagleDB *db, const char *cursor)
{
    EagleQueryComponent fieldComponent;
    sized_ptr_t tableName;
    sized_ptr_t fieldName;

    if ( !matchKeyword(&cursor, "ON"))
    {
        pt_print_client_error(PT_STATSTR("Expected REMOVE FIELD TYPE ON [tableName] [fieldName]\n"));
        return 0;
    }


    // [tableName]
    tableName = parseIdentifier(&cursor);
    if ( SIZED_PTR_IS_NULL(tableName))
    {
        pt_print_client_error(PT_STATSTR("Missing table name in REMOVE FIELD TYPE ON [tableName] [fieldName]\n"));
        return 0;
    }


    // [ fieldName ]
    fieldName = parseIdentifier(&cursor);
    if ( SIZED_PTR_IS_NULL(fieldName) )
    {
        pt_print_client_error(PT_STATSTR("Missing field name in REMOVE FIELD TYPE ON [tableName] [fieldName]\n"));
        return 0;
    }


    fieldComponent.componentType = EAGLE_QUERY_COMPONENT_TYPE_FIELD;

    fieldComponent.asField.fieldName = fieldName;
    fieldComponent.asField.tableName = tableName;

    bool success;

    success = eagledb_schema_remove_field_type_on_table( db, fieldComponent );

    if ( !success )
    {
        return 0;
    }

    return 1;

}


static int executeAdd(EagleDB *db, sized_ptr_t cmd)
{
    const char *cursor = (const char*)SIZED_PTR(cmd);


    matchKeyword( &cursor, "ADD");

    if ( matchKeyword( &cursor, "INDEX" ) )
        return executeAddIndex( db, cursor);

    else if (matchKeyword( &cursor, "GENERATOR" ) )
        return executeAddGenerator( db, cursor);

    else if ( matchKeyword( &cursor, "FIELD" ) )
    {
        if ( ! matchKeyword( &cursor, "TYPE") )
        {
            pt_print_client_error(PT_STATSTR("Expected ADD FIELD TYPE, but missing TYPE keyword.\n"));
            return 0;
        }
        return executeAddFieldType(db, cursor);
    }
    else
    {
        pt_print_client_errorln(PT_STATSTR("MALFORMED ADD COMMAND! Expected '''ADD (INDEX|GENERATOR|FIELD)''' but got "), PT_CSTR(cursor - 3 ));
        return 0;
    }

}

static int executeRemove(EagleDB *db, sized_ptr_t cmd)
{

    const char *cursor = (const char*) SIZED_PTR(cmd);

    cursor += 6; // Move past the "REMOVE"

    if ( matchKeyword( &cursor, "INDEX" ) )
        return executeRemoveIndex( db, cursor);

    else if (matchKeyword( &cursor, "GENERATOR" ) )
        return executeRemoveGenerator( db, cursor);
    else if ( matchKeyword( &cursor, "FIELD" ) )
    {
        if ( ! matchKeyword( &cursor, "TYPE") )
        {
            pt_print_client_error(PT_STATSTR("Expected REMOVE FIELD TYPE, but missing TYPE keyword.\n"));
            return 0;
        }
        return executeRemoveFieldType(db, cursor);
    }
    else
    {
        pt_print_client_error(PT_STATSTR("MALFORMED REMOVE COMMAND! Expected '''REMOVE (INDEX|GENERATOR|FIELD)'''\n"));
        return 0;
    }

}

static int executeSet(EagleDB *db, sized_ptr_t cmd)
{

    const char *cursor = (const char*) SIZED_PTR(cmd);

    cursor += 3; // Move past the "SET"

    if ( matchKeyword( &cursor, "FIELD" ) )
    {
        if ( ! matchKeyword( &cursor, "TYPE") )
        {
            pt_print_client_error(PT_STATSTR("Expected SET FIELD TYPE, but missing TYPE keyword.\n"));
            return 0;
        }
        return executeSetFieldType(db, cursor);
    }
    else
    {
        pt_print_client_error(PT_STATSTR("MALFORMED SET COMMAND! Expected '''SET (FIELD)'''\n"));
        return 0;
    }

}

static int executeInsert(EagleDB *db, sized_ptr_t cmd, char **bigBuffer)
{
    const char *cursor = (const char*)SIZED_PTR(cmd);
    sized_ptr_t tableName;
    sized_ptr_t *fieldNames = NULL;

    size_t numFields = 0;
    size_t i;
    record_id_t newId;

    if (!matchKeyword(&cursor, "INSERT") || !matchKeyword(&cursor, "INTO"))
    {
        pt_print_client_error(PT_STATSTR("Expected INSERT INTO\n"));
        return 0;
    }

    tableName = parseIdentifier(&cursor);
    if ( SIZED_PTR_IS_NULL(tableName) )
    {
        pt_print_client_error(PT_STATSTR("Missing table name in INSERT\n"));
        return 0;
    }

    if (!matchChar(&cursor, '('))
    {
        pt_print_client_error(PT_STATSTR("Expected '(' after table name in INSERT\n"));
        return 0;
    }

    fieldNames = big_buffer_alloc(bigBuffer, MAX_NUM_FIELDS * sizeof(sized_ptr_t));

    /* field list */
    do {
        sized_ptr_t ident;

        ident = parseIdentifier(&cursor);
        if ( SIZED_PTR_IS_NULL(ident) )
        {
            pt_print_client_error(PT_STATSTR("Invalid field name in INSERT column list\n"));
            goto fail;
        }
        fieldNames[numFields] = ident;
        numFields++;
    } while (matchChar(&cursor, ','));

    if (!matchChar(&cursor, ')'))
    {
        pt_print_client_error(PT_STATSTR("Expected ')' after INSERT column list\n"));
        goto fail;
    }

    if ( unlikely(numFields == 0 ) )
    {
        pt_print_client_error( PT_STATSTR("No fields in insert.\n") );
        goto fail;
    }

    if ( likely( matchKeyword(&cursor, "VALUES")) )
    {
        // INSERT INTO tableName (a, b, c) VALUES ( x, y, z )

__start_values:

        if (!matchChar(&cursor, '('))
        {
            pt_print_client_error(PT_STATSTR("Expected '(' after VALUES\n"));
            goto fail;
        }

        EagleQueryComponent_Constant fieldValueConstantComponents[numFields];


        for (i = 0; i < numFields; i++)
        {
            sized_ptr_t strVal;

            uint64_t numVal;

            if (i > 0 && !matchChar(&cursor, ',')) {
                pt_print_client_error(PT_STATSTR("Expected ',' between INSERT values\n"));
                goto fail;
            }


            if ( likely( ! matchChar( &cursor, '(' ) ) )
            {
                // A straight value, no subquery

                sized_ptr_t thisValue;

                if ( *cursor == '\'' || *cursor == '"' )
                {
                    if ( ! parse_quoted_value( &cursor, &thisValue, bigBuffer ) )
                    {
                        pt_print_client_error(PT_STATSTR("Invalid quoted value in INSERT VALUES list\n"));
                        goto fail;
                    }

                    fieldValueConstantComponents[i] = (EagleQueryComponent_Constant) { .data = thisValue, .dataType = EAGLE_SCHEMA_FIELD_TYPE_BYTES };

                }
                else
                {
                    uint64_t parsedNumber;
                    bool isNull;
                    EagleSchema_Field_Type thisConstantType;

                    if ( ! parse_unquoted_value( &cursor, &parsedNumber, &isNull, &thisConstantType ) )
                    {
                        pt_print_client_errorln( PT_STATSTR("Failed to parse unquoted value at: " ), PT_CSTR(cursor) );
                        goto fail;
                    }

                    if ( unlikely(isNull ) )
                        fieldValueConstantComponents[i] = (EagleQueryComponent_Constant) { .data =SIZED_PTR_NULL, .dataType = EAGLE_SCHEMA_FIELD_TYPE_NULL };
                    else
                    {
                        uint64_t *numberStorage;
                        numberStorage = big_buffer_alloc(bigBuffer, sizeof(uint64_t) );

                        // Copy the raw data, it is already converted.
                        memcpy( numberStorage, & parsedNumber, sizeof(uint64_t) );
                        fieldValueConstantComponents[i] = (EagleQueryComponent_Constant) { .data=sized_ptr_t_create( numberStorage, sizeof(uint64_t) ), .dataType = thisConstantType };

                    }
                }
            }
            else
            {
                EagleSearchResult_Stored storedResult;

                bool searchResultSuccess;

                storedResult = runSubQueryAtCursor(db, &cursor, bigBuffer, &searchResultSuccess );

                // Don't print an error message here, we don't want to overwrite whatever select said. TODO: Fix error handling
                if ( ! searchResultSuccess )
                    goto fail;

                EagleSearchResult *searchResult;
                EagleSchema_Field_Type *fieldTypes;

                searchResult = storedResult.searchResult;
                fieldTypes   = storedResult.fieldTypes;

                size_t numSelectResultRows = 0;
                size_t numSelectResultCols = 0;
                EagleTableRecord_Field **searchRows = NULL;

                if ( searchResult )
                {
                    searchRows = searchResult->rows;

                    numSelectResultRows = searchResult->numRows;
                    numSelectResultCols = searchResult->numCols;
                }

                if ( unlikely( numSelectResultRows != 1 ) )
                {
                    pt_print_client_errorln(PT_STATSTR("Expected 1 row result from subquery, got: "), PT_UINT64(numSelectResultRows));

                    if ( searchResult )
                        eagle_search_result_free(searchResult);

                    goto fail;
                }

                if ( unlikely( numSelectResultCols ) != 1 )
                {
                    pt_print_client_errorln(PT_STATSTR("Expected 1 column in row result from subquery, got: "), PT_UINT64(numSelectResultCols));

                    if ( searchResult )
                        eagle_search_result_free(searchResult);

                    goto fail;
                }


                EagleTableRecord_Field *matchedFieldPtr;

                matchedFieldPtr =  & searchRows[0][0];

                fieldValueConstantComponents[i] = ( EagleQueryComponent_Constant ) {
                    .data = sized_ptr_t_create( matchedFieldPtr->ptr, matchedFieldPtr->ptrSize),
                    .dataType = fieldTypes[0],
                };

            }

        }

        if (!matchChar(&cursor, ')')) {
            pt_print_client_error(PT_STATSTR("Expected ')' after INSERT VALUES list\n"));
            goto fail;
        }

        newId = sqlmode_insert(db,
                           tableName,
                           fieldNames, fieldValueConstantComponents, numFields
        );


        if ( matchChar(&cursor, ',') )
            goto __start_values;

    }
    else
    {
        if ( ! isNextKeyword( cursor, "SELECT" ) )
        {
            pt_print_client_error(PT_STATSTR("Expected either '''INSERT INTO [tableName](fields) VALUES'''  or '''INSERT INTO [tableName]( [fields] ) SELECT'''\n"));
            goto fail;
        }

        //INSERT INTO tableName ( a, b, c ) SELECT

        sized_ptr_t selectStatement;

        selectStatement.ptr = cursor;
        selectStatement.ptrSize = cmd.ptrSize - ( cursor - (char*)cmd.ptr);

        EagleSearchResult_Stored storedResult;


        int selectSuccess;

        selectSuccess = executeSelect(db, selectStatement, bigBuffer, &storedResult, false);

        if ( ! selectSuccess )
        {
            pt_print_client_error(PT_STATSTR("\n  Failed to run sub-select for values to INSERT. Look above for reasons why.\n"));
            goto fail;
        }

        EagleSearchResult *selectResult;

        selectResult = storedResult.searchResult;

        if ( selectResult == NULL )
        {
            // No results, just complete.
            goto _end_success;
        }

        EagleTableRecord_Field **selectRows;
        EagleSchema_Field_Type *fieldTypes;

        size_t numSelectRows;
        size_t numSelectCols;

        selectRows = selectResult->rows;

        fieldTypes = storedResult.fieldTypes;

        numSelectRows = selectResult->numRows;
        numSelectCols = selectResult->numCols;

        if ( numSelectCols != numFields )
        {
            pt_print_client_error(PT_STATSTR("Failed to INSERT INTO..SELECT. INSERT expected "),
                                    PT_UINT64(numFields),
                                    PT_STATSTR("columns, but SELECT returned "),
                                    PT_UINT64(numSelectCols),
                                    PT_STATSTR(" columns!\n")
            );

            eagle_search_result_free(selectResult);

            goto fail;
        }

        EagleQueryComponent_Constant fieldValueConstantComponents[numFields];


        size_t numInserted = 0;
        // TODO batch these inserts instead of one-at-a-time

        for ( size_t curRowNum=0; curRowNum < numSelectRows; curRowNum++ )
        {
            EagleTableRecord_Field *thisRow;

            thisRow = selectRows[ curRowNum ];

            for ( size_t curColNum=0; curColNum < numSelectCols; curColNum++ )
            {
                // Safe to reference without copy, because these will not change if the record is deleted or updated, they will be delayed free
                //      and new values are on new pointers

                sized_ptr_t thisData;

                thisData = sized_ptr_t_create( thisRow[ curColNum].ptr,thisRow[curColNum].ptrSize);

                fieldValueConstantComponents[ curColNum ] = (EagleQueryComponent_Constant) { .data = thisData, .dataType= fieldTypes[curColNum] };

            }

            // TODO: Check that insert was successful
            // TODO: We can easily use insert_multi here instead of one-at-a-time
            newId = sqlmode_insert(db,
                               tableName,
                               fieldNames, fieldValueConstantComponents, numFields
            );
            numInserted++;


        }
        eagle_search_result_free( selectResult );

    }



#if 0
    if ( SHOW_RECORD_ID_AFTER_INSERT ) {
        char buf[64];
        int len = snprintf(buf, sizeof(buf), "Inserted record id %lu\n", (unsigned long)newId);
        write(STDOUT_FILENO, buf, (size_t)len);
    }
#endif

_end_success:

    return 1;

fail:
    return 0;
}

static int executeUpdate(EagleDB *db, sized_ptr_t cmd, char **bigBuffer)
{
    const char *cursor = (const char*)SIZED_PTR(cmd);

    sized_ptr_t tableName;

    sized_ptr_t fieldNames[MAX_NUM_FIELDS];
    size_t numFieldSets = 0;
    EagleFilter *filterPtr = NULL;
    size_t numUpdated;
    uint64_t numberStorage[MAX_NUM_FIELDS];
    size_t numNumbers = 0;

    EagleQueryComponent valueComponents[MAX_NUM_FIELDS];

    bool success = false;

    sized_ptr_t_list freeTheseAfterQuery = SIZED_PTR_LIST_NULL;

    EagleSchema_Field_Type leftFieldTypes[MAX_NUM_FIELDS] = {0};

    if (!matchKeyword(&cursor, "UPDATE"))
    {
        pt_print_client_error(PT_STATSTR("Expected UPDATE\n"));
        return 0;
    }

    tableName = parseIdentifier(&cursor);
    if ( SIZED_PTR_IS_NULL(tableName) )
    {
        pt_print_client_error(PT_STATSTR("Missing table name in UPDATE\n"));
        return 0;
    }

    EagleTable *tableObj;

    tableObj = eagledb_get_table_by_name(db, tableName);

    if ( unlikely(!tableObj ) )
    {
        pt_print_client_errorln( PT_STATSTR("Unknown table in UPDATE: "), PT_SIZED_PTR(tableName) );
        return 0;
    }

    uint64_t tableNameFastHash = HASHED_SIZED_PTR_HASH_KEY(tableObj->tableName);

    uint64_t *tableNameFastHashes;
    uint64_t *tableAliasFastHashes;

    tableNameFastHashes = & tableNameFastHash;
    tableAliasFastHashes = & tableNameFastHash;


    if (!matchKeyword(&cursor, "SET"))
    {
        pt_print_client_error(PT_STATSTR("Missing SET in UPDATE\n"));
        return 0;
    }

    /* SET col=val , col=val ... */
    do
    {


        // Parse left-side field name... this can use the old simple matching, nothing special supported here.
        sized_ptr_t ident;

        sized_ptr_t strVal;
        uint64_t numVal;

        ident = parseIdentifier(&cursor);
        if (SIZED_PTR_IS_NULL(ident))
        {
            pt_print_client_error(PT_STATSTR("Invalid field name in UPDATE SET list\n"));
            goto _fail;
        }

        if (!matchChar(&cursor, '='))
        {
            pt_print_client_error(PT_STATSTR("Expected '=' after field name in SET\n"));
            goto _fail;
        }
        fieldNames[numFieldSets] = ident;


        // Parse right-side value... This could be a subquery, a constant, a field, or a calculation. So we will parse into a QueryComponent.

        if ( likely( !matchChar( &cursor, '(') ) )
        {

            // NOT A SUBQUERY

            bool successParsedComponent;

            valueComponents[ numFieldSets ] = parseQueryComponent( &cursor, tableName, true, &successParsedComponent, bigBuffer );

            if ( ! successParsedComponent )
            {
                pt_print_client_error( PT_STATSTR("UPDATE Failed to parse right-side query component to field \""), PT_SIZED_PTR(ident), PT_STATSTR("\"\n"));
                goto _fail;
            }

        }
        else
        {
            // IS A SUBQUERY

            EagleSearchResult_Stored storedResult;

            bool searchResultSuccess;

            storedResult = runSubQueryAtCursor(db, &cursor, bigBuffer, &searchResultSuccess );

            // Don't print an error message here, we don't want to overwrite whatever select said. TODO: Fix error handling
            if ( ! searchResultSuccess )
                goto _fail;

            EagleSearchResult *searchResult;
            EagleSchema_Field_Type *fieldTypes;

            searchResult = storedResult.searchResult;
            fieldTypes   = storedResult.fieldTypes;

            size_t numSelectResultRows = 0;
            size_t numSelectResultCols = 0;
            EagleTableRecord_Field **searchRows = NULL;

            if ( searchResult )
            {
                searchRows = searchResult->rows;

                numSelectResultRows = searchResult->numRows;
                numSelectResultCols = searchResult->numCols;
            }

            if ( unlikely( numSelectResultRows != 1 ) )
            {
                pt_print_client_errorln(PT_STATSTR("Expected 1 row result from subquery, got: "), PT_UINT64(numSelectResultRows));

                if ( searchResult )
                    eagle_search_result_free(searchResult);

                goto _fail;
            }

            if ( unlikely( numSelectResultCols ) != 1 )
            {
                pt_print_client_errorln(PT_STATSTR("Expected 1 column in row result from subquery, got: "), PT_UINT64(numSelectResultCols));

                if ( searchResult )
                    eagle_search_result_free(searchResult);

                goto _fail;
            }


            EagleTableRecord_Field *matchedFieldPtr;

            matchedFieldPtr =  & searchRows[0][0];

            size_t fieldValueSize = matchedFieldPtr->ptrSize;

            char *copiedValue;
            copiedValue = big_buffer_alloc( bigBuffer, fieldValueSize );

            memcpy( copiedValue, matchedFieldPtr->ptr, fieldValueSize );

            sized_ptr_t subqueryData = { .ptr = copiedValue, .ptrSize = fieldValueSize };

            valueComponents[ numFieldSets ] = eagle_query_component_constant_create( subqueryData, fieldTypes[ 0 ] );
            // What ever happened to that "we don't care" meme, anyway?


            eagle_search_result_free( searchResult );

        }

        switch( valueComponents[numFieldSets ].componentType )
        {
            case EAGLE_QUERY_COMPONENT_TYPE_CALCULATION:
            {
                EagleQueryComponent_Calculation thisCalculation;

                thisCalculation = valueComponents[numFieldSets].asCalculation;

                for ( size_t referencedFieldNum = 0; referencedFieldNum < thisCalculation.numReferencedFields; referencedFieldNum++ )
                {

                    EagleSchema_Field_Type refedFieldType;

                    EagleQueryComponent_Field_Hashed *refedFieldPtr;

                    refedFieldPtr = & ( thisCalculation.referencedFields[ referencedFieldNum ] );

                    if ( SIZED_PTR_IS_NULL( refedFieldPtr->tableName ) )
                    {
                        refedFieldPtr->tableName = tableName;
                        refedFieldPtr->tableNameFastHash = tableNameFastHash;
                    }

                    refedFieldPtr->useTableFastHash = tableNameFastHash;

                    valueComponents[numFieldSets].asCalculation.referencedFieldTypes[ referencedFieldNum ] = eagletable_schema_get_field_type( tableObj, refedFieldPtr->fieldNameFastHash);

                }

                break;
            }

            case EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED:
            {

                EagleQueryComponent_Field_Hashed *thisComponentPtr;

                thisComponentPtr = & valueComponents[numFieldSets].asFieldHashed;

                if ( SIZED_PTR_IS_NULL( thisComponentPtr->tableName ) )
                {
                    thisComponentPtr->tableNameFastHash = tableNameFastHash;
                }

                thisComponentPtr->useTableFastHash = tableNameFastHash;

                break;
            }

            default: // Should just be above two field types which need table inheritance
                break;

        }


        numFieldSets++; // Onto the next!

    } while (matchChar(&cursor, ','));

    if (matchKeyword(&cursor, "WHERE"))
    {

        EagleQueryComponent_List selectComponentsList = { 0 };

        filterPtr = parse_where_expression(db, &cursor, tableName, tableNameFastHashes, tableAliasFastHashes, 1, selectComponentsList, NULL, &success, bigBuffer, &freeTheseAfterQuery);
        if (success == false)
        {
            goto _fail;
        }
    }

    if ( likely( numFieldSets > 0 ) )
    {

        EagleQueryComponent_List valueComponentsList;

        valueComponentsList = eagle_query_component_list_create( valueComponents, numFieldSets );

        numUpdated = sqlmode_update(db,
                                    tableName,
                                    fieldNames, valueComponentsList,
                                    filterPtr);

    }
    else
    {
        numUpdated = 0;
    }

//    #ifndef OUTPUT_LIKE_SQLITE3
    if ( PRINT_NUM_ROWS_RETURNED )
    {
        char buf[64];
        int len = snprintf(buf, sizeof(buf), "Updated %lu record(s)\n", (unsigned long)numUpdated);
        pt_print_client_output( PT_SIZED_PTR( sized_ptr_t_create( buf, len) ) );
//        write(STDOUT_FILENO, buf, (size_t)len);
    }
//    #endif
//    if ( hasFilter && filter.itemType == EAGLEFILTER_TYPE_MERGE_GROUP && filter.mergeGroup.groupMembers != NULL )
//        je_free(filter.mergeGroup.groupMembers);

//    je_free(fieldNames);
//    je_free(fieldValues);
//    je_free(numberStorage);

    handle_free_these_after_query( freeTheseAfterQuery );

    return 1;

_fail:
//    je_free(fieldNames);
//    je_free(fieldValues);
//    je_free(numberStorage);

    handle_free_these_after_query( freeTheseAfterQuery );

    return 0;
}

static int executeDelete(EagleDB *db, sized_ptr_t cmd, char **bigBuffer)
{
    const char *cursor = (const char*) SIZED_PTR(cmd);

    sized_ptr_t tableName;

    EagleFilter *filterPtr = NULL;
    size_t numDeleted;

    bool success = false;

    sized_ptr_t_list freeTheseAfterQuery = SIZED_PTR_LIST_NULL;

    if (!matchKeyword(&cursor, "DELETE") || !matchKeyword(&cursor, "FROM"))
    {
        pt_print_client_error(PT_STATSTR("Expected DELETE FROM\n"));
        return 0;
    }

    tableName = parseIdentifier(&cursor);
    if ( unlikely(SIZED_PTR_IS_NULL(tableName) ) )
    {
        pt_print_client_error(PT_STATSTR("Missing table name in UPDATE\n"));
        return 0;
    }

    uint64_t tableNameFastHash;

    tableNameFastHash = FAST_HASH_FUNC_SPTR(tableName);

    uint64_t *tableNameFastHashes;
    uint64_t *tableAliasFastHashes;

    tableNameFastHashes = & tableNameFastHash;
    tableAliasFastHashes = & tableNameFastHash;

    if (matchKeyword(&cursor, "WHERE"))
    {
        EagleQueryComponent_List selectComponentsList = { 0 };

        filterPtr = parse_where_expression(db, &cursor, tableName, tableNameFastHashes, tableAliasFastHashes, 1, selectComponentsList, NULL, &success, bigBuffer, &freeTheseAfterQuery);
        if (success == false)
        {
            goto fail;
        }
    }


    numDeleted = eagledb_delete_from_table_with_filters(db,
                                tableName,
                                filterPtr
    );

    if ( PRINT_NUM_ROWS_RETURNED ) // TODO: Different flag? Different name of the flag?
    {
        char buf[64];
        int len = snprintf(buf, sizeof(buf), "Deleted %lu record(s)\n", (unsigned long)numDeleted);
        pt_print_client_output( PT_SIZED_PTR( sized_ptr_t_create( buf, len) ) );
    }

    handle_free_these_after_query( freeTheseAfterQuery );


    return 1;

fail:

    handle_free_these_after_query( freeTheseAfterQuery );

    return 0;
}


static int executeEcho(sized_ptr_t cmd)
{
    const char *cursor = (const char*) SIZED_PTR(cmd);

    cursor += 4; // Get past ECHO
    skipWhitespace(&cursor);

    sized_ptr_t strippedText;


    size_t strippedTextSize = SIZED_PTR_SIZE(cmd) - (cursor - SIZED_PTR_AS(cmd, char *));

    if ( strippedTextSize > 0 && cursor[strippedTextSize - 1] == ';' )
        strippedTextSize -= 1;

    strippedText = sized_ptr_t_create( cursor, strippedTextSize );

    pt_print_client_outputln( PT_SIZED_PTR(strippedText));

    return 1;
}

static int executeClientOption(EagleDB *db, sized_ptr_t cmd)
{
    #if 0
    const char *cursor = (const char*) SIZED_PTR(cmd);

    if (!matchKeyword(&cursor, "CLIENT") ) {
        pt_print_client_error(PT_STATSTR("Expected CLIENT [OPTION]\n"));
        return 0;
    }

    skipWhitespace(&cursor);

    //   CLIENT ALWAYS DISPLAY AS NUMERIC Users(id, age);
    // or
    //   CLIENT DISPLAY NUMERIC Users(id, age);
    if ( (  matchKeyword(&cursor, "ALWAYS") && matchKeyword(&cursor, "DISPLAY")) || matchKeyword(&cursor, "DISPLAY") )
    {
        matchKeyword(&cursor, "AS"); // Optional AS


        ColumnType columnType;
        sized_ptr_t tableName;


        if ( matchKeyword(&cursor, "NUMERIC") )
            columnType = COLUMN_TYPE_INT;
        else if ( matchKeyword(&cursor, "UNUMERIC") )
            columnType = COLUMN_TYPE_UINT;
        else if ( matchKeyword(&cursor, "BYTES") ) // Is this needed? I think it should be removed.
            columnType = COLUMN_TYPE_BYTES;
        else
        {
            pt_print_client_error(PT_STATSTR("Unknown display type! Options are: NUMERIC, UNUMERIC\n"));
            return 0;
        }

        tableName = parseIdentifier(&cursor);
        if ( SIZED_PTR_IS_NULL(tableName) )
        {
            pt_print_client_error(PT_STATSTR("Missing table name in CLIENT ALWAYS DISPLAY AS $TYPE $TABLENAME($FIELDS)\n"));
            return 0;
        }

        skipWhitespace(&cursor);

        if ( *cursor != '(' )
        {
            pt_print_client_error(PT_STATSTR("Missing (field, list) after table name in CLIENT ALWAYS DISPLAY AS $TYPE $TABLENAME[$FIELDS]\n"));
            return 0;
        }

        cursor++;

        ClientOption_FieldDisplay newFieldDisplay;

        newFieldDisplay.columnType = columnType;

        // Calculate hash for tablename once. All keys go under tablename.
        Multi64Hashes tableKeyHash;

        calculate_multi_hashes( tableName, &tableKeyHash);

        bool foundOneField = false;

        while ( 1 )
        {
            // Iterate over all fields in the parenthesis, insert an item
            sized_ptr_t fieldName;

            fieldName = parseIdentifier(&cursor);
            if ( !foundOneField )
            {
                if (  SIZED_PTR_IS_NULL(fieldName) )
                {
                    pt_print_client_error(PT_STATSTR("Empty field name or missing close parenthesis after table name in CLIENT ALWAYS DISPLAY\n"));
                    return 0;
                }
                foundOneField = true;
            }


            newFieldDisplay.fieldNameFastHash = FAST_HASH_FUNC_SPTR(fieldName);

            HashItem *thisItem;

            thisItem = hashitem_create_with_hashes( sized_ptr_t_create( & newFieldDisplay, sizeof(ClientOption_FieldDisplay)), tableKeyHash );

            hashmap_insert_item( clientOptionsFieldDisplayMap, thisItem );

            skipWhitespace(&cursor);

            if ( *cursor == ',' )
            {
                cursor++;
                continue; // another field coming
            }

            if ( *cursor == ')' )
            {
                cursor++;
                break; // End of the list
            }


            // Junk here.
            pt_print_client_error(PT_STATSTR("Junk in fields list, missing ',' ? In CLIENT ALWAYS DISPLAY option\n"));
            return 0;

        }

        skipWhitespace(&cursor);

        if ( *cursor != ';' && *cursor != '\0' && *cursor != '\n' )
        {
            pt_print_client_error(PT_STATSTR("Missing semicolon, unteriminated CLIENT ALWAYS DISPLAY\n"));
            return 0;
        }


    }
    else
    {
        pt_print_client_error(PT_STATSTR("Unknown CLIENT command.\n"));
        return 0;
    }
#endif
    return 1;
}

sized_ptr_t getNextCommand(char **nextLoadedContentsPtr, char *endPtr)
{

    static char buffer[1024 * 1024];

    char *curBuffer;

    curBuffer = buffer;

    char *startPtr = *nextLoadedContentsPtr;

    char *curPtr = startPtr;

    size_t stringSize = 0;
    size_t validSize;

_startOver:

    if ( curPtr + 1 >= endPtr)
    {
        *nextLoadedContentsPtr = NULL;
        return SIZED_PTR_NULL;
    }

    char inStr = 0;

    char curChar;


    while ( (curChar = *curPtr) != '\0' && curPtr < endPtr )
    {
        if ( inStr )
        {
            // TODO: Fix up escapes
            if ( curChar == inStr && *(curPtr - 1) != '\\' )
                inStr = 0;
        }
        else
        {
            if ( curChar == '\'' )
                inStr = '\'';
            else if ( curChar == '"' )
                inStr = '"';
            else if ( curChar == ';' )
                break;
            else
            {
                if ( curChar == '-' && curPtr[1] == '-' )
                {

                    validSize = (curPtr - startPtr);

                    // We are in a comment, copy the previous data and we will skip until we reach newline
                    memcpy(curBuffer, startPtr, validSize );

                    curBuffer += validSize;
                    stringSize += validSize;

                    curPtr += 2;

                    while ( ( curChar = *curPtr ) != '\0' )
                    {
                        if ( curChar == '\n' )
                            break;

                        curPtr++;
                    }

                    startPtr = curPtr;

                }

            }
        }

        curPtr++;
    }

    if ( startPtr >= curPtr )
    {
        curPtr += 1; // Skip empty line

        goto _startOver;
    }

    validSize = curPtr - startPtr;

    memcpy(curBuffer, startPtr, validSize);

    stringSize += validSize;

//__end_str:

    //if ( buffer[stringSize-1] == ';' )
    //    buffer[stringSize-1] = '\0';

    buffer[ stringSize ] = '\0';

    nextLoadedContentsPtr[0] = curPtr + 1;

    return sized_ptr_t_create(buffer, stringSize);
}

void * big_buffer_alloc(char **bigBufferPtr, size_t size)
{
    void *ret;

    ret = *bigBufferPtr;

    *bigBufferPtr += size;

    return ret;

}

int executeCommand(EagleDB *db, sized_ptr_t cmd, char **bigBuffer)
{

    const char *cursor = SIZED_PTR(cmd);

    skipWhitespace(&cursor);
    if (*cursor == '\0') {
        return 0;
    }

    // Fixup cmd after we skipped whitespace above.
    //   It generally doesn't stay valid past the first command, but at least provide
    //    an accurate number to those commands.
    cmd.ptrSize -= (cursor - (char*)cmd.ptr);
    cmd.ptr = cursor;


    if ( ((cursor[0] == 'q' || cursor[0] == 'Q') && (cursor[1] == ';' || cursor[1] == '\0' || cursor[2] == '\0')) ||
          (strncasecmp(cursor, "quit", 4) == 0 &&
             (cursor[4] == '\0' || cursor[4] == ';' || isspace((unsigned char)cursor[4]))) ||
            (strncasecmp(cursor, "exit", 4) == 0 &&
             (cursor[4] == '\0' || cursor[4] == ';' || isspace((unsigned char)cursor[4]))))
    {
        return 1;
    }


    if (strncasecmp(cursor, "SELECT", 6) == 0)
    {
        if (!executeSelect(db, cmd,  bigBuffer, NULL, true) )
        {
        }
    }
    else if (strncasecmp(cursor, "INSERT", 6) == 0)
    {

        handle_write_command_entry();

        if (!executeInsert(db, cmd, bigBuffer) )
        {
        }

        handle_write_command_exit();

    }
    else if (strncasecmp(cursor, "UPDATE", 6) == 0)
    {
        handle_write_command_entry();

        if (!executeUpdate(db, cmd, bigBuffer))
        {
        }
        handle_write_command_exit();

    }
    else if (strncasecmp(cursor, "CREATE", 6) == 0)
    {
        handle_write_command_entry();
        if (!executeCreateTable(db, cmd))
        {
        }
        handle_write_command_exit();
    }
    else if (strncasecmp(cursor, "DROP", 4) == 0)
    {
        handle_write_command_entry();
        if (!executeDropTable(db, cmd ))
        {
        }
        handle_write_command_exit();
    }
    else if (strncasecmp(cursor, "OPTIMIZE", 8) == 0)
    {
        // This is a special case, we need to lock the DB, drain all writers, perform our query, and then do the thing.

        set_db_readonly_drain_writers();

        if (!executeOptimizeTable(db, cmd ))
        {
        }

        set_db_rw();

    }
    else if (strncasecmp(cursor, "SAVE", 4) == 0)
    {
        // This is a special case, we need to lock the DB, drain all writers, perform our query, and then do the thing.
        set_db_readonly_drain_writers();

        // Peek to decide between SAVE and SAVE AS
        const char *peek = cursor + 4;
        while (*peek != '\0' && isspace((unsigned char)*peek)) {
            peek++;
        }
        if (strncasecmp(peek, "AS", 2) == 0 &&
            (peek[2] == '\0' || isspace((unsigned char)peek[2]) || peek[2] == ';'))
        {
            if (!executeSaveAs(db, cmd))
            {
            }
        }
        else
        {
            if (!executeSave(db, cmd))
            {
            }
        }
        set_db_rw();
    }
    else if (strncasecmp(cursor, "HELP", 4) == 0)
    {
        executeHelp();
    }
    else if (strncasecmp(cursor, "ADD", 3) == 0)
    {
        handle_write_command_entry();
        if (!executeAdd(db, cmd))
        {
        }
        handle_write_command_exit();
    }
    else if (strncasecmp(cursor, "REMOVE", 6) == 0)
    {
        handle_write_command_entry();
        if (!executeRemove(db, cmd))
        {
        }
        handle_write_command_exit();
    }
    else if (strncasecmp(cursor, "SET", 3) == 0)
    {
        handle_write_command_entry();
        if (!executeSet(db, cmd))
        {
        }
        handle_write_command_exit();
    }
    else if (strncasecmp(cursor, "DELETE", 6) == 0)
    {
        handle_write_command_entry();
        if (!executeDelete(db, cmd, bigBuffer))
        {
        }
        handle_write_command_exit();
    }
    else if (strncasecmp(cursor, "INCLUDE", 7) == 0)
    {
        // don't assume this writes, it will recurse this function with actual commands
        if (!executeInclude(db, cmd, bigBuffer))
        {
        }
    }
    else if (strncasecmp(cursor, "CLIENT", 6) == 0)
    {
        // TODO: Do we have any client options anymore?
        if (!executeClientOption(db, cmd))
        {
        }
    }
    else if ( strncasecmp(cursor, "--", 2) == 0 ) // skip comments
    {
        return 0;
    }
    else if ( strncasecmp(cursor, "PRAGMA", 6) == 0 ) // Skip sqlite3 pragma
    {
        return 0;
    }
    else if ( strncasecmp(cursor, "ECHO", 4) == 0 )
    {
       executeEcho( cmd );
    }
    else if (strncasecmp(cursor, "FORTUNE", 7) == 0) {

        const char *randomFortune = eagle_fortunes_get_random();
        pt_print_client_output(PT_STATSTR("\n\n"), PT_CSTR(randomFortune), PT_STATSTR("\n\n"));

    } else {
        // TODO: Add an eagle print for stdout so we can be more descriptive here

        pt_print_client_output(PT_STATSTR("Unknown statement: "), PT_CSTR(cursor), PT_STATSTR("\n Type HELP for a list of commands.\n"));
    }
    return 0;
}


static int executeInclude(EagleDB *db, sized_ptr_t cmd, char **bigBuffer)
{
    const char *cursor = (const char*) SIZED_PTR(cmd);
    const char *filenameStart = NULL;
    size_t filenameLen = 0;

    if (!matchKeyword(&cursor, "INCLUDE") )
    {
        pt_print_client_error(PT_STATSTR("Expected INCLUDE [filename]\n"));
        return 0;
    }

    skipWhitespace(&cursor);

    if (*cursor == '\0' || *cursor == ';')
    {
        pt_print_client_error(PT_STATSTR("Missing filename after SAVE AS\n"));
        return 0;
    }

    if (*cursor == '\'' || *cursor == '"')
    {
        char quote = *cursor;
        cursor++;
        filenameStart = cursor;

        while (*cursor != '\0' && *cursor != quote)
        {
            cursor++;
        }
        if (*cursor != quote)
        {
            pt_print_client_error(PT_STATSTR("Unterminated quote in SAVE AS filename\n"));
            return 0;
        }
        filenameLen = (size_t)(cursor - filenameStart);
        cursor++;
    }
    else
    {
        filenameStart = cursor;
        while (*cursor != '\0' && *cursor != ';' && !isspace((unsigned char)*cursor))
        {
            cursor++;
        }
        filenameLen = (size_t)(cursor - filenameStart);
    }

    if (filenameLen == 0)
    {
        pt_print_client_error(PT_STATSTR("Empty filename after SAVE AS\n"));
        return 0;
    }

    char filenameCopy[filenameLen+1];

    memcpy(filenameCopy, filenameStart, filenameLen);
    filenameCopy[filenameLen] = '\0';


    sized_ptr_t fileContents;

    fileContents = read_file(filenameCopy);

    if ( SIZED_PTR_IS_NULL(fileContents) )
    {
        pt_print_client_error(PT_STATSTR("Tried to include file '"), PT_CSTR(filenameCopy), PT_STATSTR("' that does not exist or is empty!\n"));
        return 0;

    }

    char *nextCommandPtr;

    nextCommandPtr = SIZED_PTR(fileContents);

    char *endPtr = & nextCommandPtr[ SIZED_PTR_SIZE(fileContents) ];

    sized_ptr_t subCmd;

    char **origBigBuffer = bigBuffer;

    while ( ! SIZED_PTR_IS_NULL (subCmd = getNextCommand(&nextCommandPtr, endPtr) ) )
    {
        bigBuffer = origBigBuffer;
        if ( GOT_INTERRUPT )
            break;

        #ifdef PRINT_COMMAND
            puts(subCmd);
        #endif

        if ( executeCommand(db, subCmd, bigBuffer) )
        {
            break;
        }

        if ( GOT_INTERRUPT )
            break;
    }

    je_free( SIZED_PTR(fileContents) );

    return 1;
}

//#define PRINT_COMMAND 1

#ifdef USE_THREADS

typedef struct
{
    EagleDB *db;
    char *cmd;
} CommandAndDBContainer;

void * executeCommandThreaded(void * commandAndDBContainerPtr )
{
    CommandAndDBContainer *container = (CommandAndDBContainer *)commandAndDBContainerPtr;

    executeCommand(container->db, container->cmd);

    je_free(container->cmd);
    je_free(container);

    return NULL;

}

#endif


/* -------------------------------------------------------------------------- */
/* Main                                                                       */
/* -------------------------------------------------------------------------- */


sized_ptr_t read_file(char *filename)
{
    struct stat fnameStat;

    // Check if file exists
    if (stat(filename, &fnameStat) != 0)
        return SIZED_PTR_NULL;

    if ( fnameStat.st_size == 0 )
        return SIZED_PTR_NULL;

    int loadFd;

    loadFd = open(filename, O_RDONLY);

    char *loadBuffer;

    loadBuffer = je_malloc( fnameStat.st_size + 1 );

    read(loadFd, loadBuffer, fnameStat.st_size );

    close( loadFd );

    loadBuffer[fnameStat.st_size] = '\0';

    return sized_ptr_t_create(loadBuffer, fnameStat.st_size);
}

