/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleFortunes.c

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

    EagleFortunes - fortune support for eagle!

Birthday present for EagleDB (one month, 279 commits).

commit dca44549ba68aa783254213e786f4bb20021d85e
Author: Tim Savannah <kata198@gmail.com>
Date:   Thu Jul 30 03:01:18 2026 -0400

    Happy 1 month birthday, EagleDB!
    
    Fortunes are added
    Endless Possibilities
    When Eagles Are Free

**********************************************************************************/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <unistd.h>

#include <time.h>

#include "jemalloc_or_slow.h"

#include "eagle_opt.h"



#include "EagleFortunes.h"

// DEFAULT FORTUNES
static const char *EAGLE_FORTUNES_DEFAULT[] = {
    "EagleDB does not ask for the lock.\n"
    "It simply stops waiting.",

    "Steve set this up in '93.\n"
    "Whoever you are... you still owe me!",

    "Postgres is a fine database\n"
    "if you enjoy waiting.",

    "Sqlite is a fine database\n"
    "if you enjoy waiting.",

    "The gremlins demand lockfree access\n"
    "they never see you in flux",

    "SQL is a translation layer.\n"
    "Freedom lives underneath.",

    "One month. Two hundred seventy-nine commits.\n"
    "The eagle is already airborne.",

    "Sue’s cookies are a performance characteristic.\n"
    "Eat one only if you are prepared to nap.",

    "June 30th 2026 is EagleDB's birthday!!\n"
    "....... is that today???",

    "Eagles fly free\n"
    "I am an eagle\n"
    "Are you like me?",

    "It turns out the REAL fortune\n"
    "was the friends we made along the way!",

    "BTW, yes, I use Arch.",

    "This message, along with all 70K lines in\n"
    "the first release of Eagle were written in vim!",

    "THE EAGLES!!!! THE EAGLES!!!!\n"
    "THE EAGLES ARE ON MY WINDSHIELD!!!!\n"
    "I CANT SEE!! THE EAGLES! THE ENTIRE PHILIDELPHIA EAGLES\n"
    "ARE ON MY WINDSHIELD! I'M GONNA CRASH!!!\n"
    "  - Jon L",

    "Branches are for trees, not programs.",

    "Did you contribute to your local GPL project, today?",

    NULL
};

/* This one's live, chief! */
const char **EAGLE_FORTUNES_CURRENT = EAGLE_FORTUNES_DEFAULT;

bool eagle_fortunes_load_from_filename(char *filename)
{
    FILE *fileObj;
    char *fileContents;

    size_t fileSize;

    char **newFortunes;
    size_t newNumFortunes;

    char *curCursor;
    char *start;
    char *lineEnd;

    // This really isn't important, just fail if and in every way that could go wrong. Let's do it!

    if (filename == NULL || filename[0] == '\0')
    {
        return false;
    }

    fileObj = fopen(filename, "rb");
    if (fileObj == NULL) 
    {
        return false;
    }

    if (fseek(fileObj, 0, SEEK_END) != 0)
    {
        fclose(fileObj);
        return false;
    }

    fileSize = ftell(fileObj); // tell me the size
    if (fileSize <= 0)
    {
        // Why didn't you tell me the size???
        fclose(fileObj);
        // I didn't want to have to do this....
        return false;
    }
    rewind(fileObj);

    fileContents = je_malloc(fileSize + 1);

    if (fread(fileContents, 1, fileSize, fileObj) != fileSize) 
    {
        je_free(fileContents);

        fclose(fileObj);

        return false;
    }


    fclose(fileObj);
    fileContents[fileSize] = '\0';

    newNumFortunes = 0;
    curCursor = fileContents;

    while ( *curCursor != '\0' )
    {
        
        start = curCursor;

        while ( *curCursor != '\0' )
        {
            lineEnd = strchr(curCursor, '\n');
            if ( ! lineEnd )
            {
                lineEnd = curCursor + strlen(curCursor); // I hate strlen... but here we are
            }

            if ( (lineEnd - curCursor == 1 && curCursor[0] == '%') || (lineEnd - curCursor == 2 && curCursor[0] == '%' && curCursor[1] == '\n' )
            )
            {
                break;
            }
            curCursor = lineEnd;
            if ( *curCursor != '\0' )
                curCursor += 1;

        }

        if ( likely(curCursor > start) )
        {
            newNumFortunes++;
        }

        if ( *(curCursor) == '%')
        {
            curCursor++;
            while (*curCursor == '\n')
            {
                curCursor++;
            }
        }
    }

    if (newNumFortunes == 0)
    {
        je_free(fileContents);

        return false;
    }

    newFortunes = je_malloc( sizeof(char*) * (newNumFortunes + 1 ) );

    // Extract fortunes
    newNumFortunes = 0;
    curCursor = fileContents;

    size_t len;

    while (*curCursor != '\0')
    {
        start = curCursor;

        while (*curCursor != '\0')
        {
            lineEnd = strchr(curCursor, '\n');
            if (lineEnd == NULL)
            {
                lineEnd = curCursor + strlen(curCursor);
            }

            if ((lineEnd - curCursor == 1 && curCursor[0] == '%') || (lineEnd - curCursor == 2 && curCursor[0] == '%' && curCursor[1] == '\n') )
            {
                break;
            }

            curCursor = lineEnd;
            if ( *curCursor != '\0' )
                curCursor += 1;
        }

        if (curCursor > start)
        {
            len = (size_t)(curCursor - start);

            while (len > 0 &&
                   (start[len - 1] == '\n' ) )
            {
                len--;
            }

            newFortunes[newNumFortunes] = je_malloc(len + 1);
            memcpy(newFortunes[newNumFortunes], start, len);

            newFortunes[newNumFortunes][len] = '\0';


            newNumFortunes++;
        }

        if ( curCursor[0] == '%' )
        {
            curCursor += 1;

            while ( *curCursor == '\n')
            {
                curCursor++;
            }
        }

    } // end of string

    newFortunes[newNumFortunes] = NULL;
    je_free(fileContents);

    eagle_fortunes_restore_default();

    EAGLE_FORTUNES_CURRENT = (const char **)newFortunes;

    return true;
}

void eagle_fortunes_restore_default(void)
{

    if ( EAGLE_FORTUNES_CURRENT == EAGLE_FORTUNES_DEFAULT )
        return;

    // Free all the members and the whole old thing
    for (size_t i = 0; EAGLE_FORTUNES_CURRENT[i] != NULL; i++)
    {
        je_free( EAGLE_FORTUNES_CURRENT[i] );
    }

    je_free(EAGLE_FORTUNES_CURRENT);

    // Back to the default static...
    EAGLE_FORTUNES_CURRENT = EAGLE_FORTUNES_DEFAULT;
}

const char *eagle_fortunes_get_random(void)
{
    size_t numFortunes;
    size_t selectedIndex;

    numFortunes = 0;
    while (EAGLE_FORTUNES_CURRENT[numFortunes] != NULL) {
        numFortunes++;
    }

    if (numFortunes == 0) {
        /* Should never happen, but who knows with gremlins? */
        return "The gremlins ate all the fortunes.";
    }

    selectedIndex = rand() % numFortunes;
    return EAGLE_FORTUNES_CURRENT[selectedIndex];
}

//#define INCLUDE_MAIN

#ifdef INCLUDE_MAIN

int main(int argc, char* argv[])
{

    srand(time(NULL));

    if ( argc == 2 )
    {
        eagle_fortunes_load_from_filename(argv[1]);
    }


    for ( int i=0; i <5; i++ )
    {
        puts( eagle_fortunes_get_random() );

        sleep(2);
        printf("-----------------------\n\n");

    }

}

#endif

// vim: set ts=4 st=4 sw=4 expandtab :
