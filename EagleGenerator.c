/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleGenerator.c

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

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <uuid.h>

#include "EagleTypes.h"
#include "EagleGenerator.h"

#include "jemalloc_or_slow.h"


EagleGenerator_Sequence * eagle_generator_sequence_create( uint64_t fieldNameFastHash )
{
    EagleGenerator_Sequence *seqGen;

    seqGen = je_malloc( sizeof(EagleGenerator_Sequence) );

    seqGen->fieldNameFastHash = fieldNameFastHash;
    seqGen->nextNum = 1; // Start at 1

    return seqGen;
}


void                      eagle_generator_sequence_destroy( EagleGenerator_Sequence *sequenceGen)
{
    je_free(sequenceGen);
}

uint64_t                  eagle_generator_sequence_next( EagleGenerator_Sequence *sequenceGen)
{
    return atomic_fetch_add(& sequenceGen->nextNum, 1);
}

void                      eagle_generator_sequence_ensure_past( EagleGenerator_Sequence *sequenceGen, uint64_t minValue )
{
    uint64_t curNextNum;

    curNextNum = sequenceGen->nextNum;

    if ( minValue >= curNextNum )
        atomic_store( & sequenceGen->nextNum, minValue + 1 );
}


EagleGenerator_Uuid     * eagle_generator_uuid_create( uint64_t fieldNameFastHash )
{
    EagleGenerator_Uuid *uuidGen;

    uuidGen = je_malloc( sizeof(EagleGenerator_Uuid) );

    uuidGen->fieldNameFastHash = fieldNameFastHash;

    return uuidGen;
}

void                      eagle_generator_uuid_destroy( EagleGenerator_Uuid *uuidGen)
{
    je_free(uuidGen);
}

//void                      eagle_generator_uuid_next( EagleGenerator_Uuid *uuidGen, uuid_t outUuid )
void                      eagle_generator_uuid_next( EagleGenerator_Uuid *uuidGen, char *buffer )
{
    uuid_t thisUuid;

    uuid_generate_random(thisUuid);

    uuid_unparse_upper(thisUuid, buffer);
}

// vim: set ts=4 st=4 sw=4 expandtab :
