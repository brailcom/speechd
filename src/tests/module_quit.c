/*
 * module_quit.c - Testing QUIT received by a module while it synthesizes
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

/* This program is a module without synthesizer: it plays the server too,
 * by writing the requests to a pipe which it then reads as its input. */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "spd_module_main.h"

static const char requests[] = "SPEAK\nHello\n.\nQUIT\n";

static int speaking;
static int stops;
static int closes;
static int failures;

static void check(int ok, const char *what)
{
	if (!ok) {
		fprintf(stderr, "FAIL: %s\n", what);
		failures++;
	}
}

void module_speak_sync(const char *data, size_t bytes, SPDMessageType msgtype)
{
	static short samples[100];
	AudioTrack track = {
		.bits = 16,
		.num_channels = 1,
		.sample_rate = 8000,
		.num_samples = 100,
		.samples = samples,
	};

	speaking = 1;
	module_speak_ok();
	module_report_event_begin();
	/* This reads QUIT, as it processes the pending requests */
	module_tts_output_server(&track, SPD_AUDIO_LE);
	check(stops > 0, "not asked to stop by QUIT while speaking");
	module_report_event_stop();
	speaking = 0;
}

int module_stop(void)
{
	stops++;
	return 0;
}

int module_close(void)
{
	check(!speaking, "module_close called during module_speak_sync");
	closes++;
	return 0;
}

/* The rest of what a module has to provide, not used here */

int module_config(const char *configfile)
{
	return 0;
}

int module_init(char **msg)
{
	return 0;
}

SPDVoice **module_list_voices(void)
{
	return NULL;
}

size_t module_pause(void)
{
	return 0;
}

int module_loop(void)
{
	return 0;
}

int module_set(const char *var, const char *val)
{
	return 0;
}

int module_audio_set(const char *var, const char *val)
{
	return 0;
}

int module_audio_init(char **status_info)
{
	return 0;
}

int module_loglevel_set(const char *var, const char *val)
{
	return 0;
}

int module_debug(int enable, const char *file)
{
	return 0;
}

int main(void)
{
	int fds[2];

	if (pipe(fds) != 0
	    || write(fds[1], requests, strlen(requests)) != strlen(requests)
	    || dup2(fds[0], STDIN_FILENO) < 0
	    || !freopen("/dev/null", "w", stdout)) {
		perror("module_quit");
		return 1;
	}
	close(fds[1]);

	check(module_process(STDIN_FILENO, 1) == 0,
	      "module_process did not return 0 after QUIT");
	check(closes == 1, "module_close not called exactly once");

	return failures != 0;
}
