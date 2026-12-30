/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleServer_Client.c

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

    EagleServer_Client - EagleSQL Client for the EagleSQL server.

        This is a "dumb client" in the sense that it doesn't know about SQL... it just knows how to connect to an EagleSQL Server and exchange information.

            It can send and execute a script, print the results, or run an interactive shell.

            Run with "rlwrap" command for history support.

**********************************************************************************/

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <netdb.h>
#include <unistd.h>
#include <stdatomic.h>
#include <signal.h>

#include "EaglePrint.h"

#include "EagleServer_common.h"

#include "eagle_opt.h"

#include "jemalloc_or_slow.h"

volatile sig_atomic_t GOT_INTERRUPT = 0;

#define CLIENT_SERVER_HOST          "127.0.0.1"
#define CLIENT_SERVER_PORT          1776
#define CLIENT_SERVER_PORT_STR      "1776"


#define CLIENT_IO_CHUNK_SIZE             (8192)
#define CLIENT_INTERACTIVE_IDLE_MS  50

// TODO: We need to work on this prompt... it's a little intrustive, it should go into "..." line prefix for a newline
static const char *CLIENT_PROMPT = "eagle> ";

///////// socket options
static bool socket_set_nonblocking(int socketFd)
{
    int flags;

    flags = fcntl(socketFd, F_GETFL, 0);

    if (flags < 0)
        return false;

    if (fcntl(socketFd, F_SETFL, flags | O_NONBLOCK) < 0)
        return false;

    return true;
}

static bool socket_set_tcp_nodelay(int socketFd)
{
    int enabled;

    enabled = 1;
    if (setsockopt(socketFd, IPPROTO_TCP, TCP_NODELAY, &enabled, sizeof(enabled)) != 0)
    {
        perror("setting TCP NODELAY on socket");
        return false;
    }
    return true;
}


/////////// write functions
static int write_and_flush_str(int fd, const char *buffer, size_t length)
{
    size_t remaining;
    ssize_t written;
    struct pollfd pollFd;
    int ready;

    remaining = length;
    while (remaining > 0)
    {
        written = write(fd, buffer, remaining);
        if (written < 0)
        {
            if (errno == EINTR)
                continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK)
            {
                // Can't use nonblock safely on stdin with modern terminals
                pollFd.fd = fd;
                pollFd.events = POLLOUT;
                pollFd.revents = 0;
                ready = poll(&pollFd, 1, -1);
                if (ready < 0)
                {
                    if (errno == EINTR)
                        continue;
                    perror("poll");
                    return -1;
                }
                continue;
            }
            perror("write");
            return -1;
        }
        if (written == 0)
        {
            fprintf(stderr, "write: connection closed early\n");
            return -1;
        }
        buffer += (size_t)written;
        remaining -= (size_t)written;
    }
    return 0;
}


static int write_and_flush_to_socket(int fd, const char *dataStr, size_t dataLen,
        bool *outIsPeerClosed)
{
    struct pollfd pollFd;
    char chunk[CLIENT_IO_CHUNK_SIZE];
    int ready;

    size_t sizeRemaining;

    sizeRemaining = dataLen;

    while (sizeRemaining > 0)
    {
        ssize_t numBytesWrote;

        numBytesWrote = write(fd, dataStr, sizeRemaining);
        if (numBytesWrote < 0)
        {
            if (errno == EINTR)
                continue;
            if (errno != EAGAIN && errno != EWOULDBLOCK)
            {
                perror("write");
                return -1;
            }
        }
        else if (numBytesWrote == 0)
        {
            fprintf(stderr, "write: connection closed early\n");
            return -1;
        }
        else
        {
            dataStr += numBytesWrote;
            sizeRemaining -= numBytesWrote;
            continue;
        }

        pollFd.fd = fd;
        pollFd.events = POLLOUT | POLLIN;
        pollFd.revents = 0;
        ready = poll(&pollFd, 1, -1);
        if (ready < 0)
        {
            if (errno == EINTR)
                continue;
            perror("poll");
            return -1;
        }
        if (pollFd.revents & (POLLERR | POLLNVAL))
        {
            fprintf(stderr, "socket error while talking to server\n");
            return -1;
        }
        if (pollFd.revents & POLLIN)
        {
            ssize_t numBytesRead;

            numBytesRead = read(fd, chunk, sizeof(chunk));
            if (numBytesRead < 0)
            {
                if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
                    continue;
                perror("read");
                return -1;
            }
            if (numBytesRead == 0)
            {
                *outIsPeerClosed = true;
                return 1;
            }
            if (write_and_flush_str(STDOUT_FILENO, chunk, numBytesRead) != 0)
                return -1;
        }
    }
    return 0;
}

static int drain_read_buffer_to_stdout(int fd, bool *outIsPeerClosed)
{
    static char chunkBuffer[CLIENT_IO_CHUNK_SIZE];

    ssize_t numBytesRead;

    *outIsPeerClosed = false;

    for (;;)
    {
        numBytesRead = read(fd, chunkBuffer, sizeof(chunkBuffer));
        if (numBytesRead < 0)
        {
            if (errno == EINTR)
                continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) // No retries on AGAIN, we are closed
                return 0;
            perror("draining read socket");
            return -1;
        }
        if (numBytesRead == 0)
        {
            *outIsPeerClosed = 1;
            return 0;
        }
        if (write_and_flush_str(STDOUT_FILENO, chunkBuffer, (size_t)numBytesRead) != 0)
            return -1;
    }
}

static inline void printPrompt(void) // need to work on the prompt
{
    fputs(CLIENT_PROMPT, stderr);
    fflush(stderr);
}

// Interactive session, line-by-line until control+d or quit;

static int run_session_interactive(int socketFd)
{
    char *inputBuffer;

    size_t inputBufferMaxSize;
    size_t inputBufferSize;

    struct pollfd pollFds[2];
    size_t lineStart;
    int status;

    inputBufferMaxSize = CLIENT_IO_CHUNK_SIZE * 2;
    inputBuffer = je_malloc( sizeof(char*) * inputBufferMaxSize );
    inputBufferSize = 0;
    status = 0;

    bool isStdinClosed = false;
    bool isPeerClosed = false;
    bool isPromptVisible = false;

    socket_set_nonblocking(socketFd);

    #ifndef USE_UNIX_SOCKET
    socket_set_tcp_nodelay(socketFd);
    #endif

    printPrompt();
    isPromptVisible = true;

    pollFds[0].fd = socketFd;
    do
    {
        pollFds[0].events = POLLIN;
        pollFds[0].revents = 0;

        if (unlikely( isStdinClosed) )
        {
            pollFds[1].fd = -1;
            pollFds[1].events = 0;
        }
        else
        {
            pollFds[1].fd = STDIN_FILENO;
            pollFds[1].events = POLLIN;
        }
        pollFds[1].revents = 0;


        int pollResult;

        pollResult = poll(pollFds, 2, isStdinClosed ? -1 : CLIENT_INTERACTIVE_IDLE_MS);

        if ( unlikely(pollResult < 0) )
        {
            if (errno == EINTR)
                continue;
            perror("polling socket or stdin for data");
            status = 1;
            break;
        }

        if (pollResult == 0)
        {
            // results have settled, show that da*n (darn) prompt again
            if ( !isStdinClosed )
            {
                if ( unlikely( isPromptVisible == false ) )
                {
                    printPrompt();
                    isPromptVisible = true;
                }
            }
            continue;
        }

        if (pollFds[0].revents & (POLLERR | POLLNVAL))
        {
            fprintf(stderr, "socket error while talking to server\n");
            status = 1;
            break;
        }

        if (pollFds[0].revents & (POLLIN | POLLHUP))
        {
            // Peer finished sending. Recieve until we have it all.

            if ( unlikely( isPromptVisible ) )
            {
                fputc('\n', stderr);
                isPromptVisible = false;
            }


            if (drain_read_buffer_to_stdout(socketFd, &isPeerClosed) != 0)
            {
                status = 1;
                break;
            }
        }

        if (isStdinClosed)
            continue;

        if (pollFds[1].revents & (POLLERR | POLLNVAL))
        {
            fprintf(stderr, "stdin is in error\n");
            status = 1;
            break;
        }

        if (!(pollFds[1].revents & (POLLIN | POLLHUP)))
            continue;


        if ( unlikely( inputBufferSize + CLIENT_IO_CHUNK_SIZE >= inputBufferMaxSize ) )
        {
            inputBufferMaxSize <<= 1;
            inputBuffer = je_realloc(inputBuffer, sizeof(char*) * inputBufferMaxSize );
        }

        ssize_t numBytesRead;

        numBytesRead = read(STDIN_FILENO, & inputBuffer[inputBufferSize ], CLIENT_IO_CHUNK_SIZE);
        if ( unlikely(numBytesRead < 0) )
        {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
                continue;
            perror("read from stdin during interactive");
            status = 1;
            break;
        }

        if (numBytesRead == 0)
        {
            isStdinClosed = true;
            if ( likely(inputBufferSize > 0) )
            {
                if (write_and_flush_to_socket(socketFd, inputBuffer, inputBufferSize,
                        &isPeerClosed) != 0)
                {
                    status = 1;
                    break;
                }
                inputBufferSize = 0;
            }
            if ( unlikely(shutdown(socketFd, SHUT_WR) != 0) )
                perror("shutdown on socket");
            continue;
        }

        inputBufferSize += numBytesRead;

        // Send all lines we have 1 line at a time
        lineStart = 0;
        for (size_t i = 0; i < inputBufferSize; i++)
        {
            if (inputBuffer[i] != '\n')
                continue;

            isPromptVisible = false;
            if (write_and_flush_to_socket(socketFd, & inputBuffer[lineStart],
                    (i + 1) - lineStart, &isPeerClosed) != 0)
            {
                status = -1;
                break;
            }
            lineStart = i + 1;
        }
        if (status != 0 || isPeerClosed)
            break;

        if (lineStart > 0)
        {
            // If we finished sending and still have a current line, move the remainder of current line to the start of the inputBuffer array
            inputBufferSize -= lineStart;
            if (inputBufferSize > 0)
                memmove(inputBuffer, inputBuffer + lineStart, inputBufferSize);
        }

    } while ( ! isPeerClosed );

    je_free(inputBuffer);

    return status;
}

static int run_session_batch(int socketFd, const char *sendData, size_t dataLen)
{
    size_t numBytesSent = 0;
    bool isPeerClosed = false;
    struct pollfd pollFd;

    int isWriteClosed = 0;




    socket_set_nonblocking(socketFd);

    #ifndef USE_UNIX_SOCKET
    socket_set_tcp_nodelay(socketFd);
    #endif

    pollFd.fd = socketFd;

//    static const int EVENTS_WRITE_OPEN = POLLIN | POLLOUT;
//    static const int EVENTS_WRITE_CLOSED = POLLIN;

    static const int EVENTS_POLL[2] = { POLLIN | POLLOUT , POLLIN };

    while ( !isPeerClosed )
    {

        pollFd.events = EVENTS_POLL[ isWriteClosed ];
        pollFd.revents = 0;

        int pollResult;

        pollResult = poll(&pollFd, 1, -1);
        if (pollResult < 0)
        {
            if (errno == EINTR || errno == EAGAIN)
                continue;
            perror("Error polling socket");
            return 1;
        }

        if (pollFd.revents & (POLLERR | POLLNVAL))
        {
            fprintf(stderr, "socket error while talking to server\n");
            return 1;
        }

        if (pollFd.revents & (POLLIN | POLLHUP))
        {
            // Line is closed, drain what we can and exit
            if (drain_read_buffer_to_stdout(socketFd, &isPeerClosed) != 0)
                return 1;
        }

        if (!isWriteClosed && (pollFd.revents & POLLOUT))
        {
            // We are ready to write
            ssize_t numBytesWritten;

            numBytesWritten = write(socketFd, & sendData[ numBytesSent ], dataLen - numBytesSent);
            if (numBytesWritten < 0)
            {
                if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)
                {
                    perror("error writing to socket");
                    return 1;
                }
            }
            else if (numBytesWritten == 0)
            {
                fprintf(stderr, "write: connection closed early\n");
                return 1;
            }
            else
            {
                numBytesSent += numBytesWritten;
                if (numBytesSent >= dataLen)
                {
                    if (shutdown(socketFd, SHUT_WR) != 0)
                    {
                        perror("Shutdown on socket after write");
                    }
                    isWriteClosed = true;
                }
            }
        }
    }

    return 0;
}

static char *read_stdin_contents(size_t *outLength)
{
    char *stdinContents;
    size_t stdinContentsLen = 0;
    size_t stdinContentsMaxSize;

    stdinContentsMaxSize = CLIENT_IO_CHUNK_SIZE * 2.2;

    stdinContents = je_malloc( sizeof(char*) * stdinContentsMaxSize );


    while ( 1 )
    {
        if ( stdinContentsLen + CLIENT_IO_CHUNK_SIZE >= stdinContentsMaxSize )
        {
            stdinContentsMaxSize *= 2;
            stdinContents = je_realloc(stdinContents, sizeof(char*) * stdinContentsMaxSize );
        }

        size_t numBytesRead;

        _read_again:

        numBytesRead = read(STDIN_FILENO, & stdinContents[ stdinContentsLen ], CLIENT_IO_CHUNK_SIZE );

        if ( unlikely(numBytesRead < 0 ))
        {
            if ( errno == EINTR || errno == EAGAIN )
            {
                usleep(10);
                goto _read_again;; // try again
            }
        }

        if ( numBytesRead == 0 )
        {
            // That's all, folks!
            break;
        }

        stdinContentsLen += numBytesRead;

    }

    *outLength = stdinContentsLen;

    return stdinContents;

}


static char *read_file_contents(const char *path, size_t *outLength)
{
    char *fileContents = NULL;

    FILE *fileObj;
    struct stat stInfo;


    if( unlikely(stat(path, &stInfo) != 0) )
    {
        fprintf(stderr, "Failed to load payload: No such file: \"%s\"\n", path);

        goto _err_free;
    }


    fileContents = je_malloc( stInfo.st_size + 1 ); // null terminator

    fileObj = fopen(path, "rb");
    if (fileObj == NULL)
    {
        fprintf(stderr, "Failed to open file at \"%s\"", path);

        goto _err_free;
    }

    size_t numBytesRead;

    numBytesRead = fread(fileContents, 1, (size_t)stInfo.st_size, fileObj);
    if (numBytesRead != (size_t)stInfo.st_size)
    {
        if (ferror(fileObj))
        {
            fprintf(stderr, "Error on read.\n");
        }
        else
        {
            fprintf(stderr, "Failed to read entire file.\n");
        }

        fclose(fileObj);

        goto _err_free;
    }

    fclose(fileObj);

    fileContents[numBytesRead] = '\0';

    *outLength = numBytesRead;

    return fileContents;

    _err_free:

    je_free(fileContents);
    *outLength = 0;
    return NULL;

}

static int connect_to_server_get_fd(char *connectToHost)
{
    int fd;

    #ifndef USE_UNIX_SOCKET
      fd = socket(AF_INET, SOCK_STREAM, 0);
    #else
    #endif

    if (fd < 0)
    {
        fprintf(stderr, "Failed to create socket object\n");
        return -1;
    }

    #ifndef USE_UNIX_SOCKET

        struct addrinfo hints = {0};
        struct addrinfo *addrInfos, *possibleResolvedAddr;

        hints.ai_socktype = SOCK_STREAM;
        hints.ai_family   = AF_UNSPEC;

        if ( getaddrinfo( connectToHost, CLIENT_SERVER_PORT_STR, &hints, &addrInfos) != 0 )
        {
            perror("getaddrinfo");
            fprintf(stderr, "Failed to call getaddrinfo on %s:%d\n", connectToHost, CLIENT_SERVER_PORT );
            return -1;
        }

        bool connectSuccess = false;

        for ( possibleResolvedAddr = addrInfos; possibleResolvedAddr != NULL; possibleResolvedAddr = possibleResolvedAddr->ai_next )
        {
            fd = socket( possibleResolvedAddr->ai_family, possibleResolvedAddr->ai_socktype, possibleResolvedAddr->ai_protocol);

            if ( likely(fd >= 0 ) )
            {
                if ( likely(connect( fd, possibleResolvedAddr->ai_addr, possibleResolvedAddr->ai_addrlen) ) == 0 )
                {
                    connectSuccess = true;
                    break;
                }
            }

        }

        freeaddrinfo( addrInfos );

        if ( unlikely( ! connectSuccess ) )
        {
            fprintf(stderr, "Failed to connect to foreign host at %s:%d\n", connectToHost, CLIENT_SERVER_PORT );
            return -1;
        }


/*
        if (inet_pton(AF_INET, connectToHost, &addr.sin_addr) != 1)
        {
            fprintf(stderr, "failed to process host network address \"%s\"\n", connectToHost);
            close(fd);
            return -1;
        }
*/
    #else
        fd = socket(AF_UNIX, SOCK_STREAM, 0);
        struct sockaddr_un addr;
        memset(&addr, 0x0, sizeof(addr));

        addr.sun_family = AF_UNIX;
        strcpy(addr.sun_path, "/tmp/eagle.sock");

        if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0)
        {
            perror("connect to foreign host");
            close(fd);
            return -1;
        }
    #endif

    return fd;
}

void print_usage(void)
{
    pt_print_stderr( PT_STATSTR("\nUsage: eagle_sql_server_client (Options) (Optional: [executeThisFile.sql])\n"
                                "   SQL Client for EagleDB\n"
                                "\n"
                                "Connects to a specified EagleSQL server and runs commands interactively or submits a provided payload for execution\n"
                                "\n"
                                "    Options:\n"
                                "\n"
                                "       -h [hostname]             -  Connect to an Eagle server on this host, port 1776. Default 127.0.0.1\n"
                                "\n"
                                "       [executeThisFile.sql]     -  If a filename is provided, this file will be executed and results printed\n"
                                "                                      instead of launching an interactive shell\n"
                                "\n"
                                " Example:  eagle_sql_server_client -h eagledb01.example.com ./reports/run_inventory_report.sql\n"
                                "Run with the 'rlwrap' command like 'rlwrap eagle_sql_server_client` for history/arrow-key support.\n" // TODO: Can we get readline in here natively like it is eagle_sql_cli?
                    )
    );
}


int main(int argc, char **argv)
{
    char *loadedDataFilename = NULL;

    char *loadedData = NULL;
    size_t loadedDataSize;
    int serverFd;
    int status;

    char *connectToHost = "127.0.0.1"; // Default to localhost

    bool isInteractive;

    loadedData = NULL;
    loadedDataSize = 0;

    for ( int argNum = 1; argNum < argc; argNum++ )
    {
        if ( strcmp( argv[argNum], "-h" ) == 0 )
        {
            if ( unlikely(argNum + 1 >= argc ) )
            {
                pt_print_stderr( PT_STATSTR("Missing hostname after -h. Useage Example: -h 192.168.0.1\n") );
                return 1;
            }
            connectToHost = argv[argNum + 1 ];
            argNum += 1;
            continue;
        }
        else if ( strcmp(argv[argNum], "--help") == 0 )
        {
            print_usage();
            return 0;
        }
        else if ( strcmp(argv[argNum], "-f") == 0 )
        {
            // we don't support -f, but process it anyway incase someone is confused vs eagle_sql_cli
            if ( argNum + 1 >= argc )
            {
                pt_print_stderr( PT_STATSTR("No file provided and -f used" ) );
                print_usage();
                return 1;
            }
            if ( loadedDataFilename != NULL )
            {
                pt_print_stderr( PT_STATSTR("More than one payload file is not supported.\n") );
                print_usage();
                return 1;
            }
            loadedDataFilename = argv[argNum+1];
            argNum += 1;

            continue;
        }
        else
        {
            if ( loadedDataFilename != NULL )
            {
                pt_print_stderr( PT_STATSTR("More than one payload file is not supported.\n") );
                print_usage();
                return 1;
            }
            loadedDataFilename = argv[argNum];
        }
    }


    isInteractive = !!( loadedDataFilename == NULL && isatty(STDIN_FILENO));

    if (!isInteractive)
    {
        if ( loadedDataFilename )
        {
            loadedData = read_file_contents( loadedDataFilename, & loadedDataSize );
            if ( unlikely(! loadedData ) )
                return 1;
        }
        else
        {
            loadedData = read_stdin_contents( & loadedDataSize );
            if ( unlikely(! loadedData ) )
                return 1;
        }
    }

    serverFd = connect_to_server_get_fd(connectToHost);
    if (serverFd < 0)
    {
        je_free(loadedData);
        return 1;
    }

    if (isInteractive)
        status = run_session_interactive(serverFd);
    else
    {
        if ( likely(loadedDataSize > 0 ) )
        {
            status = run_session_batch(serverFd, loadedData, loadedDataSize);
        }
        else
        {
                pt_print_stderr( PT_STATSTR("Not sending an empty file.\n") );
                status = 1;
        }
    }

    close(serverFd);
    je_free(loadedData);
    return (status == 0) ? 0 : 1;
}
