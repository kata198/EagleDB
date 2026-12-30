/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EaglePRN.h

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
#ifndef _EAGLE_PRN_H
#define _EAGLE_PRN_H

#include "EagleTypes.h"

#include "EagleSchema.h"

typedef enum __attribute__((__packed__)) {

    PRN_TOKENTYPE_CONST_VALUE = 1,
    PRN_TOKENTYPE_VARIABLE_VALUE = 2,

    PRN_TOKENTYPE_OPERATION_ADD = 3,
    PRN_TOKENTYPE_OPERATION_SUB = 4,
    PRN_TOKENTYPE_OPERATION_MUL = 5,
    PRN_TOKENTYPE_OPERATION_DIV = 6

} PRNTokenType;

#define MAX_NUM_TOKEN_TYPES 6

extern uint32_t PRN_PRECEDENCE_MAP[];

#define prn_get_token_precedence( _tokenType ) ( PRN_PRECEDENCE_MAP[ (_tokenType) ] )


typedef struct
{
    PRNTokenType tokenType;

    union
    {
        uint64_t  asUnsignedInteger;
        int64_t   asSignedInteger;
        double    asDouble;

    } tokenValue;

} PRNToken;

typedef struct __attribute__((__packed__))
{
    uint32_t numTokens;
    uint32_t maxStackDepth;

    EagleSchema_Field_Type compiledAsType;

    PRNToken tokens[];

} PRNCompiledExpression;


PRNCompiledExpression * prn_compile_expression( sized_ptr_t expression, range_span32 *variableSpans, uint32_t numVariableSpans, EagleSchema_Field_Type minFieldType);


int64_t prn_evaluate_expression_as_int( PRNCompiledExpression *compiledExpression, int64_t *fieldValues );
uint64_t prn_evaluate_expression_as_uint( PRNCompiledExpression *compiledExpression, uint64_t *fieldValues );
double prn_evaluate_expression_as_double( PRNCompiledExpression *compiledExpression, double *fieldValues );

#endif
