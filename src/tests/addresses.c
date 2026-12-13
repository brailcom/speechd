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

/* None of these tests needs a running server: autospawn is disabled,
 * and the addresses lead nowhere. */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/un.h>

#include "libspeechd.h"

static int failures = 0;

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

int main(void)
{
	size_t max = sizeof(((struct sockaddr_un *)NULL)->sun_path) - 1;

	check_path_length(max, 0);
	check_path_length(max + 1, 1);
	check_path_length(4 * max, 1);

	return failures ? 1 : 0;
}
