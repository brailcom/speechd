/*
 * pulse.c -- The simple pulseaudio backend for the spd_audio library.
 *
 * Copyright 2007-2009 Gilles Casse <gcasse@oralux.org>
 * Copyright 2008-2010 Brailcom, o.p.s
 * Copyright 2008-2015 Luke Yelavich <luke.yelavich@canonical.com>
 * Copyright 2009 Rui Batista <ruiandrebatista@gmail.com>
 * Copyright 2009 Marco Skambraks <marco@openblinux.de>
 * Copyright 2010 Andrei Kholodnyi <Andrei.Kholodnyi@gmail.com>
 * Copyright 2010 Christopher Brannon <cmbrannon79@gmail.com>
 * Copyright 2010-2011 William Hubbs <w.d.hubbs@gmail.com>
 * Copyright 2015 Jeremy Whiting <jpwhiting@kde.org>
 * Copyright 2018-2025 Samuel Thibault <samuel.thibault@ens-lyon.org>
 * Copyright 2004-2006 Lennart Poettering
 *
 * Copied from Luke Yelavich's libao.c driver, and merged with code from
 * Marco's ao_pulse.c driver, by Bill Cox, Dec 21, 2009.
 *
 * Minor changes be Rui Batista <rui.batista@ist.utl.pt> to configure settings through speech-dispatcher configuration files
 * Date: Dec 22, 2009
 *
 * This is free software; you can redistribute it and/or modify it under the
 * terms of the GNU Lesser General Public License as published by the Free
 * Software Foundation; either version 2.1, or (at your option) any later
 * version.
 *
 * This software is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 *
 */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <sys/time.h>
#include <time.h>
#include <string.h>
#include <stdarg.h>
#include <glib.h>

#include <pulse/pulseaudio.h>
#include <pulse/thread-mainloop.h>
#include <pulse/error.h>

#ifdef USE_DLOPEN
#define SPD_AUDIO_PLUGIN_ENTRY spd_audio_plugin_get
#else
#define SPD_AUDIO_PLUGIN_ENTRY spd_pulse_LTX_spd_audio_plugin_get
#endif
#include <spd_audio_plugin.h>

#include "../common/common.h"

typedef struct spd_pa_simple spd_pa_simple;

typedef struct {
	AudioID id;
	spd_pa_simple *pa_simple;
	char *pa_server;
	char *pa_device;
	char *pa_name;
	int pa_min_audio_length;	// in ms
	int pa_current_rate;	// Sample rate for currently PA connection
	int pa_current_bps;	// Bits per sample rate for currently PA connection
	int pa_current_channels;	// Number of channels for currently PA connection
} spd_pulse_id_t;

/* Initial values, most often what synths will requests */
#define DEF_RATE 44100
#define DEF_CHANNELS 1
#define DEF_BYTES_PER_SAMPLE 2

/* This is the smallest audio sound we are expected to play immediately without buffering. */
/* Changed to define on config file. Default is the same. */
/* Default to 10 ms of latency */
#define DEFAULT_PA_MIN_AUDIO_LENGTH 10

static int pulse_log_level;
static char const *pulse_play_cmd = "paplay -n speech-dispatcher-generic";

/* Put a message into the logfile (stderr) */
#define MSG(level, arg, ...) if (level <= pulse_log_level) { MSG(level, "Pulse: " arg, ##__VA_ARGS__); }
#define ERR(arg, ...) MSG(0, "Pulse ERROR: " arg, ##__VA_ARGS__)

/* The following is a copy of pulseaudio's src/pulse/simple.c
 * that was modified to fit our needs: very low-latency playback start and stop,
 * but still ample buffering to avoid underruns. */
struct spd_pa_simple {
	pa_threaded_mainloop *mainloop;
	pa_context *context;
	pa_stream *stream;

	int operation_success;

	int32_t bytes_per_s;
	size_t pa_frame_size;
	unsigned pa_channels;
	int pa_bits;
	AudioFormat pa_format;

	int playing;

	pthread_mutex_t drain_lock;
	pthread_cond_t drain_cond;

	/* Stopping. Flushing the stream cuts the audio off mid-wave, which
	   clicks, so instead the part not played yet is overwritten with a
	   fade-out and silence. As it cannot be read back from the server, a
	   copy of what was written last is kept here, in the order the server
	   queues it. */
	uint8_t *history;
	size_t history_size;
	size_t history_pos;	/* where the next byte goes */
	size_t history_fill;
	/* Whether spd_audio_fade_out() supports the sample format, see
	   spd_audio_can_fade() */
	int can_fade;
	/* Set when a stop has nothing new to fade out: at the start, after a
	   stop, which fades out (or flushes) what is queued, and after a
	   drain that succeeded. Cleared by the next write. */
	int fading;
	/* Where the last fade-out ends in the stream, and how much was left
	   before it */
	int64_t fade_end;
	int64_t fade_keep;
	/* The server is draining the stream, see spd_pa_simple_server_drain() */
	int draining;
	/* The queue ends with silence after a fade-out, see
	   spd_pa_simple_write() */
	int silence_queued;
	/* The wait for a drain after a stop is over */
	int drain_timed_out;
	/* Lowest latency a drain has plateaued at on this stream, learned
	   only when a drain actually stalls above the requested overlap
	   (pipewire-pulse holding back its last graph cycle). Draining to
	   max(requested, this) keeps the pacing without waiting forever.
	   On servers that reach the requested overlap it stays 0. */
	int64_t min_overlap_us;

	/* Where the next write goes, see spd_pa_simple_write() and
	   spd_pa_simple_server_drain() */
	pa_seek_mode_t next_seek;
	int64_t next_offset;
	/* How much queued silence the next write replaces */
	size_t next_replaces;
};

/* On a stop, what is queued is overwritten, see spd_pa_simple_fade_out():
   first a safety margin is left as it is, up to FADE_OUT_MAX_DELAY_MS, then
   comes the actual fade-out, for FADE_OUT_MS, and then silence, for at least
   FADE_OUT_SILENCE_MS, to make sure that the fade-out gets played. The
   silence may get overwritten by a subsequent utterance, see
   spd_pa_simple_write(). While the server drains the stream, no silence is
   written, see spd_pa_simple_server_drain(). */

/* The most audio left as it is before the fade-out */
#define FADE_OUT_MAX_DELAY_MS 50
/* How long the fade-out on a stop takes */
#define FADE_OUT_MS 2
/* The least silence written after a fade-out, longer than a cycle of the
   server's graph, see spd_pa_simple_fade_out() */
#define FADE_OUT_SILENCE_MS 100
/* How long to wait after a stop for the server to finish the drain, see
   spd_pa_simple_server_drain() */
#define STOP_DRAIN_TIMEOUT_MS 200
/* No read-index progress for this long while draining means the server
   is holding back its last cycle (pipewire-pulse), see
   spd_pa_simple_drain() */
#define DRAIN_PROGRESS_TIMEOUT_MS 500
/* Absolute bound on a single drain, on top of the buffered duration */
#define DRAIN_DEADLINE_MARGIN_MS 5000
/* A learned latency floor above this is a suspended/stalled server,
   not a graph cycle; do not learn from it */
#define DRAIN_FLOOR_MAX_MS 500

static void history_append(spd_pa_simple *p, const uint8_t *data, size_t len)
{
	if (len >= p->history_size) {
		data += len - p->history_size;
		len = p->history_size;
	}
	while (len > 0) {
		size_t n = MIN(len, p->history_size - p->history_pos);
		memcpy(p->history + p->history_pos, data, n);
		p->history_pos = (p->history_pos + n) % p->history_size;
		p->history_fill = MIN(p->history_fill + n, p->history_size);
		data += n;
		len -= n;
	}
}

/* Copies n bytes, starting back bytes before the end of the history. */
static void history_get(spd_pa_simple *p, size_t back, uint8_t *out, size_t n)
{
	size_t pos =
	    (p->history_pos + p->history_size - back) % p->history_size;
	while (n > 0) {
		size_t c = MIN(n, p->history_size - pos);
		memcpy(out, p->history + pos, c);
		pos = (pos + c) % p->history_size;
		out += c;
		n -= c;
	}
}

/* Forgets the last n bytes of the history. */
static void history_rewind(spd_pa_simple *p, size_t n)
{
	p->history_pos =
	    (p->history_pos + p->history_size - n) % p->history_size;
	p->history_fill -= n;
}

#define CHECK_SUCCESS_GOTO(p, rerror, expression, label)			\
	do {									\
		if (!(expression)) {						\
			if (rerror)						\
				*(rerror) = pa_context_errno((p)->context);	\
			goto label;						\
		}								\
	} while(0);

#define CHECK_DEAD_GOTO(p, rerror, label)					\
	do {									\
		if (!(p)->context || !PA_CONTEXT_IS_GOOD(pa_context_get_state((p)->context)) || \
			!(p)->stream || !PA_STREAM_IS_GOOD(pa_stream_get_state((p)->stream))) { \
			if (((p)->context && pa_context_get_state((p)->context) == PA_CONTEXT_FAILED) || \
				((p)->stream && pa_stream_get_state((p)->stream) == PA_STREAM_FAILED)) { \
				if (rerror)					\
					*(rerror) = pa_context_errno((p)->context);	\
			} else							\
				if (rerror)					\
					*(rerror) = PA_ERR_BADSTATE;		\
			goto label;						\
		}								\
	} while(0);

static void context_state_cb(pa_context *c, void *userdata) {
	spd_pa_simple *p = userdata;

	switch (pa_context_get_state(c)) {
		case PA_CONTEXT_READY:
		case PA_CONTEXT_TERMINATED:
		case PA_CONTEXT_FAILED:
			pa_threaded_mainloop_signal(p->mainloop, 0);
			break;

		case PA_CONTEXT_UNCONNECTED:
		case PA_CONTEXT_CONNECTING:
		case PA_CONTEXT_AUTHORIZING:
		case PA_CONTEXT_SETTING_NAME:
			break;
	}
}

static void stream_state_cb(pa_stream *s, void * userdata) {
	spd_pa_simple *p = userdata;

	switch (pa_stream_get_state(s)) {

		case PA_STREAM_READY:
		case PA_STREAM_FAILED:
		case PA_STREAM_TERMINATED:
			pa_threaded_mainloop_signal(p->mainloop, 0);
			break;

		case PA_STREAM_UNCONNECTED:
		case PA_STREAM_CREATING:
			break;
	}
}

static void stream_request_cb(pa_stream *s, size_t length, void *userdata) {
	spd_pa_simple *p = userdata;

	pa_threaded_mainloop_signal(p->mainloop, 0);
}

static void stream_latency_update_cb(pa_stream *s, void *userdata) {
	spd_pa_simple *p = userdata;

	pa_threaded_mainloop_signal(p->mainloop, 0);
}

static void spd_pa_simple_free(spd_pa_simple *s);

static spd_pa_simple* spd_pa_simple_new(
		const char *server,
		const char *name,
		const char *dev,
		const char *stream_name,
		const pa_sample_spec *ss,
		const pa_buffer_attr *attr,
		int *rerror) {

	spd_pa_simple *p;
	int error = PA_ERR_INTERNAL, r;

	p = pa_xnew0(spd_pa_simple, 1);

	if (!(p->mainloop = pa_threaded_mainloop_new()))
		goto fail;

	if (!(p->context = pa_context_new(pa_threaded_mainloop_get_api(p->mainloop), name)))
		goto fail;

	pa_context_set_state_callback(p->context, context_state_cb, p);

	if (pa_context_connect(p->context, server, 0, NULL) < 0) {
		error = pa_context_errno(p->context);
		goto fail;
	}

	pa_threaded_mainloop_lock(p->mainloop);

	if (pa_threaded_mainloop_start(p->mainloop) < 0)
		goto unlock_and_fail;

	for (;;) {
		pa_context_state_t state;

		state = pa_context_get_state(p->context);

		if (state == PA_CONTEXT_READY)
			break;

		if (!PA_CONTEXT_IS_GOOD(state)) {
			error = pa_context_errno(p->context);
			goto unlock_and_fail;
		}

		/* Wait until the context is ready */
		pa_threaded_mainloop_wait(p->mainloop);
	}

	if (!(p->stream = pa_stream_new(p->context, stream_name, ss, NULL))) {
		error = pa_context_errno(p->context);
		goto unlock_and_fail;
	}

	pa_stream_set_state_callback(p->stream, stream_state_cb, p);
	pa_stream_set_read_callback(p->stream, stream_request_cb, p);
	pa_stream_set_write_callback(p->stream, stream_request_cb, p);
	pa_stream_set_latency_update_callback(p->stream, stream_latency_update_cb, p);

	r = pa_stream_connect_playback(p->stream, dev, attr,
				       PA_STREAM_INTERPOLATE_TIMING
				       |PA_STREAM_ADJUST_LATENCY
				       |PA_STREAM_AUTO_TIMING_UPDATE, NULL, NULL);

	if (r < 0) {
		error = pa_context_errno(p->context);
		goto unlock_and_fail;
	}

	for (;;) {
		pa_stream_state_t state;

		state = pa_stream_get_state(p->stream);

		if (state == PA_STREAM_READY)
			break;

		if (!PA_STREAM_IS_GOOD(state)) {
			error = pa_context_errno(p->context);
			goto unlock_and_fail;
		}

		/* Wait until the stream is ready */
		pa_threaded_mainloop_wait(p->mainloop);
	}

	pa_threaded_mainloop_unlock(p->mainloop);

	p->playing = 0;
	p->bytes_per_s = pa_bytes_per_second(ss);
	p->pa_frame_size = pa_frame_size(ss);
	p->pa_channels = ss->channels;
	p->pa_bits = pa_sample_size(ss) * 8;
	p->pa_format =
	    ss->format == PA_SAMPLE_S16BE ? SPD_AUDIO_BE : SPD_AUDIO_LE;
	p->can_fade = spd_audio_can_fade(p->pa_bits, p->pa_format);
	p->fading = 1;
	/* One second, far more than the server ever queues */
	p->history_size = p->bytes_per_s;
	p->history = pa_xmalloc(p->history_size);
	pthread_mutex_init(&p->drain_lock, NULL);
	pthread_cond_init(&p->drain_cond, NULL);

	return p;

unlock_and_fail:
	pa_threaded_mainloop_unlock(p->mainloop);

fail:
	if (rerror)
		*rerror = error;
	spd_pa_simple_free(p);
	return NULL;
}

static void spd_pa_simple_free(spd_pa_simple *s) {
	if (s->mainloop)
		pa_threaded_mainloop_stop(s->mainloop);

	pa_xfree(s->history);

	if (s->stream)
		pa_stream_unref(s->stream);

	if (s->context) {
		pa_context_disconnect(s->context);
		pa_context_unref(s->context);
	}

	if (s->mainloop)
		pa_threaded_mainloop_free(s->mainloop);

	pa_xfree(s);
}

static void success_cb(pa_stream *s, int success, void *userdata) {
	spd_pa_simple *p = userdata;

	p->operation_success = success;
	pa_threaded_mainloop_signal(p->mainloop, 0);
}

/* The result of an operation. Each one has its own: while a thread waits for
   an operation, a stop from another thread may start and wait for its own. */
struct spd_pa_operation {
	spd_pa_simple *p;
	int success;
};

static void operation_cb(pa_stream *s, int success, void *userdata)
{
	struct spd_pa_operation *op = userdata;

	op->success = success;
	pa_threaded_mainloop_signal(op->p->mainloop, 0);
}

static int spd_pa_simple_fade_out(spd_pa_simple * p);

/* Waits for operation o, started with operation_cb() and op, and returns
   whether it succeeded. Assumes p is locked. */
static int spd_pa_simple_wait_operation(spd_pa_simple *p, pa_operation *o,
					struct spd_pa_operation *op)
{
	if (!o)
		return 0;
	while (pa_operation_get_state(o) == PA_OPERATION_RUNNING) {
		/* Check before waiting too: recovery paths (flush after a
		   timeout) enter here with the flag already set, and a
		   wedged operation may never signal again. */
		if (p->drain_timed_out) {
			pa_operation_cancel(o);
			pa_operation_unref(o);
			return 0;
		}
		pa_threaded_mainloop_wait(p->mainloop);
		if (!p->stream
		    || !PA_STREAM_IS_GOOD(pa_stream_get_state(p->stream))) {
			pa_operation_cancel(o);
			pa_operation_unref(o);
			return 0;
		}
	}
	pa_operation_unref(o);
	return op->success;
}

/* Updates the timing information of the stream and returns it, or NULL.
   Assumes p is locked. */
static const pa_timing_info *spd_pa_simple_timing(spd_pa_simple *p)
{
	struct spd_pa_operation op = { p, 0 };
	const pa_timing_info *info;

	if (!spd_pa_simple_wait_operation(p,
					  pa_stream_update_timing_info
					  (p->stream, operation_cb, &op), &op))
		return NULL;
	info = pa_stream_get_timing_info(p->stream);
	if (!info || info->write_index_corrupt || info->read_index_corrupt)
		return NULL;
	return info;
}

/* Assumes p is locked */
static int spd_pa_simple_do_flush(spd_pa_simple *p, int *rerror) {
	pa_operation *o = NULL;

	p->playing = 0;
	CHECK_DEAD_GOTO(p, rerror, unlock_and_fail);

	/* A stop gets repeated until playback has ended, see
	   speak_queue_stop_or_pause(), so there is often nothing new to stop */
	if (p->fading)
		return 0;
	/* Set before stopping, not after: waiting for the server below
	   unlocks the mainloop, and another thread stopping meanwhile must not
	   stop the same audio a second time */
	p->fading = 1;

	if (p->can_fade && spd_pa_simple_fade_out(p) == 0)
		return 0;

	o = pa_stream_flush(p->stream, success_cb, p);
	CHECK_SUCCESS_GOTO(p, rerror, o, unlock_and_fail);

	p->operation_success = 0;
	while (pa_operation_get_state(o) == PA_OPERATION_RUNNING) {
		if (p->drain_timed_out)
			goto unlock_and_fail;
		pa_threaded_mainloop_wait(p->mainloop);
		CHECK_DEAD_GOTO(p, rerror, unlock_and_fail);
	}
	CHECK_SUCCESS_GOTO(p, rerror, p->operation_success, unlock_and_fail);

	pa_operation_unref(o);
	/* Nothing left to wait for */
	p->fade_end = 0;

	return 0;

unlock_and_fail:

	if (o) {
		pa_operation_cancel(o);
		pa_operation_unref(o);
	}

	return -1;
}

/* Stops what is queued on the server without a click: overwrites the part not
   played yet, from the read index the server reports, with a fade-out.

   During a drain, the fade-out alone is written: the write index then moves to
   its end, the server drops the rest of the queue, and the drain does not have
   to wait for it. Otherwise, silence follows the fade-out, at least
   FADE_OUT_SILENCE_MS of it: pipewire-pulse does not play what is left after a
   cycle of its graph when it is less than a cycle, until more comes or the
   stream is drained, so the end of the fade-out would not be played, and the
   audio would end with a click.

   The server reads the queue ahead of what it plays, in steps: PulseAudio
   reads a minimum request at a time, pipewire-pulse a cycle of its graph. So
   writing the fade-out races with the server reading: data written behind its
   read index is skipped, and should it take its next step between reporting
   its read index and the arrival of the fade-out, it would skip the start of
   the fade-out, cut off the audio and click. Had it just taken a step, there
   would be time to write the fade-out right at the read index before the next
   one, but there is no telling, so rather than risk hitting a step, the first
   minimum request is left as it is, and the fade-out comes after it.

   Returns 0 when done, a negative value when the stream has to be flushed
   instead. Assumes p is locked. */
static int spd_pa_simple_fade_out(spd_pa_simple *p)
{
	const pa_timing_info *info;
	const pa_buffer_attr *attr;
	int64_t queued;
	size_t keep, fade, len;
	uint8_t *buf;
	int r;

	info = spd_pa_simple_timing(p);
	if (!info)
		return -1;

	queued = info->write_index - info->read_index;
	queued -= queued % (int64_t) p->pa_frame_size;
	if (queued <= 0) {
		/* everything has been played */
		p->fade_end = 0;
		return 0;
	}
	/* The history is unfortunately not long enough: we cannot fade out,
	   because we do not remember what was written */
	if ((size_t)queued > p->history_fill)
		return -1;
	/* The server is not playing the stream, e.g. it has not started it
	   yet, waiting for its buffer to fill, or its sink is suspended. Then
	   nothing can be heard, and a flush cannot click, whereas what is
	   queued would otherwise wait and play before the next utterance */
	if (!info->playing) {
		MSG(4, "Stopped with %lld bytes queued, not playing\n",
		    (long long)queued);
		return -1;
	}

	fade = (size_t)p->bytes_per_s * FADE_OUT_MS / 1000;
	fade -= fade % p->pa_frame_size;
	fade = MIN(fade, (size_t)queued);

	keep = 0;
	attr = pa_stream_get_buffer_attr(p->stream);
	if (attr && attr->minreq != (uint32_t)-1)
		keep =
		    MIN(attr->minreq,
			(size_t)p->bytes_per_s * FADE_OUT_MAX_DELAY_MS / 1000);
	keep -= keep % p->pa_frame_size;
	keep = MIN(keep, (size_t)queued - fade);

	if (p->draining)
		len = keep + fade;
	else {
		len = keep + fade
		    + (size_t)p->bytes_per_s * FADE_OUT_SILENCE_MS / 1000;
		len -= len % p->pa_frame_size;
		len = MAX(len, (size_t)queued);
	}
	buf = pa_xmalloc0(len);
	history_get(p, queued, buf, keep + fade);
	/* TODO: other sample formats, see spd_audio_can_fade() */
	spd_audio_fade_out(buf + keep, p->pa_bits, p->pa_format,
			   fade / p->pa_frame_size, p->pa_channels);

	r = pa_stream_write(p->stream, buf, len, NULL, info->read_index,
			    PA_SEEK_ABSOLUTE);
	if (r >= 0) {
		/* The history mirrors the server's queue, so this is now its
		   end */
		history_rewind(p, queued);
		history_append(p, buf, len);
		p->fade_end = info->read_index + keep + fade;
		p->fade_keep = (int64_t)keep;
		p->silence_queued = len > keep + fade;
		MSG(4, "Stopped with %lld bytes queued, faded out %zu "
		    "after %zu, wrote %zu\n", (long long)queued, fade, keep,
		    len);
	}
	pa_xfree(buf);
	return r;
}

static int spd_pa_simple_write(spd_pa_simple *p, const void*data, size_t length, int *rerror) {
	pa_threaded_mainloop_lock(p->mainloop);

	CHECK_DEAD_GOTO(p, rerror, unlock_and_fail);

	p->playing = 1;

	/* After a stop, the queue ends with silence. The next utterance
	   replaces it rather than waiting for it to play: right after the
	   fade-out, unless the server may read that far before the write
	   reaches it, see spd_pa_simple_fade_out(), or from the read index,
	   once the server has read the fade-out. */
	if (p->silence_queued) {
		const pa_timing_info *info = NULL;
		int64_t from = -1;
		int tries;

		p->silence_queued = 0;
		for (tries = 0; tries < 3 && from < 0; tries++) {
			info = spd_pa_simple_timing(p);
			if (!info)
				break;
			if (info->read_index >= p->fade_end) {
				from = info->read_index;
				p->next_seek = PA_SEEK_RELATIVE_ON_READ;
			} else if (p->fade_end - info->read_index >=
				   p->fade_keep) {
				/* The server is far enough from the end of the
				   fade-out: we have time margin to sneak our
				   utterance over the queued silence */
				from = p->fade_end;
				p->next_seek = PA_SEEK_ABSOLUTE;
				p->next_offset = p->fade_end;
			} else {
				/* About to read the end of the fade-out: wait
				   until it has, and we will write relatively
				   to read index, instead of trying to sneak
				   our utterance over the queued silence. The
				   server reads in steps, so wait for at least
				   one */
				int64_t ahead = MAX(p->fade_end -
						    info->read_index,
						    p->fade_keep);

				pa_threaded_mainloop_unlock(p->mainloop);
				g_usleep(ahead * PA_USEC_PER_SEC
					 / p->bytes_per_s + 1000);
				pa_threaded_mainloop_lock(p->mainloop);
			}
		}
		if (from >= 0 && info->write_index > from) {
			p->next_replaces = info->write_index - from;
			/* The history mirrors the server's queue */
			history_rewind(p, p->next_replaces);
		}
		MSG(4, "Replacing the silence after a stop %s, tried %d\n",
		    from < 0 ? "not at all" :
		    p->next_seek == PA_SEEK_ABSOLUTE ? "after the fade-out" :
		    "from the read index", tries);
	}

	/* Until all the data is written or the playback gets stopped */
	while (length > 0 && p->playing) {
		size_t l;
		int r;

		l = pa_stream_writable_size(p->stream);
		CHECK_SUCCESS_GOTO(p, rerror, l != (size_t) -1, unlock_and_fail);
		/* The server has room for what replaces the silence after a
		   stop, but until it gets it, its requests still count the
		   silence, and would only ask for more once it has played */
		l = MAX(l, p->next_replaces);

		if (l == 0) {
			/* No room in the stream yet: wait for some, or for the
			   playback to be stopped */
			pa_threaded_mainloop_wait(p->mainloop);
			CHECK_DEAD_GOTO(p, rerror, unlock_and_fail);
			continue;
		}

		if (l > length)
			l = length;

		r = pa_stream_write(p->stream, data, l, NULL, p->next_offset,
				    p->next_seek);
		CHECK_SUCCESS_GOTO(p, rerror, r >= 0, unlock_and_fail);
		p->next_seek = PA_SEEK_RELATIVE;
		p->next_offset = 0;
		p->next_replaces = 0;
		history_append(p, data, l);
		p->fading = 0;

		data = (const uint8_t*) data + l;
		length -= l;
	}

	if (pulse_log_level >= 4) {
		pa_usec_t t = 0;

		if (pa_stream_get_latency(p->stream, &t, NULL) >= 0) {
			MSG(4, "Wrote data, playing with latency %lldµs\n", (long long) t);
		}
	}

	if (!p->playing) {
		/* We got interrupted, flush.  */
		spd_pa_simple_do_flush(p, NULL);
	}

	pa_threaded_mainloop_unlock(p->mainloop);
	return 0;

unlock_and_fail:
	pa_threaded_mainloop_unlock(p->mainloop);
	return -1;
}

static void drain_timeout_cb(pa_mainloop_api *a, pa_time_event *e,
			     const struct timeval *tv, void *userdata);

static int spd_pa_simple_drain(spd_pa_simple *p, pa_usec_t overlap, int *rerror) {
	pa_operation *o = NULL;
	pa_mainloop_api *api = pa_threaded_mainloop_get_api(p->mainloop);
	pa_time_event *timeout = NULL;
	int64_t drain_start_us = 0;
	int64_t drain_deadline_dur_us = 0;
	int64_t first_read_index = -1;
	int64_t last_read_index = -1;
	int64_t last_progress_us = 0;
	int64_t best_left_us = -1;
	int info_seen = FALSE;
	{
		struct timespec ts;
		clock_gettime(CLOCK_MONOTONIC, &ts);
		drain_start_us = (int64_t)ts.tv_sec * PA_USEC_PER_SEC + ts.tv_nsec / 1000;
		last_progress_us = drain_start_us;
	}

	pa_threaded_mainloop_lock(p->mainloop);

	p->drain_timed_out = 0;
	CHECK_DEAD_GOTO(p, rerror, unlock_and_fail);

	MSG(4, "draining to overlap %llu\n", (unsigned long long) overlap);

	/* Arm the absolute deadline up front, before any timing info is
	   trusted: a server whose timing info never becomes valid must
	   not spin this loop forever. It is refined once, from the first
	   valid timing info, to buffered duration + margin. */
	/* Seed the floor from the server's minimum request: a server
	   that reports its cycle there never needs a plateau stall to
	   teach us the floor. The plateau path below still covers
	   servers that do not (pipewire-pulse reports minreq well below
	   its actual cycle). */
	{
		const pa_buffer_attr *attr = pa_stream_get_buffer_attr(p->stream);
		if (attr && attr->minreq != (uint32_t) -1 && p->bytes_per_s > 0) {
			int64_t floor_us = (int64_t) attr->minreq * PA_USEC_PER_SEC
				/ p->bytes_per_s;
			if (floor_us > p->min_overlap_us)
				p->min_overlap_us = floor_us;
		}
	}

	drain_deadline_dur_us = DRAIN_DEADLINE_MARGIN_MS * PA_USEC_PER_MSEC;
	if (p->context && PA_CONTEXT_IS_GOOD(pa_context_get_state(p->context))) {
		timeout = pa_context_rttime_new(p->context,
						pa_rtclock_now() + drain_deadline_dur_us,
						drain_timeout_cb, p);
		if (!timeout)
			MSG(2, "could not arm drain timeout; monotonic checks only\n");
	}

	/* Drain until requested overlap, or the server's floor when it
	   plateaus above it (pipewire-pulse holds back its last graph
	   cycle, which can exceed the overlap). */
	while(1) {
		if (!p->playing) {
			/* We got interrupted, flush.  */
			spd_pa_simple_do_flush(p, NULL);
			break;
		}

		{
			const pa_timing_info *info = pa_stream_get_timing_info(p->stream);
			struct timespec ts;
			clock_gettime(CLOCK_MONOTONIC, &ts);
			int64_t now_us = (int64_t)ts.tv_sec * PA_USEC_PER_SEC + ts.tv_nsec / 1000;
			if (info && !info->read_index_corrupt &&
			    !info->write_index_corrupt && p->bytes_per_s > 0) {
				if (last_read_index == -1) {
					first_read_index = last_read_index = info->read_index;
				} else if (info->read_index > last_read_index) {
					last_read_index = info->read_index;
					last_progress_us = now_us;
				}
				if (!info_seen) {
					int64_t left = info->write_index - info->read_index;
					info_seen = TRUE;
					if (left < 0) {
						MSG(2, "drain: negative queued bytes %lld, clamping\n",
						    (long long) left);
						left = 0;
					}
					drain_deadline_dur_us =
					    left * PA_USEC_PER_SEC / p->bytes_per_s
					    + DRAIN_DEADLINE_MARGIN_MS * PA_USEC_PER_MSEC;
					if (timeout) {
						api->time_free(timeout);
						timeout = NULL;
					}
					p->drain_timed_out = 0;
					if (p->context &&
					    PA_CONTEXT_IS_GOOD(pa_context_get_state(p->context))) {
						/* The deadline is absolute from drain
						   start (as the monotonic check below
						   uses it); arm the realtime event for
						   whatever remains of it, so the two
						   bounds agree instead of the realtime
						   one silently starting later. */
						int64_t remaining_us =
						    drain_deadline_dur_us
						    - (now_us - drain_start_us);
						if (remaining_us < 1000)
							remaining_us = 1000;
						timeout = pa_context_rttime_new(
						    p->context,
						    pa_rtclock_now() + remaining_us,
						    drain_timeout_cb, p);
						if (!timeout)
							MSG(2, "could not arm drain timeout; monotonic checks only\n");
					}
				}
				/* Plateau above the overlap: the server is
				   holding back its last cycle. Record the
				   best latency seen as this stream's floor
				   (only from an actual stall, so servers that
				   reach the overlap never engage it) and stop
				   waiting, leaving the queued audio to play:
				   the next write or the end-of-utterance drain
				   releases it. Flushing here would cut audio
				   that is merely held, including a first chunk
				   still below prebuf. */
				if (now_us - last_progress_us >
				    DRAIN_PROGRESS_TIMEOUT_MS * PA_USEC_PER_MSEC) {
					if (last_read_index != first_read_index &&
					    best_left_us > 0 &&
					    best_left_us <=
						DRAIN_FLOOR_MAX_MS * PA_USEC_PER_MSEC)
						p->min_overlap_us = best_left_us;
					MSG(2, "drain stuck above overlap %lluµs for %dms, "
					    "leaving queued audio to play (floor %lldµs)\n",
					    (unsigned long long) overlap,
					    DRAIN_PROGRESS_TIMEOUT_MS,
					    (long long) p->min_overlap_us);
					break;
				}
				if (now_us - drain_start_us > drain_deadline_dur_us) {
					MSG(2, "drain timed out after %lldµs, leaving queued audio to play\n",
					    (long long)(now_us - drain_start_us));
					break;
				}
			}
		}

		o = pa_stream_update_timing_info(p->stream, success_cb, p);
		CHECK_SUCCESS_GOTO(p, rerror, o, unlock_and_fail);

		p->operation_success = 0;
		{
			int op_timed_out = FALSE;
			int op_stopped = FALSE;
			while (pa_operation_get_state(o) == PA_OPERATION_RUNNING) {
				/* Check before waiting too: the timeout may
				   already have fired during the sleep above,
				   and a wedged operation may never signal. */
				if (p->drain_timed_out) {
					op_timed_out = TRUE;
					break;
				}
				if (!p->playing) {
					op_stopped = TRUE;
					break;
				}
				pa_threaded_mainloop_wait(p->mainloop);
				CHECK_DEAD_GOTO(p, rerror, unlock_and_fail);
			}
			if (op_timed_out || op_stopped) {
				pa_operation_cancel(o);
				pa_operation_unref(o);
				o = NULL;
				if (op_stopped)
					spd_pa_simple_do_flush(p, NULL);
				else
					MSG(2, "timing update timed out, leaving queued audio to play\n");
				break;
			}
		}
		CHECK_SUCCESS_GOTO(p, rerror, p->operation_success, unlock_and_fail);

		pa_operation_unref(o);
		o = NULL;

		const pa_timing_info *info = pa_stream_get_timing_info(p->stream);
		int64_t left_us;

		if (info && !info->read_index_corrupt &&
		    !info->write_index_corrupt && p->bytes_per_s > 0) {
			int64_t left = info->write_index - info->read_index;
			left_us = left * PA_USEC_PER_SEC / p->bytes_per_s - info->transport_usec - info->sink_usec;

			//MSG(5, "left %lld bytes, %lldµs\n", (long long) left, (long long) left_us);

			if (best_left_us < 0 || left_us < best_left_us)
				best_left_us = left_us;
			/* Relearn downward too: reaching below the stored
			   floor moves it down to this chunk's best; after a
			   large quantum shrink it converges over successive
			   chunks. */
			if (best_left_us > 0 && p->min_overlap_us > 0 &&
			    best_left_us < p->min_overlap_us)
				p->min_overlap_us = best_left_us;
			pa_usec_t effective_overlap = overlap;
			if (p->min_overlap_us > (int64_t) effective_overlap)
				effective_overlap = (pa_usec_t) p->min_overlap_us;
			if (left_us <= (int64_t) effective_overlap)
				break;
			left_us -= effective_overlap;
		} else {
			/* Wait a bit for information */
			left_us = 1000;
		}

		/* Do not sleep too much to avoid miss-ups */
		if (left_us > 10000)
			left_us = 10000;

		pa_threaded_mainloop_unlock(p->mainloop);

		/* Ideally pulseaudio would provide a pa_threaded_mainloop_timedwait */
		pthread_mutex_lock(&p->drain_lock);
		if (p->playing)
		{
			struct timespec ts;

			clock_gettime(CLOCK_REALTIME, &ts);
			ts.tv_nsec += left_us * 1000;
			while (ts.tv_nsec >= 1000000000)
			{
				ts.tv_nsec -= 1000000000;
				ts.tv_sec++;
			}

			pthread_cond_timedwait(&p->drain_cond, &p->drain_lock, &ts);
		}
		pthread_mutex_unlock(&p->drain_lock);
		pa_threaded_mainloop_lock(p->mainloop);
	}

	if (timeout)
		api->time_free(timeout);
	p->drain_timed_out = 0;
	pa_threaded_mainloop_unlock(p->mainloop);
	return 0;

unlock_and_fail:
	if (o) {
		pa_operation_cancel(o);
		pa_operation_unref(o);
	}
	if (timeout)
		api->time_free(timeout);
	p->drain_timed_out = 0;

	pa_threaded_mainloop_unlock(p->mainloop);
	return -1;
}

static void drain_timeout_cb(pa_mainloop_api *a, pa_time_event *e,
			     const struct timeval *tv, void *userdata)
{
	spd_pa_simple *p = userdata;

	p->drain_timed_out = 1;
	pa_threaded_mainloop_signal(p->mainloop, 0);
}

/* Waits until everything written has been played, for the end of an utterance.

   Waiting for the latency to reach 0, as spd_pa_simple_drain() does, may never
   end: a server may keep back data shorter than one of its cycles until more
   comes, pipewire-pulse does, so the end of a short sound like a single letter
   either waits for the next sound, or never plays. A drain request tells the
   server that nothing more is coming, so it plays everything out.

   After a drain, pipewire-pulse may have moved its read index past the end of
   the data, by up to a cycle. The next write at the write index would then land
   behind the read index, and the start of the next utterance would be skipped,
   so the next write is at the read index instead.

   A stop during the drain fades out what is left, and the drain is still
   waited for: the server stays draining until its queue runs out, and should
   that happen only after the next utterance has been written, it would skip
   the start of it. What is left is only the fade-out, but a server that does
   not play, e.g. with its sink suspended, would not finish the drain until it
   plays again, or until the request times out. So after a stop, the drain is
   waited for STOP_DRAIN_TIMEOUT_MS at most. */
static int spd_pa_simple_server_drain(spd_pa_simple *p)
{
	pa_mainloop_api *api = pa_threaded_mainloop_get_api(p->mainloop);
	pa_time_event *timeout = NULL;
	struct spd_pa_operation drain = { p, 0 };
	pa_usec_t deadline;
	pa_operation *o;
	int ret = 0;
	gboolean stop_timeout = FALSE;

	pa_threaded_mainloop_lock(p->mainloop);

	p->drain_timed_out = 0;
	if (!p->context || !PA_CONTEXT_IS_GOOD(pa_context_get_state(p->context))
	    || !p->stream
	    || !PA_STREAM_IS_GOOD(pa_stream_get_state(p->stream))) {
		pa_threaded_mainloop_unlock(p->mainloop);
		return -1;
	}

	if (!p->playing) {
		/* We got interrupted, flush. Arm the drain bound first so
		   a wedged flush cannot block forever here either. */
		timeout = pa_context_rttime_new(
		    p->context,
		    pa_rtclock_now() + DRAIN_DEADLINE_MARGIN_MS * PA_USEC_PER_MSEC,
		    drain_timeout_cb, p);
		spd_pa_simple_do_flush(p, NULL);
		if (timeout)
			api->time_free(timeout);
		p->drain_timed_out = 0;
		pa_threaded_mainloop_unlock(p->mainloop);
		return 0;
	}

	o = pa_stream_drain(p->stream, operation_cb, &drain);
	if (!o) {
		pa_threaded_mainloop_unlock(p->mainloop);
		return -1;
	}
	p->draining = 1;

	/* Arm a default bound before anything else can block here:
	   refining it below needs a timing call, and that call must not
	   be able to hang unbounded either. */
	deadline = pa_rtclock_now()
	    + DRAIN_DEADLINE_MARGIN_MS * PA_USEC_PER_MSEC;
	timeout = pa_context_rttime_new(p->context, deadline,
					drain_timeout_cb, p);
	if (!timeout)
		MSG(2, "could not arm drain timeout; stop timeout only\n");

	/* Bound the wait: some servers (pipewire-pulse) never complete
	   the drain operation, which would otherwise hang the speak queue
	   forever and never report the utterance's end. The deadline is
	   the buffered audio's duration plus a generous margin; a stop
	   below replaces it with the short STOP_DRAIN_TIMEOUT_MS. */
	{
		const pa_timing_info *info = spd_pa_simple_timing(p);
		pa_usec_t wait_us = DRAIN_DEADLINE_MARGIN_MS * PA_USEC_PER_MSEC;
		if (info && !info->read_index_corrupt &&
		    !info->write_index_corrupt && p->bytes_per_s > 0) {
			int64_t left = info->write_index - info->read_index;
			if (left > 0)
				wait_us += (pa_usec_t)(left * PA_USEC_PER_SEC / p->bytes_per_s);
		}
		if (timeout) {
			api->time_free(timeout);
			timeout = NULL;
		}
		p->drain_timed_out = 0;
		deadline = pa_rtclock_now() + wait_us;
		timeout = pa_context_rttime_new(p->context, deadline,
						drain_timeout_cb, p);
		if (!timeout)
			MSG(2, "could not arm drain timeout; stop timeout only\n");
	}

	while (pa_operation_get_state(o) == PA_OPERATION_RUNNING) {
		if (!p->playing && !stop_timeout) {
			stop_timeout = TRUE;
			if (timeout) {
				api->time_free(timeout);
				timeout = NULL;
			}
			p->drain_timed_out = 0;
			deadline = pa_rtclock_now()
			    + STOP_DRAIN_TIMEOUT_MS * PA_USEC_PER_MSEC;
			timeout = pa_context_rttime_new(p->context, deadline,
							drain_timeout_cb, p);
			if (!timeout)
				MSG(2, "could not arm stop drain timeout\n");
			spd_pa_simple_do_flush(p, NULL);
		}
		if (p->drain_timed_out) {
			/* Nothing useful can be awaited here: the operations
			   a flush would wait on are the ones that just
			   wedged (and now cancel immediately with the flag
			   set). Leave the queued audio to be overwritten
			   by the next write. */
			MSG(2, "Drain timed out, leaving queued audio to be overwritten by the next write\n");
			pa_operation_cancel(o);
			break;
		}
		pa_threaded_mainloop_wait(p->mainloop);
		if (!p->stream
		    || !PA_STREAM_IS_GOOD(pa_stream_get_state(p->stream))) {
			pa_operation_cancel(o);
			ret = -1;
			break;
		}
	}
	pa_operation_unref(o);
	p->draining = 0;
	if (timeout)
		api->time_free(timeout);
	p->drain_timed_out = 0;
	if (ret == 0) {
		p->next_seek = PA_SEEK_RELATIVE_ON_READ;
		p->next_offset = 0;
		/* Only after a drain that succeeded: when it did not, audio
		   may be left in the queue, and a later stop has to clear it */
		if (drain.success) {
			p->fading = 1;
			MSG(4, "Drained\n");
		} else {
			MSG(2, "Drain did not complete (timed out)\n");
		}
	}

	pa_threaded_mainloop_unlock(p->mainloop);
	return ret;
}

static int spd_pa_simple_flush(spd_pa_simple *p) {
	pa_threaded_mainloop_lock(p->mainloop);

	pthread_mutex_lock(&p->drain_lock);
	if (p->playing) {
		/* Still writing or draining, stop it and let it flush.  */
		p->playing = 0;
		pa_threaded_mainloop_signal(p->mainloop, 0);
		pthread_cond_signal(&p->drain_cond);
	} else {
		/* Not writing, playback is ongoing, flush it. */
		spd_pa_simple_do_flush(p, NULL);
	}
	pthread_mutex_unlock(&p->drain_lock);

	pa_threaded_mainloop_unlock(p->mainloop);
	return -1;
}

/* Now pure-spd code */

static int _pulse_open(spd_pulse_id_t * id, int sample_rate,
		       int num_channels, int bytes_per_sample)
{
	pa_buffer_attr buffAttr;
	pa_sample_spec ss;
	int error;
	char *client_name;

	ss.rate = sample_rate;
	ss.channels = num_channels;
	if (bytes_per_sample == 2) {
		switch (id->id.format) {
		case SPD_AUDIO_LE:
			ss.format = PA_SAMPLE_S16LE;
			break;
		case SPD_AUDIO_BE:
			ss.format = PA_SAMPLE_S16BE;
			break;
		}
	} else {
		ss.format = PA_SAMPLE_U8;
	}

	/* Set prebuf to one sample so that keys are spoken as soon as typed rather than delayed until the next key pressed */
	buffAttr.maxlength = (uint32_t) - 1;
	//buffAttr.tlength = (uint32_t)-1; - this is the default, which causes key echo to not work properly.
	buffAttr.tlength = id->pa_min_audio_length * sample_rate * num_channels * bytes_per_sample / 1000;
	buffAttr.prebuf = (uint32_t) - 1;
	buffAttr.minreq = (uint32_t) - 1;
	buffAttr.fragsize = (uint32_t) - 1;

	if (!id->pa_name ||
	    asprintf(&client_name, "speech-dispatcher-%s", id->pa_name) < 0)
		client_name = strdup("speech-dispatcher");

	/* Open new connection */
	if (!
	    (id->pa_simple =
	     spd_pa_simple_new(id->pa_server, client_name,
			   id->pa_device, "playback",
			   &ss, &buffAttr, &error))) {
		fprintf(stderr, __FILE__ ": pa_simple_new() failed: %s\n",
			pa_strerror(error));
		free(client_name);
		return 1;
	}
	free(client_name);
	return 0;
}

/* Close the connection to the server.  Does not free the AudioID struct. */
/* Usable in pulse_play, which closes connections on failure or */
/* changes in audio parameters. */
static void pulse_connection_close(spd_pulse_id_t * pulse_id)
{
	if (pulse_id->pa_simple != NULL) {
		spd_pa_simple_free(pulse_id->pa_simple);
		pulse_id->pa_simple = NULL;
	}
	/* Make the next pulse_begin open a new connection, e.g. after a write
	 * error when the sound server went away */
	pulse_id->pa_current_rate = -1;
	pulse_id->pa_current_bps = -1;
	pulse_id->pa_current_channels = -1;
}

static AudioID *pulse_open(void **pars)
{
	spd_pulse_id_t *pulse_id;
	int ret;

	if (pars[3] == NULL) {
		ERR("Can't open Pulse sound output, missing parameters in argument.");
		return NULL;
	}

	pulse_id = (spd_pulse_id_t *) g_malloc(sizeof(spd_pulse_id_t));

	/* Select an Endianness for the initial connection. */
#if defined(BYTE_ORDER) && (BYTE_ORDER == BIG_ENDIAN)
	pulse_id->id.format = SPD_AUDIO_BE;
#else
	pulse_id->id.format = SPD_AUDIO_LE;
#endif
	pulse_id->pa_simple = NULL;
	pulse_id->pa_server = NULL;
	pulse_id->pa_device = (char *)pars[3];
	pulse_id->pa_name = (char *)pars[5];
	pulse_id->pa_min_audio_length = DEFAULT_PA_MIN_AUDIO_LENGTH;

	pulse_id->pa_current_rate = -1;
	pulse_id->pa_current_bps = -1;
	pulse_id->pa_current_channels = -1;

	if (!strcmp(pulse_id->pa_device, "default")) {
		pulse_id->pa_device = NULL;
	}

	if (pars[4] != NULL && atoi(pars[4]) != 0)
		pulse_id->pa_min_audio_length = atoi(pars[4]);

	ret = _pulse_open(pulse_id, DEF_RATE, DEF_CHANNELS, DEF_BYTES_PER_SAMPLE);
	if (ret) {
		g_free(pulse_id);
		pulse_id = NULL;
	}

	return (AudioID *) pulse_id;
}

/* Configure pulse playback for the given configuration of track
   But do not play anything yet */
static int pulse_begin(AudioID * id, AudioTrack track)
{
	int bytes_per_sample;
	int error;
	spd_pulse_id_t *pulse_id = (spd_pulse_id_t *) id;

	if (id == NULL) {
		return -1;
	}
	if (track.samples == NULL || track.num_samples <= 0) {
		return 0;
	}
	MSG(4, "Starting playback\n");
	/* Choose the correct format */
	if (track.bits == 16) {
		bytes_per_sample = 2;
	} else if (track.bits == 8) {
		bytes_per_sample = 1;
	} else {
		ERR("ERROR: Unsupported sound data format, track.bits = %d\n",
		    track.bits);
		return -1;
	}

	/* Check if the current connection has suitable parameters for this track */
	if (pulse_id->pa_current_rate != track.sample_rate
	    || pulse_id->pa_current_bps != track.bits
	    || pulse_id->pa_current_channels != track.num_channels) {
		MSG(4, "Reopening connection due to change in track parameters sample_rate:%d bps:%d channels:%d\n", track.sample_rate, track.bits, track.num_channels);
		/* Close old connection if any */
		pulse_connection_close(pulse_id);
		/* Open a new connection */
		error = _pulse_open(pulse_id, track.sample_rate, track.num_channels,
			    bytes_per_sample);
		if (error) {
			pulse_id->pa_current_rate = -1;
			pulse_id->pa_current_bps = -1;
			pulse_id->pa_current_channels = -1;
			return -1;
		}
		/* Keep track of current connection parameters */
		pulse_id->pa_current_rate = track.sample_rate;
		pulse_id->pa_current_bps = track.bits;
		pulse_id->pa_current_channels = track.num_channels;
	}

	return 0;
}

static int pulse_feed(AudioID * id, AudioTrack track)
{
	int num_bytes;
	int bytes_per_sample;
	int error;
	spd_pulse_id_t *pulse_id = (spd_pulse_id_t *) id;

	if (track.bits == 16) {
		bytes_per_sample = 2;
	} else if (track.bits == 8) {
		bytes_per_sample = 1;
	} else {
		ERR("ERROR: Unsupported sound data format, track.bits = %d\n",
		    track.bits);
		return -1;
	}
	num_bytes = track.num_samples * bytes_per_sample;

	if (pulse_id->pa_simple == NULL) {
		MSG(4, "ERROR: Audio: pulse_feed(): no connection to the sound server\n");
		return -1;
	}

	MSG(4, "bytes to play: %d, (%f secs)\n", num_bytes,
	    (((float)(num_bytes) / 2) / (float)track.sample_rate));

	if (spd_pa_simple_write
	    (pulse_id->pa_simple, track.samples, num_bytes,
	     &error) < 0) {
		spd_pa_simple_flush(pulse_id->pa_simple);
		pulse_connection_close(pulse_id);
		MSG(4, "ERROR: Audio: pulse_play(): %s - closing device - re-open it in next run\n", pa_strerror(error));
		return -1;
	}

	/* TODO: pa_stream_get_time() or pa_stream_get_latency(). The former
	will return the current playback time of the hardware since the stream
	has been started. */

	return 0;
}

static int pulse_feed_sync(AudioID * id, AudioTrack track)
{
	spd_pulse_id_t *pulse_id = (spd_pulse_id_t *) id;
	int ret;

	ret = pulse_feed(id, track);
	if (ret)
		return ret;

	return spd_pa_simple_server_drain(pulse_id->pa_simple);
}

static int pulse_feed_sync_overlap(AudioID * id, AudioTrack track)
{
	spd_pulse_id_t *pulse_id = (spd_pulse_id_t *) id;
	int ret;

	ret = pulse_feed(id, track);
	if (ret)
		return ret;

	/* We typically want 20ms overlap: usually about a period size, and
	   small enough to be unnoticeable */
	return spd_pa_simple_drain(pulse_id->pa_simple, 20000, NULL);
}

static int pulse_end(AudioID * id)
{
	spd_pulse_id_t *pulse_id = (spd_pulse_id_t *) id;
	if (pulse_id->pa_simple != NULL)
		spd_pa_simple_server_drain(pulse_id->pa_simple);
	return 0;
}

static int pulse_play(AudioID * id, AudioTrack track)
{
	int ret;

	ret = pulse_begin(id, track);
	if (ret)
		return ret;

	ret = pulse_feed_sync(id, track);
	if (ret)
		return ret;

	return pulse_end(id);
}

/* stop the pulse_play() loop */
static int pulse_stop(AudioID * id)
{
	spd_pulse_id_t *pulse_id = (spd_pulse_id_t *) id;

	if (pulse_id->pa_simple != NULL)
		spd_pa_simple_flush(pulse_id->pa_simple);

	return 0;
}

static int pulse_close(AudioID * id)
{
	spd_pulse_id_t *pulse_id = (spd_pulse_id_t *) id;
	pulse_connection_close(pulse_id);
	g_free(pulse_id);
	id = NULL;

	return 0;
}

static int pulse_set_volume(AudioID * id, int volume)
{
	/* TODO */
	return 0;
}

static void pulse_set_loglevel(int level)
{
	if (level) {
		pulse_log_level = level;
	}
}

static char const *pulse_get_playcmd(void)
{
	return pulse_play_cmd;
}

/* Provide the pulse backend. */
static spd_audio_plugin_t pulse_functions = {
	"pulse",
	pulse_open,
	pulse_play,
	pulse_stop,
	pulse_close,
	pulse_set_volume,
	pulse_set_loglevel,
	pulse_get_playcmd,
	pulse_begin,
	pulse_feed_sync,
	pulse_feed_sync_overlap,
	pulse_end,
};

spd_audio_plugin_t *pulse_plugin_get(void)
{
	return &pulse_functions;
}

spd_audio_plugin_t *
    __attribute__ ((weak))
    SPD_AUDIO_PLUGIN_ENTRY(void)
{
	return &pulse_functions;
}

#undef MSG
#undef ERR
