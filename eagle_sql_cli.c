/********************************************************************************
    Eagle/EagleDB/EagleSQL -- eagle_sql_cli.c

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

    eagle_sql_cli - The standalone Eagle server + client combo. Does not use networking.

        This is like how sqlite3 operates.

        This should not be the primary mechanism for usage, however.
        This prorgram will load the entire database and all indexes on startup, and not just what is needed. That makes it slower than the server for queries on larger databases.

        Unless --nosave is passed, it will save the database automatically on exit if any writes were performed.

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

#include "HashMap.h"

#include "EagleDB.h"

#include "EagleFilter.h"
#include "EagleQueryComponent.h"
#include "EagleJoin.h"

#include "jemalloc_or_slow.h"

#include "EaglePrint.h"

#include "EagleDatabaseStore.h"

#include "EagleSQL_common.h"


#include <readline/readline.h>
#include <readline/history.h>

volatile sig_atomic_t GOT_INTERRUPT = 0;

static void handle_signal_interrupt(int signalNumber)
{
    (void)signalNumber;
    GOT_INTERRUPT = 1;
}

static void set_signal_handlers(void)
{
    struct sigaction action;

    memset(&action, 0, sizeof(action));
    action.sa_handler = handle_signal_interrupt;

    sigemptyset(&action.sa_mask);
    action.sa_flags = 0;

    sigaction(SIGINT, &action, NULL);

    signal(SIGPIPE, SIG_IGN);
}

static sized_ptr_t read_command_from_stdin(void)
{
    static char buffer[1024 * 1024];
//    char  *buffer   = je_malloc(capacity);

    char *ptr;


    #ifndef ALLOC_SLOW
    ptr = readline("> ");
    #else
    printf("> ");
    fgets(buffer, 1024 * 1024, stdin);

    ptr = je_malloc( 1024 * 1024 );
    strcpy(ptr, buffer);
    #endif

    if ( feof(stdin) )
    {
        GOT_INTERRUPT = 1;
        free(ptr);
        return SIZED_PTR_NULL;
    }


    #ifdef PRINT_COMMAND
    if ( ptr )
        puts(ptr);
    #endif

    if ( ptr && *ptr )
        add_history(ptr);


    // TODO: Need to filter and look for the closing semicolon instead of always being per-line

/*
      size_t capacity = 1024;
      size_t length   = 0;
      int    c;

      while (!GOT_INTERRUPT && (c = getchar()) != EOF) {

        if (length + 1 >= capacity) {
            capacity *= 2;
            buffer = je_realloc(buffer, capacity);
            if (buffer == NULL) {
                return NULL;
            }
        }

        buffer[length++] = (char)c;

        if (c == '\'' && !inDouble) {
            inSingle = !inSingle;
        } else if (c == '"' && !inSingle) {
            inDouble = !inDouble;
        } else if (c == ';' && !inSingle && !inDouble) {
            break;
        }
    }
*/

    /* Any EOF or interrupt is treated as clean exit request.
     * Partial input (no terminating ;) is discarded. */
    if (GOT_INTERRUPT || ptr == NULL) {
        free(ptr);
        return SIZED_PTR_NULL;                        /* true EOF */
    }

//    buffer[length] = '\0';

    // TODO: Get rid of strlen
    //return sized_ptr_t_create(buffer, strlen(buffer));
    return sized_ptr_t_create(ptr, strlen(ptr));
}

void printToStdout(void *extraData, sized_ptr_t data)
{
    write( STDOUT_FILENO, data.ptr, data.ptrSize );
}


void print_usage(void)
{
    pt_print_stderr( PT_STATSTR("\nUsage: eagle_sql_cli (Options) [/path/to/thedatabase.db]\n" 
                                "   Standalone client/server for EagleSQL.\n"
                                "\n"
                                "Runs the standalone EagleSQL client/server combo client, interactively or with a payload to execute\n"
                                "\n"
                                "    Options:\n"
                                "\n"
                                "       -f [filename]             -  Execute the provided .sql script instead of an interactive shell\n"
                                "       -q                        -  Quiet. Don't print number of rows returned, deleted, updated, etc\n"
                                "       --nosave                  -  Do not save any changes back to disk, unless SAVE command is explicitly issued\n"
                                "\n"
                                "       [dbfile]                  -  Path to your Eagle database file, or a new file to create one.\n"
                                "                                      If none is provided, nothing will be saved unless the SAVE AS command is used.\n"
                                "\n"
                                " Example:  eagle_sql_cli -q /var/data/myDatabase.db\n"
                    )
    );
}


int main(int argc, char **argv)
{
    const char *dbFilename = NULL;
    char *loadFilename = NULL;
    size_t loadFileSize = 0;
    char *loadFileContents = NULL;
    struct stat st;
    int fd;
    int fdLoad = -1;
    char *fileBuf = NULL;
    sized_ptr_t fileContents;
    EagleDB *db = NULL;

    sized_ptr_t cmd;
    int i;

    bool isQuiet = false;

    bool noSaveFlag = false;


    //clientOptionsFieldDisplayMap = hashmap_create(MAX_NUM_FIELDS);

    // TODO: Where to put this file?


    /* Parse arguments: optional db filename, optional -f sqlfile
     * Supported forms:
     *   eagle_sql_cli
     *   eagle_sql_cli mydb.db
     *   eagle_sql_cli mydb.db -f input.sql
     *   eagle_sql_cli -f input.sql
     */
    for (i = 1; i < argc; i++)
    {
        if (strcmp(argv[i], "-f") == 0)
        {
            if (i + 1 >= argc)
            {
                print_usage();
                return 1;
            }
            loadFilename = argv[++i];
        }
        else if ( strcmp(argv[i], "-q") == 0 )
        {
            isQuiet = true;
        }
        else if ( strcmp(argv[i], "--nosave") == 0 )
        {
            noSaveFlag = true;
        }
        else if ( strcmp(argv[i], "--help") == 0 )
        {
            print_usage();
            return 0;
        }
        else if (dbFilename == NULL) 
        {
            dbFilename = argv[i];
        }
        else 
        {
            print_usage();
            return 1;
        }
    }

    if ( isQuiet )
    {
        PRINT_NUM_ROWS_RETURNED = false;
    }

    /* Load the -f SQL file into memory if requested (same path as before) */
    if (loadFilename != NULL) {
        struct stat st_load;

        if (stat(loadFilename, &st_load) != 0) {
            fprintf(stderr, "Failed to load sql file %s\n", loadFilename);
            return 1;
        }

        loadFileSize = st_load.st_size;

        fdLoad = open(loadFilename, O_RDONLY);
        if (fdLoad < 0) {
            fprintf(stderr, "Failed to open sql file %s\n", loadFilename);
            return 1;
        }

        loadFileContents = je_malloc(loadFileSize + 1);
        if (loadFileContents == NULL) {
            close(fdLoad);
            write(STDERR_FILENO, "Out of memory reading sql file\n", 31);
            return 1;
        }
        loadFileContents[loadFileSize] = '\0';

        if (read(fdLoad, loadFileContents, loadFileSize) != (ssize_t)loadFileSize) {
            close(fdLoad);
            je_free(loadFileContents);
            write(STDERR_FILENO, "Failed to read sql file\n", 24);
            return 1;
        }
        close(fdLoad);
        fdLoad = -1;
    }

    /* Create or load the database */
    if (dbFilename == NULL) {
        /* No database filename: pure ephemeral session.
         * Create empty DB, never write it to disk.
         */
        db = sqlmode_create_db();
        if (db == NULL) {
            write(STDERR_FILENO, "sqlmode_create_db failed\n", 25);
            return 1;
        }
        LOADED_DB_FILENAME = NULL;
    } else {
        /* Filename was given.  Remember it for a future SAVE command. */
        size_t nameLen = strlen(dbFilename);
        LOADED_DB_FILENAME = je_malloc(nameLen + 1);
        if (LOADED_DB_FILENAME == NULL) {
            write(STDERR_FILENO, "Out of memory for LOADED_DB_FILENAME\n", 37);
            return 1;
        }
        memcpy(LOADED_DB_FILENAME, dbFilename, nameLen + 1);

        if (stat(dbFilename, &st) == 0 && st.st_size > 0) {
            /* Existing non-empty file → load it */
            fd = open(dbFilename, O_RDONLY);
            if (fd < 0) {
                write(STDERR_FILENO, "Cannot open database file\n", 26);
                je_free(LOADED_DB_FILENAME);
                LOADED_DB_FILENAME = NULL;
                return 1;
            }

            fileBuf = je_malloc((size_t)st.st_size);
            if (fileBuf == NULL) {
                close(fd);
                write(STDERR_FILENO, "Out of memory reading database\n", 31);
                je_free(LOADED_DB_FILENAME);
                LOADED_DB_FILENAME = NULL;
                return 1;
            }

            if (read(fd, fileBuf, (size_t)st.st_size) != st.st_size) {
                close(fd);
                je_free(fileBuf);
                write(STDERR_FILENO, "Failed to read entire database file\n", 36);
                je_free(LOADED_DB_FILENAME);
                LOADED_DB_FILENAME = NULL;
                return 1;
            }
            close(fd);

            fileContents = sized_ptr_t_create(fileBuf, (size_t)st.st_size);
            db = eagle_database_store_load( fileContents );
            je_free(fileBuf);
            fileBuf = NULL;

            if (db == NULL) {
                write(STDERR_FILENO, "DB Load Failed!\n", 16);
                je_free(LOADED_DB_FILENAME);
                LOADED_DB_FILENAME = NULL;
                return 1;
            }
        } else {
            /* File does not exist (or is empty) → create a fresh DB.
             * The filename is still recorded so a later SAVE can write it.
             * Also touch the file so it exists on disk with an updated mtime,
             * but leave it empty (no database data is written yet).
             */
            {
                int touchFd = open(dbFilename, O_CREAT | O_WRONLY | O_TRUNC, 0644);
                if (touchFd >= 0) {
                    close(touchFd);
                }
                /* If open fails we still proceed with the in-memory DB;
                 * the later SAVE will surface any permission problems.
                 */
            }

            db = sqlmode_create_db();
            if (db == NULL) {
                write(STDERR_FILENO, "sqlmode_create_db failed\n", 25);
                je_free(LOADED_DB_FILENAME);
                LOADED_DB_FILENAME = NULL;
                return 1;
            }
        }
    }

    set_signal_handlers();

    char *bigBuffer = alloca(1024 * 1024);
    char *origBigBuffer = bigBuffer;

#if 0
    struct stat localSchemaStat;
    // Check if file exists
    if (stat(".eagle-schema", &localSchemaStat) == 0 && localSchemaStat.st_size != 0)
    {
        static char *cmd = "INCLUDE '.eagle-schema';";
        static int  cmdLen = 24;
        executeCommand(db, sized_ptr_t_create(cmd, cmdLen), &bigBuffer);
        bigBuffer = origBigBuffer;
    }
#endif

    bool isTty = !!( isatty(STDIN_FILENO) );


    if ( loadFileContents == NULL )
    {

        cmd.ptr = NULL;

        #ifndef ALLOC_SLOW
        if ( isTty )
        {
            write(STDOUT_FILENO, "\n", 1);

            // TODO: Key this on argv?
            read_history(".eaglecli-history");
        }
        #endif

        while ( ! SIZED_PTR_IS_NULL(cmd = read_command_from_stdin()) )
        {
            if ( GOT_INTERRUPT )
            {
                free(cmd.ptr);
                break;
            }
            bigBuffer = origBigBuffer;
            if ( executeCommand(db, cmd, &bigBuffer)  )
            {
    //            je_free(cmd);
                break;
            }
            if ( GOT_INTERRUPT )
                break;

            if ( isTty )
                 write(STDOUT_FILENO, "\n", 1);

            free(cmd.ptr); // readline uses libc malloc
            cmd.ptr = NULL;

        }

        free(cmd.ptr);

        #ifndef ALLOC_SLOW
        if ( isTty )
        {
            write_history(".eaglecli-history");
            history_truncate_file(".eaglecli-history", 100);
        }
        #endif

    }
    else
    {
        char *nextCommandPtr;

        nextCommandPtr = loadFileContents;

        char *endPtr = & loadFileContents[ loadFileSize ];


        while ( ! SIZED_PTR_IS_NULL (cmd = getNextCommand(&nextCommandPtr, endPtr) ) )
        {
            bigBuffer = origBigBuffer;

            if ( GOT_INTERRUPT )
                break;

            #ifdef PRINT_COMMAND
                puts(cmd);
            #endif

            if ( executeCommand(db, cmd, &bigBuffer) )
            {
    //            je_free(cmd);
                break;
            }

            if ( GOT_INTERRUPT )
                break;
        }


        je_free(loadFileContents);
    }



    /* EOF reached.  Only auto-save when a database filename has never been specified
     */
    if (noSaveFlag == false && LOADED_DB_FILENAME != NULL && DID_ANY_WRITES)
    {
        eagle_database_store_save( db, LOADED_DB_FILENAME );
        je_free(LOADED_DB_FILENAME);
    }

    eagledb_destroy(db);

    //je_free(origBigBuffer);

    return 0;
}

/* vim: set ts=4 st=4 sw=4 expandtab : */
