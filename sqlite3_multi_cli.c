/*
 * sqlite3_multi_cli.c - Multi-threaded concurrent client simulator for SQLite3
 *
 *      Copyright (c) 2026 Timothy Savannah, All Rights Reserved
 *
 *      Derived from the Eagle SQL CLI multi-client testing pattern.
 *      Uses the same ThreadPool interface and SQL file loading/splitting
 *      mechanics.  Each worker opens a fresh sqlite3 process, feeds it
 *      one statement from the SQL file, and lets the child's stdout flow
 *      directly to the parent's stdout.
 *
 *      Build:  gcc -O2 -o sqlite3_multi_cli sqlite3_multi_cli.c -lpthread
 *      (ThreadPool.o / ThreadPool.h must be available in the link/include path)
 *
 *      Usage:  ./sqlite3_multi_cli <sqlite-db-file> <statements.sql>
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

#include "ThreadPool.h"

#define USE_THREADS 1
#define NUM_THREADS 4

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
/* Threaded command execution via popen to sqlite3                            */
/* -------------------------------------------------------------------------- */

typedef struct {
    char *cmd;
    const char *dbFilename;
} CommandContainer;

static void *
executeCommandThreaded(void *commandContainerPtr)
{
    CommandContainer *container = (CommandContainer *)commandContainerPtr;
    char cmdline[4096];
    FILE *pipe;

    /* -batch forces non-interactive mode; -line produces key=value rows
     * which is reasonably close to the Eagle printSelectResults format
     * and avoids the interactive pager / header noise. */
    snprintf(cmdline, sizeof(cmdline),
             "sqlite3 -batch -line \"%s\"", container->dbFilename);

    pipe = popen(cmdline, "w");
    if (pipe == NULL) {
        fprintf(stderr, "popen failed for: %s\n", cmdline);
        free(container->cmd);
        free(container);
        return NULL;
    }

    /* Feed the single statement.  The trailing newline helps the CLI
     * recognise end-of-statement when the original line lacked a ';'. */
    fputs(container->cmd, pipe);
    fputc('\n', pipe);

    pclose(pipe);

    free(container->cmd);
    free(container);
    return NULL;
}


/* -------------------------------------------------------------------------- */
/* Main                                                                       */
/* -------------------------------------------------------------------------- */

int
main(int argc, char **argv)
{
    const char *dbFilename;
    char *loadFilename = NULL;
    size_t loadFileSize = 0;
    char *loadFileContents = NULL;
    int fdLoad = -1;
    char *cmd;
    struct stat stLoad;

    if (argc != 3) {
        write(STDERR_FILENO,
              "Usage: sqlite3_multi_cli <sqlite-db-file> <statements.sql>\n",
              60);
        return 1;
    }

    dbFilename = argv[1];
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

#ifdef USE_THREADS
    ThreadPool *threadPool;
    threadPool = threadpool_create(NUM_THREADS, NULL, &executeCommandThreaded);
    threadpool_start(threadPool);
#endif

    {
        char *nextCommandPtr = loadFileContents;

        while ((cmd = getNextCommand(&nextCommandPtr)) != NULL) {
            if (GOT_INTERRUPT) {
                break;
            }

            /* Skip pure whitespace / empty lines so we do not spawn
             * useless sqlite3 processes. */
            {
                const char *p = cmd;
                while (*p != '\0' && (*p == ' ' || *p == '\t' || *p == '\r')) {
                    p++;
                }
                if (*p == '\0') {
                    continue;
                }
            }

#ifdef USE_THREADS
            CommandContainer *container = malloc(sizeof(CommandContainer));
            if (container == NULL) {
                fprintf(stderr, "Out of memory for command container\n");
                break;
            }

            size_t cmdLen = strlen(cmd);
            char *newCmd = malloc(cmdLen + 1);
            if (newCmd == NULL) {
                free(container);
                fprintf(stderr, "Out of memory for command copy\n");
                break;
            }
            memcpy(newCmd, cmd, cmdLen + 1);

            container->cmd = newCmd;
            container->dbFilename = dbFilename;

            threadpool_queue_data(threadPool, container);
#else
            /* Single-threaded fallback for debugging */
            CommandContainer c = { .cmd = cmd, .dbFilename = dbFilename };
            executeCommandThreaded(&c);
#endif
        }

#ifdef USE_THREADS
        threadpool_wait_to_complete(threadPool);
        threadpool_destroy(threadPool);
#endif
    }

    free(loadFileContents);
    return 0;
}

/* vim: set ts=4 st=4 sw=4 expandtab : */
