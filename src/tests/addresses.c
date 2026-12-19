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
#include <unistd.h>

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

/* Check that a NULL client name is refused. A leak detector also checks
 * here that spd_open2 frees what it allocated first. */
static void check_no_client_name(void)
{
	SPDConnection *conn;
	char *error = NULL;

	conn = spd_open2(NULL, NULL, NULL, SPD_MODE_SINGLE, NULL, 0, &error);
	if (conn) {
		printf("FAIL: no client name: connected\n");
		spd_close(conn);
		failures++;
	} else if (!strstr(error, "Client name not specified")) {
		printf("FAIL: no client name: %s\n", error);
		failures++;
	}
	free(error);
}

/* Set SPEECHD_ADDRESS to single and SPEECHD_ADDRESSES to list (unset
 * when NULL). Check that the addresses to try are those of expected,
 * NULL-terminated, and that the addresses skipped are reported with
 * messages containing those of skipped, NULL-terminated, in order; or,
 * if expected is NULL, that they are refused with an error containing
 * refusal. */
static void check_list(const char *single, const char *list,
		       const char *const *expected,
		       const char *const *skipped, const char *refusal)
{
	SPDConnectionAddress **addresses;
	char **invalid = NULL;
	char *error = NULL;
	char *found;
	int i;

	if (single)
		setenv("SPEECHD_ADDRESS", single, 1);
	else
		unsetenv("SPEECHD_ADDRESS");
	if (list)
		setenv("SPEECHD_ADDRESSES", list, 1);
	else
		unsetenv("SPEECHD_ADDRESSES");
	addresses = spd_get_server_addresses(&invalid, &error);
	if (!addresses) {
		if (expected || !strstr(error, refusal)) {
			printf("FAIL: %s / %s: %s\n", single, list, error);
			failures++;
		}
		free(error);
	} else if (!expected) {
		printf("FAIL: %s / %s: accepted\n", single, list);
		failures++;
	} else {
		for (i = 0; addresses[i] && expected[i]; i++) {
			found = describe(addresses[i]);
			if (strcmp(found, expected[i])) {
				printf("FAIL: %s / %s: address %d is %s, not %s\n",
				       single, list, i, found, expected[i]);
				failures++;
			}
			g_free(found);
		}
		if (addresses[i] || expected[i]) {
			printf("FAIL: %s / %s: wrong number of addresses\n",
			       single, list);
			failures++;
		}
	}
	for (i = 0; invalid[i] && skipped && skipped[i]; i++) {
		if (!strstr(invalid[i], skipped[i])) {
			printf("FAIL: %s / %s: skipped '%s', expected '%s'\n",
			       single, list, invalid[i], skipped[i]);
			failures++;
		}
	}
	if (invalid[i] || (skipped && skipped[i])) {
		printf("FAIL: %s / %s: wrong number of addresses skipped\n",
		       single, list);
		failures++;
	}
	SPDConnectionAddress__free_list(addresses);
	spd_free_invalid_addresses(invalid);
	unsetenv("SPEECHD_ADDRESS");
	unsetenv("SPEECHD_ADDRESSES");
}

/* Set SPEECHD_ADDRESS to single and SPEECHD_ADDRESSES to list (unset
 * when NULL), open a connection with autospawn, and check that the
 * error contains expected: where the server was started, or why it was
 * not. */
static void check_spawn(const char *single, const char *list,
			const char *expected)
{
	SPDConnection *conn;
	char *error = NULL;

	if (single)
		setenv("SPEECHD_ADDRESS", single, 1);
	else
		unsetenv("SPEECHD_ADDRESS");
	if (list)
		setenv("SPEECHD_ADDRESSES", list, 1);
	else
		unsetenv("SPEECHD_ADDRESSES");
	conn = spd_open2("addresses", NULL, NULL, SPD_MODE_SINGLE, NULL, 1,
			 &error);
	if (conn) {
		printf("FAIL: %s / %s: connected\n", single, list);
		spd_close(conn);
		failures++;
	} else if (!strstr(error, expected)) {
		printf("FAIL: %s / %s: %s, expected '%s'\n", single, list,
		       error, expected);
		failures++;
	}
	free(error);
	unsetenv("SPEECHD_ADDRESS");
	unsetenv("SPEECHD_ADDRESSES");
}

/* Take list as SPEECHD_ADDRESSES, and print its addresses as parsed, or
 * the reasons why some are refused. */
static void print_parsed(const char *list)
{
	SPDConnectionAddress **addresses;
	char **invalid = NULL;
	char *error = NULL;
	char *text;
	int i;

	unsetenv("SPEECHD_ADDRESS");
	setenv("SPEECHD_ADDRESSES", list, 1);
	addresses = spd_get_server_addresses(&invalid, &error);
	if (invalid[0]) {
		text = g_strjoinv("; ", invalid);
		printf("%s\n", text);
		g_free(text);
	} else if (!addresses) {
		printf("%s\n", error);
	} else {
		printf("valid: ");
		for (i = 0; addresses[i]; i++) {
			text = describe(addresses[i]);
			printf("%s%s", i ? "," : "", text);
			g_free(text);
		}
		printf("\n");
	}
	free(error);
	SPDConnectionAddress__free_list(addresses);
	spd_free_invalid_addresses(invalid);
}

int main(int argc, char *argv[])
{
	/* Not MAX_UNIX_SOCKET_PATH_LENGTH, so that the checks below also
	   verify the value that configure computed */
	size_t max = sizeof(((struct sockaddr_un *)NULL)->sun_path) - 1;
	char *runtime_dir;

	/* Run by autospawn as "--spawn --communication-method METHOD
	 * --socket-path PATH" or "... --port PORT": report it and fail, so
	 * that it ends up in the connection error. */
	if (argc > 1 && !strcmp(argv[1], "--spawn")) {
		fprintf(stderr, "spawn with %s at %s",
			argc > 3 ? argv[3] : "?", argc > 5 ? argv[5] : "?");
		return 1;
	}
	/* Run by the test "address rules" as "--parse LIST" */
	if (argc == 3 && !strcmp(argv[1], "--parse")) {
		print_parsed(argv[2]);
		return 0;
	}
	setenv("SPEECHD_CMD", argv[0], 1);

	/* A per-user socket that does not exist */
	runtime_dir = g_dir_make_tmp("addresses-XXXXXX", NULL);
	if (!runtime_dir) {
		printf("FAIL: cannot create a runtime directory\n");
		return 1;
	}
	setenv("XDG_RUNTIME_DIR", runtime_dir, 1);

	check_no_client_name();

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

	check_inet_spawn("127.0.0.1", "spawn with inet_socket");
	/* Local even where it resolves to an IPv6 address first */
	check_inet_spawn("localhost", "spawn with inet_socket");
	/* Not local, as only 127.x.x.x is, and connecting to it fails at
	   once */
	check_inet_spawn("0.0.0.0", "Autospawn: Not attempted");

	{
		char *path = SPD_BUILD_SOCKET_PATH(g_get_user_runtime_dir());
		char *user = g_strdup_printf("unix_socket:%s", path);
		const char *both[] = { user, "unix_socket:/run/test.sock", NULL };
		const char *single_alone[] = { "inet_socket:192.168.0.34:6560",
			NULL };
		const char *system_only[] = { "unix_socket:/run/test.sock", NULL };
		const char *user_only[] = { user, NULL };
		const char *empty[] = { "Empty element", NULL };
		const char *two_empty[] = { "Empty element", "Empty element",
			NULL };
		const char *space[] = { "Unknown", NULL };
		const char *no_path[] = {
			"Empty Unix socket path in SPEECHD_ADDRESSES", NULL };
		const char *unknown[] = { "'tcp'", NULL };

		check_list(NULL, "unix_socket,unix_socket:/run/test.sock", both,
			   NULL, NULL);
		/* SPEECHD_ADDRESSES is not read when SPEECHD_ADDRESS is set */
		check_list("inet_socket:192.168.0.34",
			   "unix_socket,unix_socket:/run/test.sock",
			   single_alone, NULL, NULL);
		check_list("unix_socket:/run/test.sock", NULL, system_only,
			   NULL, NULL);
		check_list("tcp", "unix_socket", NULL, NULL,
			   "in SPEECHD_ADDRESS: 'tcp'");
		/* The default list, unix_socket unless configured otherwise */
		if (!strcmp(spd_get_default_server_addresses(), "unix_socket"))
			check_list(NULL, NULL, user_only, NULL, NULL);
		/* An empty variable is the same as an unset one */
		check_list("", "unix_socket:/run/test.sock", system_only,
			   NULL, NULL);
		if (!strcmp(spd_get_default_server_addresses(), "unix_socket"))
			check_list("", "", user_only, NULL, NULL);
		/* Invalid elements are skipped, and reported */
		check_list(NULL, "unix_socket,,unix_socket:/run/test.sock",
			   both, empty, NULL);
		check_list(NULL, "unix_socket,", user_only, empty, NULL);
		check_list(NULL, "unix_socket, unix_socket:/run/test.sock",
			   user_only, space, NULL);
		check_list(NULL, "unix_socket,unix_socket:", user_only,
			   no_path, NULL);
		check_list(NULL, "tcp,unix_socket:/run/test.sock", system_only,
			   unknown, NULL);
		/* Only a list with no valid address is refused */
		check_list(NULL, ",", NULL, two_empty,
			   "No valid server address");
		g_free(user);
		g_free(path);
	}

	{
		char *path = SPD_BUILD_SOCKET_PATH(g_get_user_runtime_dir());
		char *at_user = g_strdup_printf("spawn with unix_socket at %s",
						path);

		/* With a list, at its first element "unix_socket" */
		check_spawn(NULL, "unix_socket:/run/test.sock,unix_socket",
			    at_user);
		/* Also when an invalid element comes before it */
		check_spawn(NULL, "tcp,unix_socket", at_user);
		/* The error then gives the reason the element was skipped */
		check_spawn(NULL, "tcp,unix_socket", "'tcp'");
		/* With SPEECHD_ADDRESS, there, and the list is not read */
		check_spawn("unix_socket:/run/test.sock", "unix_socket",
			    "spawn with unix_socket at /run/test.sock");
		/* Nowhere if the list has no element "unix_socket" */
		check_spawn(NULL, "unix_socket:/run/test.sock",
			    "Not attempted, SPEECHD_ADDRESSES has no element");
		g_free(at_user);
		g_free(path);
	}

	rmdir(runtime_dir);
	g_free(runtime_dir);
	return failures ? 1 : 0;
}
