/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EaglePRN.c

    Copyright (c) 2026, 2027 Timothy Savannah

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

    EaglePRN - A reverse-polish notiation and shunting yard implementation  using a lot of cleverness

        This is used for query component calculations, e.x. SELECT (user.age + 5 - otherTable.requiredAge) as age_over 

        It supports unsigned mode (TODO: Stripped and neutered for Release 2.0.0), signed mode, and double mode, and priority logic
          to determine what is needed.

        It supports + - / and *, and can be easily modified to support additional operations.

        EaglePRN compiles a given expression into a compiled object with sequential predictable tokens, very cache friendly.

        All input values must be in the priority type determined by EaglePRN. Each row's data is extracted and fed into the PRN engine,
            very OOO and cache friendly.

        TODO: Revisit unsigned mode once we have a way to explicitly tag a calculation as unsigned math.
                The code is already written and tested, but the priority promotion rules could produce unexpected results,
                so for the first release (2.0.0) only signed integer and double math is supported.

**********************************************************************************/
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>

#include "EagleTypes.h"

#include "jemalloc_or_slow.h"


#include "EaglePRN.h"

#include "EaglePrint.h"
#include "EagleSchema.h"

#define DEFAULT_MAX_TOKENS 64

#define DEFAULT_MAX_DEPTH 32

uint32_t PRN_PRECEDENCE_MAP[ MAX_NUM_TOKEN_TYPES + 1] = { 0, 0, 0, 1, 1, 2, 2 }; // enum starts with 1, so 0 the first entry.

// A table to jump directly from the ascii char code to the operation
static PRNTokenType PRN_OPERATOR_TO_TOKEN_TYPE[256] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, // 0-10
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0,    // 11-20
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0,    // 21-30
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0,    // 31-40
    0, PRN_TOKENTYPE_OPERATION_MUL, PRN_TOKENTYPE_OPERATION_ADD, 0, PRN_TOKENTYPE_OPERATION_SUB, 0, PRN_TOKENTYPE_OPERATION_DIV, 0, 0, 0,    // 41-50
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0,    // 51-60
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0,    // 61-70
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0,    // 71-80
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0,    // 81-90
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0,    // 91-100
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0,    // 101-110
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0,    // 111-120
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0,    // 121-130
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0,    // 131-140
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0,    // 141-150
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0,    // 151-160
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0,    // 161-170
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0,    // 171-180
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0,    // 181-190
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0,    // 191-200
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0,    // 201-210
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0,    // 211-220
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0,    // 221-230
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0,    // 231-240
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0,    // 241-250
    0, 0, 0, 0, 0                    // 251-255
};

#define FIELD_TYPE_PRIORITY_UNSIGNED 0
#define FIELD_TYPE_PRIORITY_SIGNED   1
#define FIELD_TYPE_PRIORITY_FLOAT    2

#define IS_VALID_OPERATOR( _ch)  ( PRN_OPERATOR_TO_TOKEN_TYPE( (_ch) ) != 0 )

void _eagle_prn_convert_existing_tokens_to_double( PRNToken *tokens, uint32_t numTokens, int previousFieldPriority )
{
    // All converts will be from unsigned -> double
    if ( previousFieldPriority == FIELD_TYPE_PRIORITY_UNSIGNED )
    {
        for ( uint32_t i=0; i < numTokens; i++ )
        {
            PRNToken *thisTokenPtr;

            thisTokenPtr = & tokens[i];
            if ( thisTokenPtr->tokenType == PRN_TOKENTYPE_CONST_VALUE )
            {
                thisTokenPtr->tokenValue.asDouble = (double) thisTokenPtr->tokenValue.asUnsignedInteger;
            }
        }
    }
    else if ( previousFieldPriority == FIELD_TYPE_PRIORITY_SIGNED )
    {
        // Make sure we retain negatives, so convert the double from the signed version
        for ( uint32_t i=0; i < numTokens; i++ )
        {
            PRNToken *thisTokenPtr;

            thisTokenPtr = & tokens[i];
            if ( thisTokenPtr->tokenType == PRN_TOKENTYPE_CONST_VALUE )
            {
                thisTokenPtr->tokenValue.asDouble = (double) thisTokenPtr->tokenValue.asSignedInteger;
            }
        }
    }

}


// Only signed and float in this version
PRNCompiledExpression * prn_compile_expression( sized_ptr_t expression, range_span32 *variableSpans, uint32_t numVariableSpans, EagleSchema_Field_Type minFieldType)
{
    int64_t nextVariableSpanStart;
    uint32_t nextVariableSpanEnd;

    uint32_t variableSpanIdx = 0;

    uint32_t maxStackDepth = 0;
    uint32_t curStackDepth = 0;

    EagleSchema_Field_Type curFieldType = minFieldType; // The desired type is passed in, and we may change it.
    unsigned int originalFieldPriority;

    if ( curFieldType == EAGLE_SCHEMA_FIELD_TYPE_FLOAT )
        originalFieldPriority = FIELD_TYPE_PRIORITY_FLOAT;
    else
        originalFieldPriority = FIELD_TYPE_PRIORITY_SIGNED;

    unsigned int curFieldPriority;

    curFieldPriority = originalFieldPriority;

    char operatorStack[DEFAULT_MAX_DEPTH];

    uint32_t curOperatorStackIdx = 0;

    if ( likely(numVariableSpans > 0 ) )
    {
        nextVariableSpanStart = variableSpans[0].spanStart;
        nextVariableSpanEnd = variableSpans[0].spanEnd;

    }
    else
    {
        nextVariableSpanStart = -1; // Or it will be MAX
        nextVariableSpanEnd   = UINT32_MAX;
    }

    char *expressionStr;
    size_t expressionSize;

    expressionStr = SIZED_PTR(expression);
    expressionSize = SIZED_PTR_SIZE(expression);

    uint32_t expressionIdx;

    expressionIdx = 0;

    PRNCompiledExpression *compiledExpression;

    compiledExpression = je_malloc( sizeof(PRNCompiledExpression) + DEFAULT_MAX_TOKENS * sizeof(PRNToken) );

    PRNToken *compiledTokens;

    compiledTokens = compiledExpression->tokens;

    size_t nextTokenIdx = 0;

    while ( expressionIdx < expressionSize )
    {

//    __main_loop_next:

        // Strip leading whitespace
        while ( isspace(expressionStr[expressionIdx]) )
        {
            expressionIdx++;
            if ( unlikely(expressionIdx) >= expressionSize)
                goto _after_main_loop; // terminate the loop, we reached end of string
        }

        // Check for a variable slot
        if ( expressionIdx == nextVariableSpanStart )
        {
            compiledTokens[ nextTokenIdx++ ] = (PRNToken) { .tokenType=PRN_TOKENTYPE_VARIABLE_VALUE };
            expressionIdx = nextVariableSpanEnd;

            variableSpanIdx += 1;

            if ( variableSpanIdx < numVariableSpans )
            {
                range_span32 nextSpan;

                nextSpan = variableSpans[ variableSpanIdx ];

                nextVariableSpanStart = nextSpan.spanStart;
                nextVariableSpanEnd   = nextSpan.spanEnd;
            }
            else
            {
                nextVariableSpanStart = -1; // no more, won't match again
            }

            curStackDepth += 1;
            if ( curStackDepth > maxStackDepth )
                maxStackDepth = curStackDepth;


            continue;
        }

        if ( curFieldType == EAGLE_SCHEMA_FIELD_TYPE_FLOAT )
        {
            _convert_as_float:
            double constDoubleVal;

            char *matchStart = & expressionStr[ expressionIdx ];
            char *matchEnd;

            constDoubleVal = strtod( matchStart, &matchEnd );

            if ( matchEnd && matchStart != matchEnd )
            {
                compiledTokens[nextTokenIdx++] = (PRNToken) { .tokenType = PRN_TOKENTYPE_CONST_VALUE, .tokenValue.asDouble=constDoubleVal };

                curStackDepth ++;
                if ( curStackDepth > maxStackDepth )
                    maxStackDepth = curStackDepth;

                expressionIdx += matchEnd - matchStart; // Move past the value we just converted
                continue;

            }
            // Otherwise, not a double value, continue...
        }
        else
        {
            // We are signed -- check if we have to elevate to float

            int64_t signedVal;

            char *matchStart = & expressionStr[ expressionIdx ];
            char *matchEnd;

            // TIME TO PAY THE STR TOLL!
            signedVal = strtoll(matchStart, &matchEnd, 10 );

            bool convertToFloat = false;

            bool hasMoreAfterMatchEnd;
            bool hasMoreAfterMatchStart;

            bool convertedAValue;

            convertedAValue = !! ( !!((uint64_t)matchEnd) & !!((uint64_t)(matchEnd - matchStart)) );

            if ( *matchEnd == '.' )
            {
                convertToFloat = true;
            }
/*
            if ( matchStart != matchEnd )

            hasMoreAfterMatchEnd = matchEnd && (matchEnd - expressionStr + 1) < expressionSize;
            hasMoreAfterMatchStart = expressionIdx + 1 < expressionSize;

            if ( hasMoreAfterMatchEnd && matchEnd[1] == '.' ) // If we stopped on a dot
            {
                convertToFloat = true;
            }

            else
            {
                if ( *matchStart == '-' && hasMoreAfterMatchStart && matchStart[1] == '.' )
                {
                    convertToFloat = true;
                }
            }
*/
            if ( unlikely(convertToFloat ))
            {
                _eagle_prn_convert_existing_tokens_to_double( compiledTokens, nextTokenIdx, curFieldPriority );
                curFieldPriority = FIELD_TYPE_PRIORITY_FLOAT;
                curFieldType     = EAGLE_SCHEMA_FIELD_TYPE_FLOAT;

                goto _convert_as_float;
            }

            if ( likely(convertedAValue ) )
            {
                compiledTokens[nextTokenIdx++] = (PRNToken) { .tokenType = PRN_TOKENTYPE_CONST_VALUE, .tokenValue.asSignedInteger=signedVal };

                curStackDepth ++;
                if ( curStackDepth > maxStackDepth )
                    maxStackDepth = curStackDepth;

                expressionIdx += matchEnd - matchStart; // Move past the value we just converted

                continue;

            }

        }

        unsigned char curCh;

        curCh = expressionStr [ expressionIdx ];

        if ( curCh == '(' )
        {
            operatorStack[curOperatorStackIdx++] = '(';

            expressionIdx++;
            continue;
        }

        if ( curCh == ')' )
        {
            int32_t nextStackIdx;

            nextStackIdx = curOperatorStackIdx - 1;

            bool didClose = false;

            while ( nextStackIdx >= 0 )
            {
                unsigned char nextOperator;

                nextOperator = operatorStack[ nextStackIdx ];

                if ( nextOperator == '(' ) // Found the matching open
                {
                    if ( nextStackIdx == 0 )
                    {
                        fprintf(stderr, "Error: Mismatched parenthesis.\n");
                        return NULL;
                    }

                    nextStackIdx -= 2;
//                    curOperatorStackIdx = nextStackIdx - 1;
                    didClose = true;
                    break;
                }

                curStackDepth -= 1;

                PRNTokenType tokenType;

                // Get operator
                tokenType = PRN_OPERATOR_TO_TOKEN_TYPE[ nextOperator ];

                if ( unlikely(tokenType == 0 ) )
                {
                    fprintf(stderr, "Error: Unknown token type from token '%c'\n", nextOperator );
                    return NULL;
                }

                // action token
                compiledTokens[nextTokenIdx++] = (PRNToken) { .tokenType = tokenType };
            }

            curOperatorStackIdx = nextStackIdx + 1;

            if ( ! didClose )
            {
                fprintf(stderr, "Dangling parenthesis.\n");
                return NULL;
            }

            expressionIdx++;
            continue;


        } // end if curCh is ')'

        PRNTokenType curOperatorTokenType;

        curOperatorTokenType = PRN_OPERATOR_TO_TOKEN_TYPE[ curCh ];

        if ( unlikely(curOperatorTokenType == 0 ) )
        {
            fprintf(stderr, "Encountered unknown operator: %c %d\n", curCh, curCh);

            pt_print_stderrln( PT_STATSTR("\tAt index: "), PT_UINT64( expressionIdx ), PT_STATSTR("\n\tLine is: "), PT_SIZED_PTR( sized_ptr_t_create( & expressionStr[ expressionIdx ], expressionSize - expressionIdx) ) );
            return NULL;
        }
        else
        {
            // Add operation
            int32_t nextStackIdx;

            nextStackIdx = curOperatorStackIdx - 1;

            while ( nextStackIdx >= 0 ) // while stack is not empty
            {
                unsigned char nextPotentialOperator;

                nextPotentialOperator = operatorStack[ nextStackIdx ];

                PRNTokenType nextOperatorTokenType;

                nextOperatorTokenType = PRN_OPERATOR_TO_TOKEN_TYPE[ nextPotentialOperator ];

                if ( nextOperatorTokenType == 0 ) // and top is an operator
                    break;

                if ( PRN_PRECEDENCE_MAP[ curOperatorTokenType ] >= PRN_PRECEDENCE_MAP[ nextOperatorTokenType ] ) // and precedence of top
                    break;

                compiledTokens[nextTokenIdx++] = (PRNToken) { .tokenType = nextOperatorTokenType };

                curStackDepth--;

                nextStackIdx -= 1;
            }

            curOperatorStackIdx = nextStackIdx + 1;

            operatorStack[curOperatorStackIdx++] = curCh;

            expressionIdx++;
            continue;

        }

        fprintf(stderr, "Unknown general error, failed to parse any token for %c %d\n", curCh, curCh );
        return NULL;



    }

    int32_t nextStackIdx;

    nextStackIdx = curOperatorStackIdx - 1;

    while ( nextStackIdx >= 0 )
    {
        unsigned char nextPotentialOperator;

        nextPotentialOperator = operatorStack[ nextStackIdx ];

        if ( nextPotentialOperator == '(' )
        {
            fprintf(stderr, "Mismatched parentheesis, open parenthesis still remanining after parse completed.\n");
            return NULL;
        }

        PRNTokenType nextOperatorTokenType;

        nextOperatorTokenType = PRN_OPERATOR_TO_TOKEN_TYPE[ nextPotentialOperator ];
        compiledTokens[nextTokenIdx++] = (PRNToken) { .tokenType = nextOperatorTokenType };

        nextStackIdx--;
    }


    _after_main_loop:

    switch ( curFieldPriority )
    {
/*        case FIELD_TYPE_PRIORITY_UNSIGNED:
            compiledExpression->compiledAsType = *outFieldType  = EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED;
            break;
*/
        case FIELD_TYPE_PRIORITY_FLOAT:

            compiledExpression->compiledAsType = EAGLE_SCHEMA_FIELD_TYPE_FLOAT;
            break;

        case FIELD_TYPE_PRIORITY_SIGNED:
        default:
            compiledExpression->compiledAsType = EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED;
            break;

    }

    compiledExpression = je_realloc( compiledExpression,  sizeof(PRNCompiledExpression) + nextTokenIdx * sizeof(PRNToken) );

    compiledExpression->numTokens = nextTokenIdx;
    compiledExpression->maxStackDepth = maxStackDepth;

    return compiledExpression;

}

#if 0
// This version supports unsigned, but it can cause unexpected results... bring it back when we have an UNSIGNED(modifier) to apply to the calculation, otherwise we are always
//    signed and possibly double.
PRNCompiledExpression * prn_compile_expression( sized_ptr_t expression, range_span32 *variableSpans, uint32_t numVariableSpans, EagleSchema_Field_Type *outFieldType)
{
    int64_t nextVariableSpanStart;
    uint32_t nextVariableSpanEnd;

    uint32_t variableSpanIdx = 0;

    uint32_t maxStackDepth = 0;
    uint32_t curStackDepth = 0;

    EagleSchema_Field_Type curFieldType = *outFieldType; // The desired type is passed in, and we may change it.
    unsigned int originalFieldPriority;

    if ( curFieldType == EAGLE_SCHEMA_FIELD_TYPE_FLOAT )
        originalFieldPriority = FIELD_TYPE_PRIORITY_FLOAT;

    else if ( curFieldType == EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED )
        originalFieldPriority = FIELD_TYPE_PRIORITY_UNSIGNED;

    else
        originalFieldPriority = FIELD_TYPE_PRIORITY_SIGNED;

    unsigned int curFieldPriority;

    curFieldPriority = originalFieldPriority;

    char operatorStack[DEFAULT_MAX_DEPTH];

    uint32_t curOperatorStackIdx = 0;

    if ( likely(numVariableSpans > 0 ) )
    {
        nextVariableSpanStart = variableSpans[0].spanStart;
        nextVariableSpanEnd = variableSpans[0].spanEnd;

    }
    else
    {
        nextVariableSpanStart = -1; // Or it will be MAX
    }

    char *expressionStr;
    size_t expressionSize;

    expressionStr = SIZED_PTR(expression);
    expressionSize = SIZED_PTR_SIZE(expression);

    uint32_t expressionIdx;

    expressionIdx = 0;

    PRNCompiledExpression *compiledExpression;

    compiledExpression = je_malloc( sizeof(PRNCompiledExpression) + DEFAULT_MAX_TOKENS * sizeof(PRNToken) );

    PRNToken *compiledTokens;

    compiledTokens = compiledExpression->tokens;

    size_t nextTokenIdx = 0;

    while ( expressionIdx < expressionSize )
    {

//    __main_loop_next:

        // Strip leading whitespace
        while ( isspace(expressionStr[expressionIdx]) )
        {
            expressionIdx++;
            if ( unlikely(expressionIdx) >= expressionSize)
                goto _after_main_loop; // terminate the loop, we reached end of string
        }

        // Check for a variable slot
        if ( expressionIdx == nextVariableSpanStart )
        {
            compiledTokens[ nextTokenIdx++ ] = (PRNToken) { .tokenType=PRN_TOKENTYPE_VARIABLE_VALUE };
            expressionIdx = nextVariableSpanEnd;

            variableSpanIdx += 1;

            if ( variableSpanIdx < numVariableSpans )
            {
                range_span32 nextSpan;

                nextSpan = variableSpans[ variableSpanIdx ];

                nextVariableSpanStart = nextSpan.spanStart;
                nextVariableSpanEnd   = nextSpan.spanEnd;
            }
            else
            {
                nextVariableSpanStart = -1; // no more, won't match again
            }

            curStackDepth += 1;
            if ( curStackDepth > maxStackDepth )
                maxStackDepth = curStackDepth;


            continue;
        }

        unsigned char curCh;

        curCh = expressionStr[ expressionIdx ];

        bool curChIsMinus;
        bool curChIsDot;
        bool curChIsDigit;
        bool nextIsDigit;

        curChIsMinus = !!( curCh == '-' );
        curChIsDot   = !!( curCh == '.' );
        curChIsDigit = isdigit(curCh);
        nextIsDigit  = expressionIdx + 1 < expressionSize ? !!( isdigit(expressionStr[ expressionIdx + 1 ]) ) : false;


        bool nextIsNumber = false;

        // Check for negative
        if ( unlikely( curChIsMinus ) )
        {
            char nextChar;

            nextChar = expressionIdx + 1 < expressionSize ? !!( expressionStr[ expressionIdx + 1 ])  : 0;

            // Check for -.
            bool nextIsDot;
            nextIsDot  = nextChar == '.';

            if ( nextIsDigit )
            {

                nextIsNumber = true;

                if ( curFieldPriority <= FIELD_TYPE_PRIORITY_SIGNED )
                {
                    curFieldPriority = FIELD_TYPE_PRIORITY_SIGNED;
                }
            }
            else if ( nextIsDot )
            {
                nextIsNumber = true;
                if ( curFieldPriority < FIELD_TYPE_PRIORITY_FLOAT )
                {
                    _eagle_prn_convert_existing_tokens_to_double( compiledTokens, nextTokenIdx, curFieldPriority );
                    curFieldPriority = FIELD_TYPE_PRIORITY_FLOAT;
                }
            }

        }
        else if ( curChIsDot && nextIsDigit )
        {
            nextIsNumber = true;
            if ( curFieldPriority < FIELD_TYPE_PRIORITY_FLOAT )
            {
                _eagle_prn_convert_existing_tokens_to_double( compiledTokens, nextTokenIdx, curFieldPriority );
                curFieldPriority = FIELD_TYPE_PRIORITY_FLOAT;
            }
        }

        else
        {
            nextIsNumber = curChIsDigit;
        }


        if ( nextIsNumber )
        {
            switch ( curFieldPriority )
            {

                case FIELD_TYPE_PRIORITY_UNSIGNED:
                {
                    uint64_t convertedValue;

                    char    * matchStart;
                    char    * matchEnd;

                    matchStart = & expressionStr[expressionIdx ];

                    // Time to play... JETHRO TULL!!!!!!

                    convertedValue = strtoull( matchStart, &matchEnd, 10);

                    if ( unlikely( matchEnd == NULL || matchEnd == matchStart ) )
                    {
                        fprintf(stderr, "FAILED TO COMPILE PRN! FAILED TO CONVERT FLOAT AT POSITION %lu\n", expressionIdx );
                        return NULL; // TODO: Better errors, is success flag etc
                    }

                    compiledTokens[nextTokenIdx++] = (PRNToken) { .tokenType = PRN_TOKENTYPE_CONST_VALUE, .tokenValue.asUnsignedInteger=convertedValue };

                    curStackDepth ++;
                    if ( curStackDepth > maxStackDepth )
                        maxStackDepth = curStackDepth;

                    expressionIdx += matchEnd - matchStart; // Move past the value we just converted
                }
                break;

                case FIELD_TYPE_PRIORITY_SIGNED:
                {
                    int64_t convertedValue;

                    char    * matchStart;
                    char    * matchEnd;

                    matchStart = & expressionStr[expressionIdx ];

                    // Time to pay... THE STR TOLL!!!!!!

                    convertedValue = strtoll( matchStart, &matchEnd, 10);

                    if ( unlikely( matchEnd == NULL || matchEnd == matchStart ) )
                    {
                        fprintf(stderr, "FAILED TO COMPILE PRN! FAILED TO CONVERT FLOAT AT POSITION %lu\n", expressionIdx );
                        return NULL; // TODO: Better errors, is success flag etc
                    }

                    compiledTokens[nextTokenIdx++] = (PRNToken) { .tokenType = PRN_TOKENTYPE_CONST_VALUE, .tokenValue.asSignedInteger=convertedValue };

                    curStackDepth ++;
                    if ( curStackDepth > maxStackDepth )
                        maxStackDepth = curStackDepth;

                    expressionIdx += matchEnd - matchStart; // Move past the value we just converted
                }
                break;

                case FIELD_TYPE_PRIORITY_FLOAT:
                {
                    double convertedValue;

                    char    * matchStart;
                    char    * matchEnd;

                    matchStart = & expressionStr[expressionIdx ];

                    // Time to pay... THE STR TOLL!!!!!!

                    convertedValue = strtod( matchStart, &matchEnd);

                    if ( unlikely( matchEnd == NULL || matchEnd == matchStart ) )
                    {
                        fprintf(stderr, "FAILED TO COMPILE PRN! FAILED TO CONVERT FLOAT AT POSITION %lu\n", expressionIdx );
                        return NULL; // TODO: Better errors, is success flag etc
                    }

                    compiledTokens[nextTokenIdx++] = (PRNToken) { .tokenType = PRN_TOKENTYPE_CONST_VALUE, .tokenValue.asDouble=convertedValue };

                    curStackDepth ++;
                    if ( curStackDepth > maxStackDepth )
                        maxStackDepth = curStackDepth;

                    expressionIdx += matchEnd - matchStart; // Move past the value we just converted
                }
                break;
            }

            continue;

        }

        if ( curCh == '(' )
        {
            operatorStack[curOperatorStackIdx++] = '(';

            expressionIdx++;
            continue;
        }

        if ( curCh == ')' )
        {
            int32_t nextStackIdx;

            nextStackIdx = curOperatorStackIdx - 1;

            bool didClose = false;

            while ( nextStackIdx >= 0 )
            {
                unsigned char nextOperator;

                nextOperator = operatorStack[ nextStackIdx ];

                if ( nextOperator == '(' ) // Found the matching open
                {
                    if ( nextStackIdx == 0 )
                    {
                        fprintf(stderr, "Error: Mismatched parenthesis.\n");
                        return NULL;
                    }

                    nextStackIdx -= 2;
//                    curOperatorStackIdx = nextStackIdx - 1;
                    didClose = true;
                    break;
                }

                curStackDepth -= 1;

                PRNTokenType tokenType;

                // Get operator
                tokenType = PRN_OPERATOR_TO_TOKEN_TYPE[ nextOperator ];

                if ( unlikely(tokenType == 0 ) )
                {
                    fprintf(stderr, "Error: Unknown token type from token '%c'\n", nextOperator );
                    return NULL;
                }

                // action token
                compiledTokens[nextTokenIdx++] = (PRNToken) { .tokenType = tokenType };
            }

            curOperatorStackIdx = nextStackIdx + 1;

            if ( ! didClose )
            {
                fprintf(stderr, "Dangling parenthesis.\n");
                return NULL;
            }

            expressionIdx++;
            continue;


        } // end if curCh is ')'

        PRNTokenType curOperatorTokenType;

        curOperatorTokenType = PRN_OPERATOR_TO_TOKEN_TYPE[ curCh ];

        if ( unlikely(curOperatorTokenType == 0 ) )
        {
            fprintf(stderr, "Encountered unknown operator: %c %d\n", curCh, curCh);

            pt_print_stderrln( PT_STATSTR("\tAt index: "), PT_UINT64( expressionIdx ), PT_STATSTR("\n\tLine is: "), PT_SIZED_PTR( sized_ptr_t_create( & expressionStr[ expressionIdx ], expressionSize - expressionIdx) ) );
            return NULL;
        }
        else
        {
            // Add operation
            int32_t nextStackIdx;

            nextStackIdx = curOperatorStackIdx - 1;

            while ( nextStackIdx >= 0 ) // while stack is not empty
            {
                unsigned char nextPotentialOperator;

                nextPotentialOperator = operatorStack[ nextStackIdx ];

                PRNTokenType nextOperatorTokenType;

                nextOperatorTokenType = PRN_OPERATOR_TO_TOKEN_TYPE[ nextPotentialOperator ];

                if ( nextOperatorTokenType == 0 ) // and top is an operator
                    break;

                if ( PRN_PRECEDENCE_MAP[ curOperatorTokenType ] >= PRN_PRECEDENCE_MAP[ nextOperatorTokenType ] ) // and precedence of top
                    break;

                compiledTokens[nextTokenIdx++] = (PRNToken) { .tokenType = nextOperatorTokenType };

                curStackDepth--;

                nextStackIdx -= 1;
            }

            curOperatorStackIdx = nextStackIdx + 1;

            operatorStack[curOperatorStackIdx++] = curCh;

            expressionIdx++;
            continue;

        }

        fprintf(stderr, "Unknown general error, failed to parse any token for %c %d\n", curCh, curCh );
        return NULL;



    }

    int32_t nextStackIdx;

    nextStackIdx = curOperatorStackIdx - 1;

    while ( nextStackIdx >= 0 )
    {
        unsigned char nextPotentialOperator;

        nextPotentialOperator = operatorStack[ nextStackIdx ];

        if ( nextPotentialOperator == '(' )
        {
            fprintf(stderr, "Mismatched parentheesis, open parenthesis still remanining after parse completed.\n");
            return NULL;
        }

        PRNTokenType nextOperatorTokenType;

        nextOperatorTokenType = PRN_OPERATOR_TO_TOKEN_TYPE[ nextPotentialOperator ];
        compiledTokens[nextTokenIdx++] = (PRNToken) { .tokenType = nextOperatorTokenType };

        nextStackIdx--;
    }


    _after_main_loop:

    switch ( curFieldPriority )
    {
        case FIELD_TYPE_PRIORITY_UNSIGNED:
            compiledExpression->compiledAsType = *outFieldType  = EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED;
            break;

        case FIELD_TYPE_PRIORITY_SIGNED:
            compiledExpression->compiledAsType = *outFieldType = EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED;
            break;

        case FIELD_TYPE_PRIORITY_FLOAT:

            compiledExpression->compiledAsType = *outFieldType = EAGLE_SCHEMA_FIELD_TYPE_FLOAT;
            break;
    }

    compiledExpression = je_realloc( compiledExpression,  sizeof(PRNCompiledExpression) + nextTokenIdx * sizeof(PRNToken) );

    compiledExpression->numTokens = nextTokenIdx;
    compiledExpression->maxStackDepth = maxStackDepth;

    return compiledExpression;

}
#endif

int64_t prn_evaluate_expression_as_int( PRNCompiledExpression *compiledExpression, int64_t *fieldValues )
{
    int64_t valueStack[ compiledExpression->maxStackDepth + 1 ];

    uint32_t curStackIdx = 0;
    uint32_t nextValueIdx = 0;

    uint32_t numTokens;

    numTokens = compiledExpression->numTokens;

    PRNToken *allTokens;

    allTokens = compiledExpression->tokens;

    for ( uint32_t tokenIdx=0; tokenIdx < numTokens; tokenIdx++ )
    {
        PRNToken curToken;

        curToken = allTokens[tokenIdx];

        switch( curToken.tokenType )
        {
            case PRN_TOKENTYPE_VARIABLE_VALUE:
                valueStack[ curStackIdx++ ] = fieldValues[ nextValueIdx++ ];
                break;

            case PRN_TOKENTYPE_CONST_VALUE:
                valueStack[ curStackIdx++ ] = curToken.tokenValue.asSignedInteger;
                break;

            case PRN_TOKENTYPE_OPERATION_ADD:
            {
                int64_t rightValue = valueStack[ --curStackIdx ];
                int64_t leftValue  = valueStack[ --curStackIdx ];

                valueStack[ curStackIdx++ ] = leftValue + rightValue;
                break;
            }
            case PRN_TOKENTYPE_OPERATION_SUB:
            {
                int64_t rightValue = valueStack[ --curStackIdx ];
                int64_t leftValue  = valueStack[ --curStackIdx ];

                valueStack[ curStackIdx++ ] = leftValue - rightValue;
                break;
            }
            case PRN_TOKENTYPE_OPERATION_MUL:
            {
                int64_t rightValue = valueStack[ --curStackIdx ];
                int64_t leftValue  = valueStack[ --curStackIdx ];

                valueStack[ curStackIdx++ ] = leftValue * rightValue;
                break;
            }
            case PRN_TOKENTYPE_OPERATION_DIV:
            {
                int64_t rightValue = valueStack[ --curStackIdx ];
                int64_t leftValue  = valueStack[ --curStackIdx ];

                if ( unlikely(rightValue == 0 ) )
                {
                    fprintf(stderr, "DIVIDE BY ZERO DETECTED, SHUT IT DOWN!!!! (returning 0)\n");
                    return 0;
                }

                valueStack[ curStackIdx++ ] = leftValue / rightValue;
                break;
            }

        }

    }

    if ( unlikely( curStackIdx > 1 ) )
    {
        fprintf(stderr, "Stack did not collapse to 0, final stackIdx is %d. malformed expression! Returning 0!\n", curStackIdx);
        return 0;
    }

    return valueStack[0];
}

uint64_t prn_evaluate_expression_as_uint( PRNCompiledExpression *compiledExpression, uint64_t *fieldValues )
{
    uint64_t valueStack[ compiledExpression->maxStackDepth + 1 ];

    uint32_t curStackIdx = 0;
    uint32_t nextValueIdx = 0;

    uint32_t numTokens;

    numTokens = compiledExpression->numTokens;

    PRNToken *allTokens;

    allTokens = compiledExpression->tokens;

    for ( uint32_t tokenIdx=0; tokenIdx < numTokens; tokenIdx++ )
    {
        PRNToken curToken;

        curToken = allTokens[tokenIdx];

        switch( curToken.tokenType )
        {
            case PRN_TOKENTYPE_VARIABLE_VALUE:
                valueStack[ curStackIdx++ ] = fieldValues[ nextValueIdx++ ];
                break;

            case PRN_TOKENTYPE_CONST_VALUE:
                valueStack[ curStackIdx++ ] = curToken.tokenValue.asUnsignedInteger;
                break;

            case PRN_TOKENTYPE_OPERATION_ADD:
            {
                uint64_t rightValue = valueStack[ --curStackIdx ];
                uint64_t leftValue  = valueStack[ --curStackIdx ];

                valueStack[ curStackIdx++ ] = leftValue + rightValue;
                break;
            }
            case PRN_TOKENTYPE_OPERATION_SUB:
            {
                uint64_t rightValue = valueStack[ --curStackIdx ];
                uint64_t leftValue  = valueStack[ --curStackIdx ];

                valueStack[ curStackIdx++ ] = leftValue - rightValue;
                break;
            }
            case PRN_TOKENTYPE_OPERATION_MUL:
            {
                uint64_t rightValue = valueStack[ --curStackIdx ];
                uint64_t leftValue  = valueStack[ --curStackIdx ];

                valueStack[ curStackIdx++ ] = leftValue * rightValue;
                break;
            }
            case PRN_TOKENTYPE_OPERATION_DIV:
            {
                uint64_t rightValue = valueStack[ --curStackIdx ];
                uint64_t leftValue  = valueStack[ --curStackIdx ];

                if ( unlikely(rightValue == 0 ) )
                {
                    fprintf(stderr, "DIVIDE BY ZERO DETECTED, SHUT IT DOWN!!!! (returning 0)\n");
                    return 0;
                }

                valueStack[ curStackIdx++ ] = leftValue / rightValue;
                break;
            }

        }

    }

    if ( unlikely( curStackIdx > 1 ) )
    {
        fprintf(stderr, "Stack did not collapse to 0, final stackIdx is %d. malformed expression! Returning 0!\n", curStackIdx);
        return 0;
    }

    return valueStack[0];
}

double prn_evaluate_expression_as_double( PRNCompiledExpression *compiledExpression, double *fieldValues )
{
    double valueStack[ compiledExpression->maxStackDepth + 1 ];

    uint32_t curStackIdx = 0;
    uint32_t nextValueIdx = 0;

    uint32_t numTokens;

    numTokens = compiledExpression->numTokens;

    PRNToken *allTokens;

    allTokens = compiledExpression->tokens;

    for ( uint32_t tokenIdx=0; tokenIdx < numTokens; tokenIdx++ )
    {
        PRNToken curToken;

        curToken = allTokens[tokenIdx];

        switch( curToken.tokenType )
        {
            case PRN_TOKENTYPE_VARIABLE_VALUE:
                valueStack[ curStackIdx++ ] = fieldValues[ nextValueIdx++ ];
                break;

            case PRN_TOKENTYPE_CONST_VALUE:
                valueStack[ curStackIdx++ ] = curToken.tokenValue.asDouble;
                break;

            case PRN_TOKENTYPE_OPERATION_ADD:
            {
                double rightValue = valueStack[ --curStackIdx ];
                double leftValue  = valueStack[ --curStackIdx ];

                valueStack[ curStackIdx++ ] = leftValue + rightValue;
                break;
            }
            case PRN_TOKENTYPE_OPERATION_SUB:
            {
                double rightValue = valueStack[ --curStackIdx ];
                double leftValue  = valueStack[ --curStackIdx ];

                valueStack[ curStackIdx++ ] = leftValue - rightValue;
                break;
            }
            case PRN_TOKENTYPE_OPERATION_MUL:
            {
                double rightValue = valueStack[ --curStackIdx ];
                double leftValue  = valueStack[ --curStackIdx ];

                valueStack[ curStackIdx++ ] = leftValue * rightValue;
                break;
            }
            case PRN_TOKENTYPE_OPERATION_DIV:
            {
                double rightValue = valueStack[ --curStackIdx ];
                double leftValue  = valueStack[ --curStackIdx ];

                if ( unlikely(rightValue == 0 ) )
                {
                    fprintf(stderr, "DIVIDE BY ZERO DETECTED, SHUT IT DOWN!!!! (returning 0)\n");
                    return 0;
                }

                valueStack[ curStackIdx++ ] = leftValue / rightValue;
                break;
            }

        }

    }

    if ( unlikely( curStackIdx > 1 ) )
    {
        fprintf(stderr, "Stack did not collapse to 0, final stackIdx is %d. malformed expression! Returning 0!\n", curStackIdx);
        return 0;
    }

    return valueStack[0];
}

// vim: set ts=4 st=4 sw=4 expandtab :
