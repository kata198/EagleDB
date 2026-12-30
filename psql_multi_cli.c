/*
 * psql_multi_cli.c - Persistent multi-connection client simulator for PostgreSQL
 *
 *      Copyright (c) 2026 Timothy Savannah, All Rights Reserved
 *
 *      Round-robin statements from a SQL file across a fixed pool of
 *      long-lived psql processes.  This is a closer match to real
 *      multi-client behaviour than spawning a fresh process per statement.
 *
 *      Build:  gcc -O2 -o psql_multi_cli psql_multi_cli.c
 *
 *      Usage:  ./psql_multi_cli <database-name> <statements.sql>
 *
 *      Note: assumes a running PostgreSQL server where the named database
 *      is accessible under the current user (or via PG* environment vars).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <errno.h>
#include <stdbool.h>
#include <signal.h>

#define NUM_CONNECTIONS 8

/* Set by SIGINT handler so the read loop can exit cleanly */
static volatile sig_atomic_t GOT_INTERRUPT = 0;

static void
handleSigInt(int signo)
{
    (void)signo;
    GOT_INTERRUPT = 1;
}


/* -------------------------------------------------------------------------- */
/* Input accumulation helpers (identical splitting logic)                     */
/* -------------------------------------------------------------------------- */

static char *
getNextCommand(char **nextLoadedContentsPtr)
{
    static char buffer[1024 * 1024];
    char *startPtr = *nextLoadedContentsPtr;
    char *curPtr = startPtr;

    if (*curPtr == '\0') {
        *nextLoadedContentsPtr = NULL;
        return NULL;
    }

    while (*curPtr != '\n' && *curPtr != '\0') {
        curPtr++;
    }

    if (startPtr >= curPtr) {
        return NULL;
    }

    size_t stringSize = (size_t)(curPtr - startPtr);
    memcpy(buffer, startPtr, stringSize);
    buffer[stringSize] = '\0';

    *nextLoadedContentsPtr = curPtr + 1;
    return buffer;
}


/* -------------------------------------------------------------------------- */
/* Main                                                                       */
/* -------------------------------------------------------------------------- */

int
main(int argc, char **argv)
{
    const char *dbName;
    char *loadFilename = NULL;
    size_t loadFileSize = 0;
    char *loadFileContents = NULL;
    int fdLoad = -1;
    char *cmd;
    struct stat stLoad;
    FILE *pipes[NUM_CONNECTIONS];
    int i;
    int nextPipe = 0;
    char cmdline[4096];

    if (argc != 3) {
        write(STDERR_FILENO,
              "Usage: psql_multi_cli <database-name> <statements.sql>\n",
              55);
        return 1;
    }

    dbName = argv[1];
    loadFilename = argv[2];

    if (stat(loadFilename, &stLoad) != 0) {
        fprintf(stderr, "Failed to stat sql file %s\n", loadFilename);
        return 1;
    }

    loadFileSize = (size_t)stLoad.st_size;
    fdLoad = open(loadFilename, O_RDONLY);
    if (fdLoad < 0) {
        fprintf(stderr, "Failed to open sql file %s\n", loadFilename);
        return 1;
    }

    loadFileContents = malloc(loadFileSize + 1);
    if (loadFileContents == NULL) {
        close(fdLoad);
        fprintf(stderr, "Out of memory for sql file\n");
        return 1;
    }

    if (read(fdLoad, loadFileContents, loadFileSize) != (ssize_t)loadFileSize) {
        close(fdLoad);
        free(loadFileContents);
        fprintf(stderr, "Failed to read entire sql file\n");
        return 1;
    }
    close(fdLoad);
    loadFileContents[loadFileSize] = '\0';

    signal(SIGINT, handleSigInt);

    /* Open the persistent pool of psql connections.
     * -q  quiet
     * -t  tuples only (no headers/footers)
     * Output from every child still lands on our stdout via inheritance.
     */
    snprintf(cmdline, sizeof(cmdline), "psql -q -t \"%s\"", dbName);

    for (i = 0; i < NUM_CONNECTIONS; i++) {
        pipes[i] = popen(cmdline, "w");
        if (pipes[i] == NULL) {
            fprintf(stderr, "popen failed for connection %d\n", i);
            /* Close any we already opened */
            while (--i >= 0) {
                pclose(pipes[i]);
            }
            free(loadFileContents);
            return 1;
        }
    }

    {
        char *nextCommandPtr = loadFileContents;

        while ((cmd = getNextCommand(&nextCommandPtr)) != NULL) {
            if (GOT_INTERRUPT) {
                break;
            }

            /* Skip pure whitespace / empty lines */
            {
                const char *p = cmd;
                while (*p != '\0' && (*p == ' ' || *p == '\t' || *p == '\r')) {
                    p++;
                }
                if (*p == '\0') {
                    continue;
                }
            }

            /* Round-robin into the next live pipe */
            fputs(cmd, pipes[nextPipe]);
            fputc('\n', pipes[nextPipe]);
            /* Optional: fflush if you want lower latency at the cost of more syscalls
             * fflush(pipes[nextPipe]);
             */

            nextPipe = (nextPipe + 1) % NUM_CONNECTIONS;
        }
    }

    /* Close everything cleanly so psql can finish and exit */
    for (i = 0; i < NUM_CONNECTIONS; i++) {
        pclose(pipes[i]);
    }

    free(loadFileContents);
    return 0;
}

/* vim: set ts=4 st=4 sw=4 expandtab : */
