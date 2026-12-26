/*
 * disconnect.c - Testing the loss of the connection in libspeechd
 *
 * This is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2, or (at your option)
 * any later version.
 *
 * This software is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/* A child process plays a server that queues one message, and then either
 * closes the connection, which libspeechd must report, or waits for the client
 * to close it, which libspeechd must not report. */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include "libspeechd.h"

#define SOCKET_NAME "disconnect.sock"

static int calls[2];

static void serve(int server_socket, int server_closes)
{
	FILE *client = fdopen(accept(server_socket, NULL, NULL), "r+");
	char line[256];
	int queued = 0;

	while (!(queued && server_closes)
	       && fgets(line, sizeof(line), client)) {
		if (!strncasecmp(line, "SPEAK", 5)) {
			fprintf(client, "230 OK RECEIVING DATA\r\n");
		} else if (!strcmp(line, ".\r\n")) {
			fprintf(client, "225-1\r\n225 OK MESSAGE QUEUED\r\n");
			queued = 1;
		} else if (!strncasecmp(line, "SET", 3)) {
			fprintf(client, "200 OK\r\n");
		} else {
			continue;	/* The text of the message */
		}
		fflush(client);
	}
	fclose(client);
}

static void disconnected(SPDConnection * connection)
{
	if (write(calls[1], &connection, sizeof(connection))
	    != sizeof(connection))
		exit(1);
}

/* Return the number of failures */
static int check(int server_socket, int server_closes)
{
	const char *name = server_closes ? "closed by the server" :
	    "closed by the client";
	SPDConnectionAddress address = { 0 };
	SPDConnection *conn;
	SPDConnection *lost = NULL;
	char *error = NULL;
	int failures = 0;

	if (pipe(calls) < 0) {
		perror("pipe");
		return 1;
	}
	if (fork() == 0) {
		serve(server_socket, server_closes);
		_exit(0);
	}

	address.method = SPD_METHOD_UNIX_SOCKET;
	address.unix_socket_name = SOCKET_NAME;
	conn = spd_open2("disconnect", NULL, NULL, SPD_MODE_THREADED, &address,
			 0, &error);
	if (conn == NULL) {
		printf("FAIL: %s: %s\n", name, error);
		return 1;
	}
	if (spd_set_disconnected_callback(conn, disconnected) != 0) {
		printf("FAIL: %s: callback refused\n", name);
		failures++;
	}
	if (spd_say(conn, SPD_MESSAGE, "text") != 1) {
		printf("FAIL: %s: message not queued\n", name);
		failures++;
	}

	if (server_closes) {
		if (read(calls[0], &lost, sizeof(lost)) != sizeof(lost)
		    || lost != conn || spd_fd(conn) >= 0) {
			printf("FAIL: %s: wrong call\n", name);
			failures++;
		}
		if (spd_set_disconnected_callback(conn, disconnected) != -1) {
			printf("FAIL: %s: callback accepted too late\n", name);
			failures++;
		}
	}
	spd_close(conn);

	/* There must be no other call */
	close(calls[1]);
	if (read(calls[0], &lost, sizeof(lost)) != 0) {
		printf("FAIL: %s: unexpected call\n", name);
		failures++;
	}
	close(calls[0]);
	wait(NULL);
	return failures;
}

int main(void)
{
	struct sockaddr_un name = { 0 };
	int server_socket;
	int failures;

	/* Do not wait forever if the callback is not called */
	alarm(20);

	unlink(SOCKET_NAME);
	name.sun_family = AF_UNIX;
	strcpy(name.sun_path, SOCKET_NAME);
	server_socket = socket(AF_UNIX, SOCK_STREAM, 0);
	if (bind(server_socket, (struct sockaddr *)&name, sizeof(name)) < 0
	    || listen(server_socket, 1) < 0) {
		perror(SOCKET_NAME);
		return 1;
	}

	failures = check(server_socket, 1) + check(server_socket, 0);
	unlink(SOCKET_NAME);
	return failures != 0;
}
