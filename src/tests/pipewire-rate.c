/* Check the sample rate advertised by the PipeWire backend.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <stdio.h>
#include <stdlib.h>

#include <pipewire/pipewire.h>
#include <pipewire/thread-loop.h>
#include <spa/param/audio/format-utils.h>

static uint32_t advertised_rate;

static int capture_format(const struct spa_pod **params, uint32_t count)
{
	struct spa_audio_info_raw info = { 0 };

	if (count != 1 || spa_format_audio_raw_parse(params[0], &info) < 0) {
		fprintf(stderr, "Expected a raw audio format\n");
		exit(EXIT_FAILURE);
	}
	advertised_rate = info.rate;
	return 0;
}

/* Exercise pipewire_begin() and the real SPA format builder without a
 * server or a loop thread. Capture the format before the stack buffer is
 * reused for stream properties. */
#define pw_thread_loop_lock(loop) ((void) 0)
#define pw_thread_loop_unlock(loop) ((void) 0)
#define pw_stream_disconnect(stream) (advertised_rate = 0)
#define pw_stream_connect(stream, dir, target, flags, params, count) \
	capture_format(params, count)
#define pw_stream_set_param(stream, id, param) 0
#include "../audio/pipewire.c"

void MSG(int level, const char *format, ...)
{
}

int main(void)
{
	module_state state = {
		.id.format = SPD_AUDIO_NATIVE,
		.write_lock = PTHREAD_MUTEX_INITIALIZER,
	};
	AudioTrack track = { .bits = 16, .num_channels = 1 };
	/* First connection, stream reuse, and changes in both directions. */
	const uint32_t rates[] = { 22050, 22050, 44100, 16000, 22050 };
	int failed = 0;

	for (size_t i = 0; i < sizeof(rates) / sizeof(rates[0]); i++) {
		track.sample_rate = rates[i];
		if (pipewire_begin(&state.id, track) != 0 ||
		    advertised_rate != rates[i]) {
			fprintf(stderr, "Expected %u Hz, advertised %u Hz\n",
				rates[i], advertised_rate);
			failed = 1;
		}
	}
	pthread_mutex_destroy(&state.write_lock);
	return failed;
}
