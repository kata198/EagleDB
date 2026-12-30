/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleServer.c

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

    EagleServer - The server process for EagleSQL.

        Binds to port 1776 (TODO: make configurable) on 0.0.0.0.
        Has unix domain socket support, as a compile-time option, incompatible with TCP mode.

        Runs a configurable number of threads, default 8. Each thread is capable of serving a client and accessing the database.

        Splits error output between its own console (server-related logging) and user (for user-initiated errors like query issues)

        Runs non-blocking, using 8K chunk sizes between client/server (TODO: make tunable) 

    performance is very good.

**********************************************************************************/

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <alloca.h>

#include "HashMap.h"
#include "EagleDB.h"
#include "ThreadPool.h"

#include <sys/stat.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <errno.h>
#include <stdbool.h>
#include <signal.h>

#ifdef __linux__
#include <sys/prctl.h>
#include <linux/prctl.h>
#endif

#include "EagleTypes.h"
#include "EagleSort.h"

#include "EagleFortunes.h"

#include "EagleSQL.h"

#include "HashMap.h"

#include "EagleDB.h"

#include "EagleDatabaseStore.h"


#include "EagleFilter.h"
#include "EagleQueryComponent.h"
#include "EagleJoin.h"

#include "jemalloc_or_slow.h"

#include "EaglePrint.h"

#include "EagleSQL_common.h"
#include "EagleServer.h"

#include "EagleServer_common.h"


#include "eagle_time.h"

static uint32_t NUM_SERVING_THREADS = 8;
//#define NUM_SERVING_THREADS 1


// TODO: Implement the expansion drain.
//          Have an atomic static (or on EagleDB) flag, isReadOnly
//
//             Add counters for all of the WRITE operations, numActiveWriters ++ , doOperation(), numActiveWriters --.
//
//             lock function obtains a global mutex (saving and optimize table etc will use it), sets isReadOnly = true, waits for numActiveWriters to = 0, sleeps, checks again, does its work
//              Any incoming WRITE connections spin on isReadOnly until it clears, and then they continue normally.
//
//          This allows reads to stay lock unaware while we have a lock for saving the database and optimizing tables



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

static int create_socket_get_fd(int port)
{
    int listenFd;

    #ifndef USE_UNIX_SOCKET
        int reuseAddr = 1;

        struct sockaddr_in addr;
        listenFd = socket(AF_INET, SOCK_STREAM, 0);
        if (listenFd < 0)
        {
            fprintf(stderr, "Failed to get fd > 0 for socket\n");
            return -1;
        }

        reuseAddr = 1;
        if (setsockopt(listenFd, SOL_SOCKET, SO_REUSEADDR, &reuseAddr, sizeof(int)) != 0)
        {
            fprintf(stderr, "Failed to reuse addr for socket\n");
            close(listenFd);
            return -1;
        }

        memset(&addr, 0x0, sizeof(struct sockaddr_in));

        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        addr.sin_port = htons((uint16_t)port);

    #else
        struct sockaddr_un addr;
        listenFd = socket(AF_UNIX, SOCK_STREAM, 0);

        if ( listenFd < 0 )
        {
            fprintf(stderr, "Failed to get fd > 0 for socket\n");
            return -1;
        }

        unlink("/tmp/eagle.sock");

        memset(&addr, 0x0, sizeof(struct sockaddr_un));
        addr.sun_family = AF_UNIX;
        strcpy(addr.sun_path, "/tmp/eagle.sock");
    #endif


    if (bind(listenFd, (struct sockaddr *)&addr, sizeof(addr)) != 0)
    {
        fprintf(stderr, "Failed to bind socket. Is another instance of EagleDB running?\n");
        close(listenFd);
        return -1;
    }

    if (listen(listenFd, 8) != 0)
    {
        fprintf(stderr, "Failed to listen to socket.\n");
        close(listenFd);
        return -1;
    }

    return listenFd;
}

// Take a void pointer so it fits within the PrintHandler interface, compiler needs to be forced to not optimize the call
void _write_sptr_to_socketbuffers_ptr(void *sockBuffersPtr, sized_ptr_t data)
{
    write_sptr_to_socketbuffers( (Socket_Buffers*)sockBuffersPtr, data);
}


void *runClientSession_Threaded(void *_args)
{
    ClientSession_Threaded_Args *args;

    args = (ClientSession_Threaded_Args*)_args;

    Socket_Buffers *socketBuffers = args->socketBuffers;
    EagleDB *db = args->db;

    char *bigBuffer = je_malloc(1024 * 1024);

    PrintFunction *printHandler;

    printHandler = je_malloc( sizeof(PrintFunction) );

    *printHandler = (PrintFunction) { .extraData = socketBuffers, .func = _write_sptr_to_socketbuffers_ptr };

    // TODO: Add a wrapper which will put a unique connection id before the prints for server-side printing, for association. e.x: [123] - Something happened
    //          Also, implement server-side printing besides pt_print_stderr

    pt_register_client_output_std_handler( printHandler );
    pt_register_client_output_err_handler( printHandler );

    runClientSession(socketBuffers, db, bigBuffer);

    je_free(printHandler);
    je_free(bigBuffer);
    socket_buffers_destroy(socketBuffers);
//    je_free(socketBuffers);


    return NULL;
}


void runClientSession(Socket_Buffers *sock, EagleDB *db, char *origBigBuffer)
{
    sized_ptr_t cmd;
    char *bigBuffer;
    int executeResult;

    while (!GOT_INTERRUPT)
    {
        cmd = get_next_command_from_socket(sock);

        // If no input,
        if (SIZED_PTR_IS_NULL(cmd))
            break;

        bigBuffer = origBigBuffer;
        executeResult = executeCommand(db, cmd, &bigBuffer);
        if (executeResult != 0) // executeCommand returns 1 if we should quit
            break;
    }
}

int loop_accept_connections(EagleDB *db, char *origBigBuffer)
{
    int listenFd;
    int clientFd;
    struct sockaddr_in clientAddr;
    socklen_t clientAddrLen;
    char clientIp[INET_ADDRSTRLEN];

    set_signal_handlers();

    listenFd = create_socket_get_fd(SERVER_LISTEN_PORT);
    if (listenFd < 0)
        return 1;

    #ifndef USE_UNIX_SOCKET
        fprintf(stderr, "server: listening on 0.0.0.0:%d\n",
                SERVER_LISTEN_PORT);
    #else
        fprintf(stderr, "server: listening on /tmp/eagle.sock\n");
    #endif

    ThreadPool *threadPool;
    ThreadPool_Options threadPoolOptions = { .poll_usecs=420, .noResults=1 };
    threadPool = threadpool_create( NUM_SERVING_THREADS , &threadPoolOptions, runClientSession_Threaded);

    threadpool_start(threadPool);


    while (!GOT_INTERRUPT)
    {
        clientAddrLen = sizeof(clientAddr);
        clientFd = accept(listenFd, (struct sockaddr *)&clientAddr, &clientAddrLen);
        if (clientFd < 0)
        {
            if (errno == EINTR)
                continue;
            break;
        }

        if (inet_ntop(AF_INET, &clientAddr.sin_addr, clientIp, sizeof(clientIp)) == NULL)
            snprintf(clientIp, sizeof(clientIp), "unknown");

        fprintf(stderr, "server: accepted %s:%u\n",
                clientIp, (unsigned)ntohs(clientAddr.sin_port));

        Socket_Buffers *threadSock;

        threadSock = socket_buffers_create(clientFd);

        ClientSession_Threaded_Args *clientSessionArgs = je_malloc( sizeof(ClientSession_Threaded_Args) );

        *clientSessionArgs = (ClientSession_Threaded_Args) { .socketBuffers=threadSock, .db=db };

        threadpool_queue_data( threadPool, clientSessionArgs );

//        socket_buffers_destroy(&sock);

//        fprintf(stderr, "server: client disconnected, waiting for next connection\n");
    }

    close(listenFd);
    fprintf(stderr, "server: shut down\n");
    return 0;
}

void printToStdout(void *extraData, sized_ptr_t data)
{
    write( STDOUT_FILENO, data.ptr, data.ptrSize );
}

void print_usage(void)
{
    pt_print_stderr( PT_STATSTR("\nUsage: eagle_sql_server (Options) [/path/to/thedatabase.db]\n" 
                                "   SQL Server for EagleDB\n"
                                "\n"
                                "Runs the EagleSQL server on the local system, binding to port 1776\n"
                                "\n"
                                "    Options:\n"
                                "\n"
                                "       -t [numThreads]           -  Use this many worker threads. Default 8\n"
                                "       -q                        -  Quiet. Don't print number of rows returned, deleted, updated, etc\n"
                                "       --nosave                  -  Do not save any changes back to disk, unless SAVE command is explicitly issued\n"
                                "\n"
                                "       [dbfile]                  -  Path to your Eagle database file, or a new file to create one.\n"
                                "                                      If none is provided, nothing will be saved unless the SAVE AS command is used.\n"
                                "\n"
                                " Example:  eagle_sql_server -q /var/data/myDatabase.db\n"
                    )
    );
}

int main(int argc, char **argv)
{
    const char *dbFilename = NULL;
    size_t loadFileSize = 0;
    char *loadFileContents = NULL;
    struct stat st;
    int fd;
    int fdLoad = -1;
    char *fileBuf = NULL;
    sized_ptr_t fileContents;
    EagleDB *db = NULL;

    int i;

    bool noSaveFlag = false;

    bool isQuiet = false;

/*    void * firstAlloc = je_malloc(1024 * 1024 * 100);

    je_free(firstAlloc);
*/
    #ifdef __linux__

    // Somewhere in Linux 7.1 to 7.2 range, the behaviour of usleeping seems to have changed.
    //   This is __required__ so that we do not have an 8ms minimum response time.
    //   Do not allow the kernel to round up our sleeps more than 100us
    if ( prctl(PR_SET_TIMERSLACK, 100UL, 0, 0, 0) != 0 )
    {
        fprintf(stderr, "Failed to set timerslack.");
        return 1;
    }
    #endif

    // parse args
    for (i = 1; i < argc; i++)
    {
        if (strcmp(argv[i], "--nosave") == 0 )
        {
            noSaveFlag = true;
        }
        else if ( strcmp(argv[i], "-q") == 0 )
        {
            isQuiet = true;
        }
        else if ( strncmp(argv[i], "-t", 2) == 0 )
        {
            char *numPtr;
            uint64_t numThreads;

            if ( likely( argv[i][2] == '\0' ) )
            {
                if ( likely(argc > i + 1 ) )
                {
                    numPtr = argv[i + 1 ];
                    i += 1;
                }
                else
                    goto _missing_thread_num_error;
            }
            else if ( argv[i][2] != '\0' )
            {
                numPtr = & argv[i][2];
            }
            else
            {
                _missing_thread_num_error:
                fprintf(stderr, "Argument Error: -t requires a number of threads, like -t 8\n");
                print_usage();
                return 1;
            }

            char *endPtr;

            numThreads = (uint32_t) strtoul(numPtr, &endPtr, 10 );

            if ( endPtr == numPtr || *endPtr != '\0' || numThreads == 0 )
            {
                fprintf(stderr, "Argument Error: Invalid number of threads. Just use an integer. Don't be complicated.\n");
                print_usage();
                return 1;
            }

            NUM_SERVING_THREADS = numThreads;
            continue;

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

    PRINT_NUM_ROWS_RETURNED = ! isQuiet;

    // Load database if provided, otherwise run without a data store
    if ( unlikely(dbFilename == NULL) )
    {
        pt_print_stderr( PT_STATSTR("WARNING: Starting EagleDB with no on-disk data store... use SAVE AS command to set one!\n") );

        db = sqlmode_create_db();  // TODO: just go direct to eagledb, no more need for indirection
        LOADED_DB_FILENAME = NULL;
    }
    else
    {
        // Load the database from disk, and store it as our mapped storage

        size_t nameLen = strlen(dbFilename);
        LOADED_DB_FILENAME = je_malloc(nameLen + 1);
        memcpy(LOADED_DB_FILENAME, dbFilename, nameLen + 1);

        if (stat(dbFilename, &st) == 0 && st.st_size > 0)
        {
            // Existing non-empty file -- load it
            fd = open(dbFilename, O_RDONLY);

            if (fd < 0)
            {
                pt_print_stderr( PT_STATSTR("Cannot open database file at \""), PT_CSTR(dbFilename), PT_STATSTR("\" !\n") );

                je_free(LOADED_DB_FILENAME);
                LOADED_DB_FILENAME = NULL;
                return 1;
            }

            int64_t now;

            get_time_ms( now );
            pt_print_stdout( PT_STATSTR("["), PT_INT64(now), PT_STATSTR("]  Loading database \""), PT_CSTR(LOADED_DB_FILENAME), PT_STATSTR("\"  ...\n") );


            fileBuf = je_malloc((size_t)st.st_size);

            ssize_t numBytesRead;

            if ( (numBytesRead = read(fd, fileBuf, (size_t)st.st_size)) != st.st_size)
            {
                close(fd);
                je_free(fileBuf);
                pt_print_stderr( PT_STATSTR("Failed to read entire database file!\n") );
                printf("Expected %ld bytes but got %ld bytes. Errno is %d\n", st.st_size, numBytesRead, errno );
                je_free(LOADED_DB_FILENAME);
                LOADED_DB_FILENAME = NULL; // Keep this NULL so if add a crash handler we don't bust up an existing db
                return 1;
            }

            close(fd);

            fileContents = sized_ptr_t_create(fileBuf, (size_t)st.st_size);
            db = eagle_database_store_load(fileContents);

            get_time_ms( now );
            pt_print_stdout( PT_STATSTR("["), PT_INT64(now), PT_STATSTR("]  Done loading database.\n") );

            je_free(fileBuf);
            fileBuf = NULL;

            if (db == NULL)
            {
                pt_print_stderr( PT_STATSTR("Failed to successfully process loaded database\n") );
                je_free(LOADED_DB_FILENAME);
                LOADED_DB_FILENAME = NULL;
                return 1;
            }
        }
        else
        {
            // Empty file or no file at path, Creating a new database at that path
            {
                int touchFd = open(dbFilename, O_CREAT | O_WRONLY | O_TRUNC, 0644);
                if (touchFd >= 0)
                {
                    close(touchFd);
                }
            }

            db = sqlmode_create_db();
        }
    }

    signal(SIGINT, handle_signal_interrupt);

    char *bigBuffer = alloca(1024 * 1024);
    //char *origBigBuffer = bigBuffer;

    eagledb_reaper_launch(db);
    int64_t now;

    eagledb_global_set_drain_handler ( eaglesql_drain_writers );

    #define _PT_TIMESTAMP PT_STATSTR("["), PT_INT64(now)

    get_time_ms( now );
    pt_print_stderr( _PT_TIMESTAMP, PT_STATSTR("] Starting with pool of "), PT_UINT64( (uint64_t) NUM_SERVING_THREADS ) , PT_STATSTR(" threads...\n\n") );

    loop_accept_connections(db, bigBuffer);

    if (noSaveFlag == false && LOADED_DB_FILENAME != NULL && DID_ANY_WRITES)
    {

        get_time_ms( now );
        pt_print_stdout( _PT_TIMESTAMP, PT_STATSTR("]  Saving database to: \""), PT_CSTR(LOADED_DB_FILENAME), PT_STATSTR("\"  ...\n") );
        eagle_database_store_save( db, LOADED_DB_FILENAME );
        get_time_ms( now );
        pt_print_stdout( _PT_TIMESTAMP, PT_STATSTR("]  Done!\n") ) ;
        je_free(LOADED_DB_FILENAME);
    }
    else
    {
        if (noSaveFlag )
        pt_print_stdout( PT_STATSTR("\n\nNot saving database...\n"));
    }


    eagledb_destroy(db);

    //je_free(origBigBuffer);

    return 0;
}

/* vim: set ts=4 st=4 sw=4 expandtab : */
