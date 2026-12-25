/*
 * addresses.c - Testing the checks of server addresses in libspeechd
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

/* None of these tests needs a running server: the addresses lead
 * nowhere, and autospawn is disabled or runs this program itself,
 * which then plays the server (see main). */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/un.h>

#include <glib.h>

#include "libspeechd.h"

static int failures = 0;

/* Describes address in the syntax of SPEECHD_ADDRESS, with every
 * parameter given. */
static char *describe(const SPDConnectionAddress *address)
{
	if (address->method == SPD_METHOD_UNIX_SOCKET)
		return g_strdup_printf("unix_socket:%s",
				       address->unix_socket_name);
	return g_strdup_printf("inet_socket:%s:%d", address->inet_socket_host,
			       address->inet_socket_port);
}

/* Connect to a Unix socket of the given path length, and check whether
 * the connection is refused because the path is too long. */
static void check_path_length(size_t length, int too_long)
{
	SPDConnectionAddress address = { 0 };
	SPDConnection *conn;
	char *error = NULL;
	char *path = malloc(length + 1);
	int refused;

	memset(path, 'x', length);
	path[0] = '/';
	path[length] = '\0';
	address.method = SPD_METHOD_UNIX_SOCKET;
	address.unix_socket_name = path;

	conn = spd_open2("addresses", NULL, NULL, SPD_MODE_SINGLE, &address,
			 0, &error);
	if (conn) {
		printf("FAIL: path of %zu bytes: connected\n", length);
		spd_close(conn);
		failures++;
	} else {
		refused = strstr(error, "Unix socket path longer than") != NULL;
		if (refused != too_long) {
			printf("FAIL: path of %zu bytes: %s\n", length, error);
			failures++;
		}
		free(error);
	}
	free(path);
}

/* Open a connection to address, given to spd_open2, and check that it
 * is refused with an error containing refusal. */
static void check_given_refused(const SPDConnectionAddress *address,
				const char *refusal)
{
	SPDConnection *conn;
	char *error = NULL;

	conn = spd_open2("addresses", NULL, NULL, SPD_MODE_SINGLE, address,
			 0, &error);
	if (conn) {
		printf("FAIL: given address: connected, expected '%s'\n",
		       refusal);
		spd_close(conn);
		failures++;
	} else if (!strstr(error, refusal)) {
		printf("FAIL: given address: %s, expected '%s'\n", error,
		       refusal);
		failures++;
	}
	free(error);
}

/* Parse value as SPEECHD_ADDRESS. Returns the address, or NULL after
 * reporting a failure if it is refused. */
static SPDConnectionAddress *parse(const char *value)
{
	SPDConnectionAddress *address;
	char *error = NULL;

	setenv("SPEECHD_ADDRESS", value, 1);
	address = spd_get_default_address(&error);
	if (!address) {
		printf("FAIL: SPEECHD_ADDRESS=%s: %s\n", value, error);
		failures++;
	}
	free(error);
	return address;
}

/* Check that value is read as the Unix socket path, or as the default
 * Unix socket if path is NULL. */
static void check_unix(const char *value, const char *path)
{
	SPDConnectionAddress *address = parse(value);
	char *expected = path ? g_strdup(path)
	    : SPD_BUILD_SOCKET_PATH(g_get_user_runtime_dir());

	if (address && (address->method != SPD_METHOD_UNIX_SOCKET
			|| strcmp(address->unix_socket_name, expected))) {
		printf("FAIL: SPEECHD_ADDRESS=%s: not read as unix_socket:%s\n",
		       value, expected);
		failures++;
	}
	g_free(expected);
	SPDConnectionAddress__free(address);
}

/* Check that value is read as the Inet socket at host and port. */
static void check_inet(const char *value, const char *host, int port)
{
	SPDConnectionAddress *address = parse(value);

	if (address && (address->method != SPD_METHOD_INET_SOCKET
			|| strcmp(address->inet_socket_host, host)
			|| address->inet_socket_port != port)) {
		printf("FAIL: SPEECHD_ADDRESS=%s: not read as inet_socket:%s:%d\n",
		       value, host, port);
		failures++;
	}
	SPDConnectionAddress__free(address);
}

/* Check that value is refused with an error containing refusal. */
static void check_refused(const char *value, const char *refusal)
{
	SPDConnectionAddress *address;
	char *error = NULL;

	setenv("SPEECHD_ADDRESS", value, 1);
	address = spd_get_default_address(&error);
	if (address) {
		printf("FAIL: SPEECHD_ADDRESS=%s: accepted\n", value);
		failures++;
	} else if (!strstr(error, refusal)) {
		printf("FAIL: SPEECHD_ADDRESS=%s: %s, expected '%s'\n", value,
		       error, refusal);
		failures++;
	}
	SPDConnectionAddress__free(address);
	free(error);
}

/* Open a connection with autospawn to a port of host where no server
 * listens, and check that the error contains expected: that the server
 * was started, or why it was not. */
static void check_inet_spawn(char *host, const char *expected)
{
	SPDConnectionAddress address = { 0 };
	SPDConnection *conn;
	char *error = NULL;

	address.method = SPD_METHOD_INET_SOCKET;
	address.inet_socket_host = host;
	address.inet_socket_port = 1;
	conn = spd_open2("addresses", NULL, NULL, SPD_MODE_SINGLE, &address,
			 1, &error);
	if (conn) {
		printf("FAIL: spawn on %s: connected\n", host);
		spd_close(conn);
		failures++;
	} else if (!strstr(error, expected)) {
		printf("FAIL: spawn on %s: %s, expected '%s'\n", host, error,
		       expected);
		failures++;
	}
	free(error);
}

/* Take address as SPEECHD_ADDRESS, and print it as parsed, or the reason
 * why it is refused. The address "(unset)" stands for no variable. */
static void print_parsed(const char *address)
{
	SPDConnectionAddress *parsed;
	char *error = NULL;
	char *description;

	if (!strcmp(address, "(unset)"))
		unsetenv("SPEECHD_ADDRESS");
	else
		setenv("SPEECHD_ADDRESS", address, 1);
	parsed = spd_get_default_address(&error);
	if (parsed) {
		description = describe(parsed);
		printf("valid: %s\n", description);
		g_free(description);
	} else {
		printf("%s\n", error);
	}
	free(error);
	SPDConnectionAddress__free(parsed);
}

int main(int argc, char *argv[])
{
	/* Not MAX_UNIX_SOCKET_PATH_LENGTH, so that the checks below also
	   verify the value that configure computed */
	size_t max = sizeof(((struct sockaddr_un *)NULL)->sun_path) - 1;

	/* Run by autospawn as "--spawn --communication-method METHOD ...":
	 * report it and fail, so that it ends up in the connection
	 * error. */
	if (argc > 1 && !strcmp(argv[1], "--spawn")) {
		fprintf(stderr, "spawn with %s", argc > 3 ? argv[3] : "?");
		return 1;
	}
	/* Run by the test "address rules" as "--parse ADDRESS" */
	if (argc == 3 && !strcmp(argv[1], "--parse")) {
		print_parsed(argv[2]);
		return 0;
	}
	setenv("SPEECHD_CMD", argv[0], 1);

	check_path_length(max, 0);
	check_path_length(max + 1, 1);
	check_path_length(4 * max, 1);

	{
		SPDConnectionAddress address = { 0 };

		address.method = SPD_METHOD_UNIX_SOCKET;
		address.unix_socket_name = "";
		check_given_refused(&address, "No Unix socket path: ''");
		address.unix_socket_name = NULL;
		check_given_refused(&address, "No Unix socket path: NULL");
		address.method = SPD_METHOD_INET_SOCKET;
		address.inet_socket_host = "127.0.0.1";
		address.inet_socket_port = 0;
		check_given_refused(&address, "between 1 and 65535");
		address.inet_socket_port = 65536;
		check_given_refused(&address, "between 1 and 65535");
	}

	check_unix("", NULL);
	check_unix("unix_socket", NULL);
	check_unix("unix_socket:/tmp/test.sock", "/tmp/test.sock");
	check_unix("unix_socket:/tmp/a:b.sock", "/tmp/a:b.sock");
	check_unix("unix_socket:test.sock", "test.sock");
	check_refused("unix_socket:", "Empty Unix socket path");

	check_inet("inet_socket", "127.0.0.1", SPEECHD_DEFAULT_PORT);
	check_inet("inet_socket:192.168.0.34", "192.168.0.34",
		   SPEECHD_DEFAULT_PORT);
	check_inet("inet_socket:192.168.0.34:1", "192.168.0.34", 1);
	check_inet("inet_socket:192.168.0.34:65535", "192.168.0.34", 65535);
	check_refused("inet_socket:127.0.0.1:", "between 1 and 65535");
	check_refused("inet_socket:127.0.0.1:0", "between 1 and 65535");
	check_refused("inet_socket:127.0.0.1:06560", "between 1 and 65535");
	check_refused("inet_socket:127.0.0.1:65536", "between 1 and 65535");
	check_refused("inet_socket:127.0.0.1:656O", "between 1 and 65535");
	check_refused("inet_socket:127.0.0.1:+80", "between 1 and 65535");
	check_refused("inet_socket:127.0.0.1:6560:x", "Too many ':'");

	check_refused("tcp", "in SPEECHD_ADDRESS: 'tcp'");

	{
		/* Paths of max + 1 and max bytes, the slash included */
		char *value = g_strnfill(max, 'x');
		char *too_long = g_strdup_printf("unix_socket:/%s", value);
		char *longest = g_strdup_printf("unix_socket:/%s", value + 1);

		check_refused(too_long, "Unix socket path longer than");
		check_refused(too_long, "in SPEECHD_ADDRESS: 'unix_socket:/xxx");
		check_unix(longest, longest + strlen("unix_socket:"));
		g_free(longest);
		g_free(too_long);
		g_free(value);
	}

	check_inet_spawn("127.0.0.1", "spawn with inet_socket");
	/* Local even where it resolves to an IPv6 address first */
	check_inet_spawn("localhost", "spawn with inet_socket");
	/* Not local, as only 127.x.x.x is, and connecting to it fails at
	   once */
	check_inet_spawn("0.0.0.0", "Autospawn: Not attempted");

	return failures ? 1 : 0;
}
