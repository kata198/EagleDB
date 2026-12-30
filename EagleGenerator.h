/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleGenerator.h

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

    EagleGenerator - Definition and implemention of types used to represent Generators.

        SEQUENCE generators and UUID generators are both supported, other types maybe later.

        Actual Generator work happens in EagleTable.c , this file is just for the types

**********************************************************************************/
#ifndef _EAGLE_GENERATOR_H
#define _EAGLE_GENERATOR_H

#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <uuid.h>


#include "EagleTypes.h"


typedef struct
{
    _Atomic uint64_t     nextNum;

    uint64_t             fieldNameFastHash;

    // TODO: Add fieldName back on here for error messages

} EagleGenerator_Sequence;


typedef struct
{
    uint64_t             fieldNameFastHash;

} EagleGenerator_Uuid;


typedef enum
{
    EAGLE_GENERATOR_TYPE_SEQUENCE = 1,
    EAGLE_GENERATOR_TYPE_UUID     = 2

} EagleGenerator_Type;


EagleGenerator_Sequence * eagle_generator_sequence_create( uint64_t fieldNameFastHash );
void                      eagle_generator_sequence_destroy( EagleGenerator_Sequence *sequenceGen);

uint64_t                  eagle_generator_sequence_next( EagleGenerator_Sequence *sequenceGen);

void                      eagle_generator_sequence_ensure_past( EagleGenerator_Sequence *sequenceGen, uint64_t minValue );


EagleGenerator_Uuid     * eagle_generator_uuid_create( uint64_t fieldNameFastHash );
void                      eagle_generator_uuid_destroy( EagleGenerator_Uuid *uuidGen);

void                      eagle_generator_uuid_next( EagleGenerator_Uuid *uuidGen, char *buffer );
//void                      eagle_generator_uuid_next( EagleGenerator_Uuid *uuidGen, uuid_t outUuid);


#endif
