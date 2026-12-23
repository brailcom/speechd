/*
 * pipewire.c -- The Pipewire backend for Speech Dispatcher
 *
 * Copyright (C) 2024 Alberto Tirla <albertotirla@gmail.com>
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
 */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <stdio.h>

#include <pipewire/pipewire.h>
#include <pipewire/thread-loop.h>

#include <spa/param/audio/format-utils.h>
#include <spa/utils/ringbuffer.h>
#include <spa/utils/result.h>
#include <spa/param/props.h>

#include <spd_audio_plugin.h>
#include "../common/common.h"
#include <spa/utils/defs.h>

#include <pthread.h>
#include <pipewire/loop.h>
#include <spa/support/system.h>

// for the buffer size which will be allocated on the heap, to store the samples produced by speech dispatcher and read by pipewire
//  this buffer will be used as backing storage by a ring buffer, which will also insure that the threads are syncronised when reading from and writing to the storage area
#define SAMPLE_BUFFER_SIZE (16 * 1024) // taken from the pipewire ringbuffer example
// latency to request from the graph when AudioPipewireLatency was not passed, in milliseconds
// pipewire rounds the period down to a power of two number of frames: 12 ms gives 512 frames at both 44.1 and 48 kHz, 10 ms would give 256
#define DEFAULT_LATENCY_MS 12
// after an utterance, keep the stream running this long before pausing it, as pipewire-pulse does for speech-dispatcher's pulse streams
#define IDLE_PAUSE_SECONDS 5
// how long the fade-out on a stop takes, as in the pulse backend
#define FADE_OUT_MS 2

// speech dispatcher backend entry point, defined in multiple configurations
#ifdef USE_DLOPEN
#define SPD_AUDIO_PLUGIN_ENTRY spd_audio_plugin_get
#else
#define SPD_AUDIO_PLUGIN_ENTRY spd_pipewire_LTX_spd_audio_plugin_get
#endif

// for properly sending error messages to speech dispatcher's logs
static int32_t pipewire_log_level; // only one per module, accessing this from multiple threads is unsafe, etc etc etc
// the message and error macros are used for the actual logging part
#define message(level, arg, ...)                 \
do {                                             \
    if (level <= pipewire_log_level)             \
    {                                            \
        MSG(level, "pipewire: " arg, ##__VA_ARGS__); \
    }                                            \
} while (0)
#define error(arg, ...) message(0, "pipewire: fatal: " arg, ##__VA_ARGS__)

// Convert between pipewire and speech-dispatcher log levels
static enum spa_log_level spd_to_pw_log_level(int level)
{
    if (level >= 5)
        return SPA_LOG_LEVEL_DEBUG;
    if (level == 4)
        return SPA_LOG_LEVEL_INFO;
    if (level >= 2)
        return SPA_LOG_LEVEL_WARN;
    return SPA_LOG_LEVEL_ERROR;
}

static int pw_to_spd_log_level(enum spa_log_level level)
{
    switch (level)
    {
    case SPA_LOG_LEVEL_ERROR:
        return 1;
    case SPA_LOG_LEVEL_WARN:
        return 2;
    case SPA_LOG_LEVEL_INFO:
        return 4;
    default:
        return 5;
    }
}

static void pipewire_set_log_level(int level)
{
    if (level != 0)
    {
        pipewire_log_level = level;
        pw_log_set_level(spd_to_pw_log_level(pipewire_log_level));
    }
}

// state of the backend, where all components are gathered. This will be allocated on the heap
typedef struct
{
    AudioID id;                    // to comply with the speech dispatcher contract, make the first field of the struct the type expected by the spd callbacks, so that casting from it isn't entirely undefined behaviour
    bool is_running;               // a flag to tell the audio thread that we got stopped by pipewire_stop or similar, and as such the thread should unlock
    struct pw_thread_loop *loop;   // a pipewire loop object which can be used without blocking the main thread, in this case the thread of speech dispatcher
    struct pw_stream *stream;      // this represents an instance of this module, a node of the media graph along with other metadata, which will be linked to the default output device
    struct pw_loop *inner_loop;    // to be able to use pipewire functions without taking the lock too many times, potentially causing an xrun
    struct spa_ringbuffer rb;      // a thread-safe ring buffer implementation which uses atomic operations  to guarantee some semblance of thread safety, therefore it doesn't require a mutex
    char *sample_buffer;           // the heap storage memory which will be backing the atomic ring buffer implementation, it's on the heap because this struct would be transfered across callback functions a lot, and such a large buffer could cause a stack overflow on some hardware architectures
    uint32_t stride;               // the amount of bytes per frame. This is in state because it's computed dynamically, according to each format specifyer
    uint32_t sample_rate;          // the sample rate of the current format, so that we can detect when spd changes the sample rate because of another module
    int bits;                      // the bits per sample of the current format
    enum spa_audio_format format;  // the pw format of the current format
    struct spa_source *idle_timer; // pauses the stream when no utterance followed the last one for IDLE_PAUSE_SECONDS
    bool active;                   // whether the stream is active, only accessed with the loop lock held
    pthread_mutex_t write_lock;    // makes sure that nothing of a stopped utterance is written after the stop
    bool can_fade;                 // whether we know how to fade out the current format
    uint32_t fade_bytes;           // the length of a fade-out
    uint32_t stop_index;           // where the stopped utterance ends in the ring buffer
    uint32_t stops_requested;      // incremented by pipewire_stop, for on_process to notice
    uint32_t stops_done;           // the last stop on_process took care of
    uint32_t cycle_bytes;          // how many bytes the graph took in its last cycle, stored by on_process and read by the feeding thread
    int32_t eventfd_number;        // used in on_process to signal the thread where pipewire_play is running that the ringbuffer has been drained to the point where playback either finished or is in progress, but for sure to the point where we could push more audio, because our side of the buffer at least is drained
} module_state;

static void forward_logtv(void *object, enum spa_log_level level, const struct spa_log_topic *topic, const char *file, int line, const char *func, const char *fmt, va_list args)
{
    char *text;
    if (vasprintf(&text, fmt, args) < 0)
        return;
    message(pw_to_spd_log_level(level), "%s:%d(%s): %s", file, line, func, text);
    free(text);
}

static void forward_logt(void *object, enum spa_log_level level, const struct spa_log_topic *topic, const char *file, int line, const char *func, const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    forward_logtv(object, level, topic, file, line, func, fmt, args);
    va_end(args);
}

static void forward_logv(void *object, enum spa_log_level level, const char *file, int line, const char *func, const char *fmt, va_list args)
{
    forward_logtv(object, level, NULL, file, line, func, fmt, args);
}

static void forward_log(void *object, enum spa_log_level level, const char *file, int line, const char *func, const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    forward_logtv(object, level, NULL, file, line, func, fmt, args);
    va_end(args);
}

static const struct spa_log_methods forward_log_methods = {
    SPA_VERSION_LOG_METHODS,
    .log = forward_log,
    .logv = forward_logv,
    .logt = forward_logt,
    .logtv = forward_logtv,
};

static struct spa_log forward_log_interface = {
    .iface = SPA_INTERFACE_INIT(SPA_TYPE_INTERFACE_Log, SPA_VERSION_LOG, &forward_log_methods, NULL),
    .level = SPA_LOG_LEVEL_ERROR,
};

// pipewire on_process callback
// this function would be called each time the server requests data from us
static void on_process(void *userdata)
{
    module_state *state = (module_state *)userdata;
    // a lot of the code below has been taken from the playing a tone pipewire tutorial, see the pipewire documentation for more details

    struct pw_buffer *b;
    struct spa_buffer *buf;
    void *destination_memory; // where we end up writing to, after reading from the ringbuffer
    uint32_t read_index, available_for_loading, must_load_with_silence;
    int32_t available_bytes_in_speech_dispatcher_buffer, total_number_of_bytes_in_pipewire_buffer;
    message(5, "entering on_process callback");
    if ((b = pw_stream_dequeue_buffer(state->stream)) == NULL)
    {
        error("out of buffers. Aborting");
        abort();
    }
    buf = b->buffer;
    // pipewire's buffers are mapped directly from the server to the client
    // As such, if the memory we're given doesn't exist, we have to abort imediately, because doing otherwise most certainly would lead to undefined behaviour
    if ((destination_memory = buf->datas[0].data) == NULL)
    {
        error("out of shared memory blocks. Aborting");
        abort();
    }
    // in the process callback, we take the samples from the ring buffer we used in the pipewire_play function and send it to pipewire for playback
    // this will be done using the following two step algorithm:
    // we first get the read index of the ringbuffer, which also returns the amount available in there
    // if we have enough data in the ringbuffer, aka if the read index isn't less than requested, then we load all of it at once in pipewire
    // however, if the remainder between the filled part of the buffer and the value of requested is greater than 0, then we fill that part of the buffer with silence, while taking everything else, hoping we will have more samples next time
    available_bytes_in_speech_dispatcher_buffer = spa_ringbuffer_get_read_index(&state->rb, &read_index);
    message(4, "we have %i bytes in the spd ringbuffer", available_bytes_in_speech_dispatcher_buffer);
    total_number_of_bytes_in_pipewire_buffer = buf->datas[0].maxsize; // how many samples, in bytes, of audio are in this chunk. Technically, requested itself could be used, but this is done instead to avoid some very rare, but important, edge cases, for example buggy hardware drivers which don't probe the card correctly, so on_process gets called very often, with a value of requested_samples greater than what pipewire could allocate, in maxsize
// if our pipewire is new enough, we know exactly how many samples to push, given through the value of the requested field, from the structure returned when we dequeue a buffer for filling
#if PW_CHECK_VERSION(0, 3, 49)
    if (b->requested > 0)
    {
        total_number_of_bytes_in_pipewire_buffer = SPA_MIN(total_number_of_bytes_in_pipewire_buffer, b->requested * state->stride); // because this value is given in frames/samples, and we want bytes
    }
// otherwise however, we have no idea how much we should push, so we push as much as we have in the ring buffer, making sure we don't push more than maxsize. If that ends up being less than what would have been requested if we had access to that, we have no choice but to underrun
#else
    total_number_of_bytes_in_pipewire_buffer = SPA_MIN(available_bytes_in_speech_dispatcher_buffer, total_number_of_bytes_in_pipewire_buffer);
#endif
    message(4, "we should fill %i/%i bytes in the pipewire provided buffer", total_number_of_bytes_in_pipewire_buffer, buf->datas[0].maxsize);
    // on a stop, fade out the old utterance and skip the rest of it, the next one can follow right away
    uint32_t faded = 0;
    uint32_t stops = __atomic_load_n(&state->stops_requested, __ATOMIC_ACQUIRE);
    if (stops != state->stops_done)
    {
        int32_t old = __atomic_load_n(&state->stop_index, __ATOMIC_RELAXED) - read_index;
        // more may have been written since we looked
        available_bytes_in_speech_dispatcher_buffer = spa_ringbuffer_get_read_index(&state->rb, &read_index);
        if (old > 0)
        {
            faded = SPA_MIN(SPA_MIN((uint32_t)old, state->fade_bytes), (uint32_t)total_number_of_bytes_in_pipewire_buffer);
            faded -= faded % state->stride;
            spa_ringbuffer_read_data(&state->rb, state->sample_buffer, SAMPLE_BUFFER_SIZE, read_index % SAMPLE_BUFFER_SIZE, destination_memory, faded);
            spd_audio_fade_out(destination_memory, state->bits, state->id.format, faded / state->stride, state->stride / (state->bits / 8));
            memset(destination_memory + faded, 0, total_number_of_bytes_in_pipewire_buffer - faded);
            read_index += old;
            available_bytes_in_speech_dispatcher_buffer -= old;
            spa_ringbuffer_read_update(&state->rb, read_index);
        }
        state->stops_done = stops;
        message(4, "faded out %u bytes for a stop", faded);
    }
    // the feeding thread needs this to know how much the next cycle will take
    __atomic_store_n(&state->cycle_bytes, total_number_of_bytes_in_pipewire_buffer, __ATOMIC_RELAXED);
    // if there's something to be read from the ring buffer at this time, we do so now
    if (available_bytes_in_speech_dispatcher_buffer > 0)
    {
        available_for_loading = SPA_MIN(available_bytes_in_speech_dispatcher_buffer, total_number_of_bytes_in_pipewire_buffer - (int32_t)faded);
        message(4, "we can load %i bytes for now", available_for_loading);
    }
    else
    {
        available_for_loading = 0;
        message(4, "nothing to be loaded");
    }
    if (available_for_loading > 0)
    {
        message(4, "copying data from spd ringbuffer to pipewire");
        spa_ringbuffer_read_data(&state->rb, state->sample_buffer, SAMPLE_BUFFER_SIZE, read_index % SAMPLE_BUFFER_SIZE, destination_memory + faded, available_for_loading);
        spa_ringbuffer_read_update(&state->rb, read_index + available_for_loading);
    }
// if the required pipewire version doesn't match for requested to be available, we may have had plenty more time to buffer some more data, and instead we fill the whole buffer, while reading everything from the ringbuffer prematurely
#if PW_CHECK_VERSION(0, 3, 49)
    if (b->requested > 0)
    {
        // if there's anything else to fill and the ring buffer doesn't contain enough at this point, fill the difference with silence
        must_load_with_silence = total_number_of_bytes_in_pipewire_buffer - faded - available_for_loading;
        if (must_load_with_silence > 0)
        {
            message(4, "not enough bytes to load from spd buffer, must fill %i bytes with silence", must_load_with_silence);
            memset(destination_memory + faded + available_for_loading, 0, must_load_with_silence);
        }
    }
#endif
    // now, we should have most of the data ready, we fill in some metadata and push the buffer object to pipewire
    buf->datas[0].chunk->offset = 0;
    buf->datas[0].chunk->size = total_number_of_bytes_in_pipewire_buffer;
    buf->datas[0].chunk->stride = state->stride;
    pw_stream_queue_buffer(state->stream, b);
    message(4, "buffer enqueued");
    // signal to the main thread that data can be written again, make sure it's woken only once
    message(4, "waking up audio thread");
    spa_system_eventfd_write(state->inner_loop->system, state->eventfd_number, 1);
}

static void on_state_changed(void *userdata, enum pw_stream_state old, enum pw_stream_state new_state, const char *error_message)
{
    message(4, "stream state changed from %s to %s", pw_stream_state_as_string(old), pw_stream_state_as_string(new_state));
    if (new_state == PW_STREAM_STATE_ERROR)
        error("stream error: %s", error_message ? error_message : "unknown error");
    else if (new_state == PW_STREAM_STATE_UNCONNECTED && old != PW_STREAM_STATE_UNCONNECTED)
        message(3, "stream got disconnected from the pipewire daemon");
}

// pipewire internal: structure describing what kind of events we subscribe to
static const struct pw_stream_events stream_events = {
    PW_VERSION_STREAM_EVENTS,
    .state_changed = on_state_changed,
    .process = on_process,
};

// runs in the loop thread with the lock held: nothing was played for a while, so stop asking the graph for data
// an active stream keeps the graph, and with it the device, running at the requested latency even while it only produces silence
static void on_idle_timeout(void *userdata, uint64_t expirations)
{
    module_state *state = (module_state *)userdata;
    if (state->active)
    {
        message(4, "no speech for %d seconds, pausing the stream", IDLE_PAUSE_SECONDS);
        pw_stream_set_active(state->stream, false);
        state->active = false;
    }
}

// open a pipewire connection and initialize a non-blocking main loop
// pars[1] contains the name of the sink
// pars[6] contains the latency to request, in milliseconds (AudioPipewireLatency); 0 requests none
static AudioID *pipewire_open(void **pars)
{
    module_state *state = (module_state *)malloc(sizeof(module_state));
    struct pw_properties *props;
    int latency_ms = DEFAULT_LATENCY_MS;
    // forward all pipewire messages to log
    pw_log_set(&forward_log_interface);
    pipewire_set_log_level(3);
    message(3, "initialising pipewire output");
    pw_init(0, NULL);
    // initialise the main loop, and then get the inner loop from it, so that locks are kept from the most often contended path as much as possible
    state->loop = pw_thread_loop_new("pipewire audio thread", NULL);
    state->inner_loop = pw_thread_loop_get_loop(state->loop);
    // the ring buffer and its backing memory
    // FIXME: what if on_process is in the middle of reading rb?
    state->rb = SPA_RINGBUFFER_INIT();
    state->sample_buffer = malloc(SAMPLE_BUFFER_SIZE);
    // initialise the event file descriptor and the stream
    props = pw_properties_new(PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Playback", PW_KEY_MEDIA_ROLE, "Accessibility", NULL);
    // without a latency request the graph runs at its default period, typically 1024 frames (21 ms at 48 kHz), and the longer the period, the later an utterance starts
    if (pars[6] != NULL)
        latency_ms = atoi(pars[6]);
    if (latency_ms > 0)
    {
        pw_properties_setf(props, PW_KEY_NODE_LATENCY, "%d/1000", latency_ms);
        message(3, "requesting a latency of %d ms", latency_ms);
    }
    state->stream = pw_stream_new_simple(state->inner_loop, pars[1], props, &stream_events, state);
    if (!state->stream)
	return NULL;
    if ((state->eventfd_number = spa_system_eventfd_create(state->inner_loop->system, SPA_FD_CLOEXEC)) < 0)
    {
        error("cannot create event file descriptor");
        abort();
    }
    // set our flag to true
    state->is_running = true;
    pthread_mutex_init(&state->write_lock, NULL);
    state->bits = 0;
    state->format = SPA_AUDIO_FORMAT_UNKNOWN;
    state->can_fade = false;
    state->fade_bytes = 0;
    state->stop_index = 0;
    state->stops_requested = 0;
    state->stops_done = 0;
    // the stream starts active when it gets connected
    state->active = true;
    state->cycle_bytes = 0;
    if ((state->idle_timer = pw_loop_add_timer(state->inner_loop, on_idle_timeout, state)) == NULL)
    {
        error("cannot create the idle timer");
        abort();
    }
    // set sample rate to 0, to then be able to check if this is the first time pipewire_begin has been called. We explicitly set this to 0 as a sentinel value of sorts, because we can't rely on uninitialised memory, as that's unpredictable
    state->sample_rate = 0;
    message(3, "basic soundsystem initialisation completed");
    // start the threaded loop
    pw_thread_loop_start(state->loop);
    return (AudioID *)state;
}

// configure a pipewire stream for the given speech dispatcher configuration and then prepare loop for playback
static int pipewire_begin(AudioID *id, AudioTrack track)
{
    module_state *state = (module_state *)id;
    const struct spa_pod *params;
    uint8_t buffer[1024];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
    enum spa_audio_format format;
    message(4, "entering per-utterance configuration procedure");

    state->stride = track.num_channels * track.bits / 8;
    if (track.bits == 16)
    {
        switch (state->id.format)
        {
        case SPD_AUDIO_LE:
            format = SPA_AUDIO_FORMAT_S16_LE;
            message(4, "audio format is signed 16 bits, little endian");
            break;
        case SPD_AUDIO_BE:
            format = SPA_AUDIO_FORMAT_S16_BE;
            message(4, "audio format is signed 16 bits, big endian");
            break;
        default:
            error("invalid audio format specifier");
            return -1;
        }
    }
    else if (track.bits == 8)
    {
        format = SPA_AUDIO_FORMAT_S8;
        message(4, "audio format is signed 8 bits");
    }
    else
    {
        error("invalid audio format specifier");
        return -1;
    }

    message(4, "current stride is: %i", state->stride);
    message(4, "the sample rate provided by the module is: %i", track.sample_rate);
    // is this the first time this function is called? then our sentinel value must still be there
    if (state->sample_rate == 0)
    {
        state->sample_rate = track.sample_rate;
    }
    // if we went here before and we got a new rate from spd, aka a new module with a different sample rate or format connected
    else if (state->sample_rate != 0 && (state->sample_rate != track.sample_rate || state->format != format))
    {
        // then we disconnect the stream, letting the rest of the function reconnect it with the new values, since format was computed before
        message(4, "backend initialised with different sample rate, another module connecting?");
        message(4, "disconnecting the old stream now");
        pthread_mutex_lock(&state->write_lock);
        pw_thread_loop_lock(state->loop);
        pw_stream_disconnect(state->stream);
        if (state->stops_done != state->stops_requested)
        {
            // on_process did not get to drop the stopped utterance
            state->rb = SPA_RINGBUFFER_INIT();
            state->stops_done = state->stops_requested;
        }
        pw_thread_loop_unlock(state->loop);
        pthread_mutex_unlock(&state->write_lock);
        // but don't forget to update the value of sample rate we cache, for next time
        state->sample_rate = track.sample_rate;
    }
    // otherwise, we went here before, but we got an identical sample rate, so this must be a new utterance begun by the same module. In that case, log that and do nothing more
    else
    {
        message(4, "new utterance from the same configuration, no action taken");
        // nothing to do here, so get out
        return 0;
    }
    params = spa_format_audio_raw_build(&b, SPA_PARAM_EnumFormat, &SPA_AUDIO_INFO_RAW_INIT(.format = format, .channels = track.num_channels, .rate = state->sample_rate));
    message(4, "connecting pipewire stream");
    pw_thread_loop_lock(state->loop);
    state->bits = track.bits;
    state->format = format;
    state->can_fade = spd_audio_can_fade(state->bits, state->id.format);
    state->fade_bytes = track.sample_rate * FADE_OUT_MS / 1000 * state->stride;
    int res = pw_stream_connect(state->stream, PW_DIRECTION_OUTPUT, PW_ID_ANY, PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS, &params, 1);
    if (res < 0)
    {
        const char *stream_error = NULL;
        pw_stream_get_state(state->stream, &stream_error);
        // the error string belongs to the stream, so print it before releasing the lock
        error("cannot connect stream: %s (%s)", spa_strerror(res), stream_error ? stream_error : "no details from pipewire");
        pw_thread_loop_unlock(state->loop);
        // forget the sample rate, so that the next call tries to connect again
        state->sample_rate = 0;
        return -1;
    }

    // The default quality 4 makes espeak-ng's output notably lame
    int quality = 10;
    struct spa_pod_frame f[2];
    spa_pod_builder_push_object(&b, &f[0], SPA_TYPE_OBJECT_Props, SPA_PARAM_Props);
    spa_pod_builder_prop(&b, SPA_PROP_params, 0);
    spa_pod_builder_push_struct(&b, &f[1]);
    spa_pod_builder_string(&b, "resample.quality");
    spa_pod_builder_int(&b, quality);
    spa_pod_builder_pop(&b, &f[1]);
    params = spa_pod_builder_pop(&b, &f[0]);
    if (pw_stream_set_param(state->stream, SPA_PARAM_Props, params) != 0)
	error("could not set quality");
    else
	message(4, "quality set to %d", quality);

    pw_thread_loop_unlock(state->loop);
    message(4, "stream connecting successful");
    return 0;
}

static int pipewire_feed_sync_overlap(AudioID *id, AudioTrack track)
{
    module_state *state = (module_state *)id;
    uint32_t write_index, fill_quantity, room_left_in_buffer = 0, track_buffer_size;
    uint64_t dummy; // used to read from the event file descriptor. We don't use this for anything, at the moment.
    uint8_t *samples_buffer_copy = (uint8_t *)track.samples;
    // if the stream has been deactivated because of a pipewire_stop call or after being idle, we activate it
    pw_thread_loop_lock(state->loop);
    // more speech is coming, so do not pause
    pw_loop_update_timer(state->inner_loop, state->idle_timer, NULL, NULL, false);
    state->is_running = true;
    if (! state->active)
    {
	message(4, "stream is paused, starting");
	state->active = true;
	pw_stream_set_active(state->stream, true);
    }
    pw_thread_loop_unlock(state->loop);
    track_buffer_size = track.num_samples * state->stride; // we want bytes, not frames
    // as long as we have samples in the buffer sent by speech dispatcher, we loop, blocking spd from calling us till the audio system played what we loaded in it
    while (track_buffer_size > 0)
    {
        message(5, "still have samples in the spd buffer");
        // drainage spinlock!
        // we wait till fill_quantity is not empty after this thread can continue, aka after on_process updated that ringbuffer index with what it managed to play, so that we have some room in the buffer to fill from what's remaining of what was given to us by speech dispatcher
        while (true)
        {
            // we generally spend a lot of time waiting for this to happen, enough so that there can be something interrupting us, for example, speech dispatcher deciding that another piece of audio must have priority, while we're blocked in here. So, we check, each iteration of this loop, if  we were stopped by something, upon which we imediately return
            if (! state->is_running)
                return 0;
            // how much of the buffer was actually filled and not played yet by on_process
            fill_quantity = spa_ringbuffer_get_write_index(&state->rb, &write_index);
            // see if there's some room in the buffer, if so, stop locking
            room_left_in_buffer = SAMPLE_BUFFER_SIZE - fill_quantity;
            if (room_left_in_buffer > 0)
            {
                // then we have room in the buffer, so stop locking our thread
                message(4, "we have %i bytes of free room in buffer, stop locking", room_left_in_buffer);
                break;
            }
            // otherwise, to not starve a cpu core of resources, we suspend our spinning until something, in this case on_process, wakes us up
            message(4, "no space, waiting for wakeup");
            spa_system_eventfd_read(state->inner_loop->system, state->eventfd_number, &dummy);
        }
        // we write the amount of samples we can at this time without overflowing the buffer, to the memory area represented by the amount of room that's free after the last on_process call, to then be enqueued by pipewire
        // we assume speech-dispatcher gives us the correct number of bytes for the format it chose, enough for this chunk. If that's not the case, there's not much we could do besides reading uninitialized memory or an incomplete chunk, unfortunately
        // in case we produced more audio than the available room in the buffer that got freed by on_process, we only push what we can, otherwise we would scramble existing audio samples
        room_left_in_buffer = SPA_MIN(track_buffer_size, room_left_in_buffer);
        // everything has been accounted for, so write the first batch of data, keeping into account that we can't overflow the initially allocated block for the buffer, represented by SAMPLE_BUFFER_SIZE
        message(4, "writing %i bytes to speech-dispatcher buffer", room_left_in_buffer);
        pthread_mutex_lock(&state->write_lock);
        if (state->is_running == false)
        {
            pthread_mutex_unlock(&state->write_lock);
            return 0;
        }
        spa_ringbuffer_write_data(&state->rb, state->sample_buffer, SAMPLE_BUFFER_SIZE, write_index % SAMPLE_BUFFER_SIZE, samples_buffer_copy, room_left_in_buffer);
        // subtract from the total buffer what we were already able to write, in order to indicate that we played some of the initial capacity of the buffer by queueing it to on_process
        track_buffer_size -= room_left_in_buffer;
        // now, we update the write index to account for the chunk of samples we just wrote
        spa_ringbuffer_write_update(&state->rb, write_index + room_left_in_buffer);
        pthread_mutex_unlock(&state->write_lock);
        // advance our pointer by how much we were able to free by playing it
        samples_buffer_copy += room_left_in_buffer;
        message(4, "write completed");
    }
    // because this is feed_sync_overlap, we return a bit before the ringbuffer runs dry, so that the next track can follow without a gap
    // on_process takes a whole graph cycle at once, so keep at least that much, plus 10 ms of margin
    fill_quantity = spa_ringbuffer_get_write_index(&state->rb, &write_index);
    while (fill_quantity >= __atomic_load_n(&state->cycle_bytes, __ATOMIC_RELAXED) + track.sample_rate * state->stride * 10 / 1000)
    {
        if (state->is_running == false)
            return 0;
        spa_system_eventfd_read(state->inner_loop->system, state->eventfd_number, &dummy);
        fill_quantity = spa_ringbuffer_get_write_index(&state->rb, &write_index);
    }
    message(4, "buffer drained from spd side, nothing else to do");
    return 0;
}

// the utterance has been handed to the stream: pause it unless another one follows soon
static int pipewire_end(AudioID *id)
{
    module_state *state = (module_state *)id;
    struct timespec timeout = { .tv_sec = IDLE_PAUSE_SECONDS, .tv_nsec = 0 };
    pw_thread_loop_lock(state->loop);
    pw_loop_update_timer(state->inner_loop, state->idle_timer, &timeout, NULL, false);
    pw_thread_loop_unlock(state->loop);
    return 0;
}

static int pipewire_stop(AudioID *id)
{
    module_state *state = (module_state *)id;
    struct timespec timeout = { .tv_sec = IDLE_PAUSE_SECONDS, .tv_nsec = 0 };
    uint32_t write_index;
    message(4, "stopping audio playback");
    pthread_mutex_lock(&state->write_lock);
    pw_thread_loop_lock(state->loop);
    // unset the running flag
    state->is_running = false;
    if (state->active && state->can_fade)
    {
        // flushing the stream would cut the audio off mid-wave, which clicks, so let on_process fade it out
        // the stream keeps running, for the next utterance to start quickly, and gets paused if there is none
        spa_ringbuffer_get_write_index(&state->rb, &write_index);
        __atomic_store_n(&state->stop_index, write_index, __ATOMIC_RELAXED);
        __atomic_add_fetch(&state->stops_requested, 1, __ATOMIC_RELEASE);
        pw_loop_update_timer(state->inner_loop, state->idle_timer, &timeout, NULL, false);
    }
    else
    {
        pw_stream_flush(state->stream, false);
        pw_loop_update_timer(state->inner_loop, state->idle_timer, NULL, NULL, false);
        pw_stream_set_active(state->stream, false);
        state->active = false;
        // empty the ringbuffer, to make sure we don't play garbage next time, or that we play unnecesary silence
        state->rb = SPA_RINGBUFFER_INIT();
        state->stops_done = state->stops_requested;
    }
    pw_thread_loop_unlock(state->loop);
    pthread_mutex_unlock(&state->write_lock);
    // from here too, we must wake the audio thread, so that the locking loop can be aware of our flag change and terminate as a consequnce
    message(4, "waking up audio thread");
    spa_system_eventfd_write(state->inner_loop->system, state->eventfd_number, 1);
    // all done, quit
    message(4, "all done");
    return 0;
}

static int pipewire_set_volume(AudioID *id, int volume)
{
    module_state *state = (module_state *)id;
    message(3, "setting audio stream volume to %i", volume);
        // because volume is given to us in the range -100, 100 and pipewire requests a floating point number between 0 and 1, we have to normalize it first
    int min_value = -100;
    int max_value = 100;
    float normalized = (float)(volume - min_value) / (max_value - min_value);
    // use that normalized value to set the volume
    pw_thread_loop_lock(state->loop);
    pw_stream_set_control(state->stream, SPA_PROP_volume, 1, &normalized, 0);
    pw_thread_loop_unlock(state->loop);
    return 0;
}

// this function is responsible for cleanning up all the memory used by all the objects collected by the module_state structure
// if any memory leaks appear, this is the place to look for, or if this is never called, why it's never called is yet another mystery which should be resolved
static int pipewire_close(AudioID *id)
{
    module_state *state = (module_state *)id;
    message(3, "cleanning up resources");
    // unlink and disconnect the stream
    // but make sure the loop doesn't continue to call on_process, so we lock the loop while doing this
    pw_thread_loop_lock(state->loop);
    pw_loop_destroy_source(state->inner_loop, state->idle_timer);
    pw_stream_disconnect(state->stream);
    pw_stream_destroy(state->stream);
    pw_thread_loop_unlock(state->loop);
    // now that the stream is destroyed, we can kill the loop
    pw_thread_loop_stop(state->loop);
    pw_thread_loop_destroy(state->loop);
    // free the memory allocated by the sample buffer used to hold samples between pipewire and speech-dispatcher
    free(state->sample_buffer);
    pthread_mutex_destroy(&state->write_lock);
    // uninitialize pipewire
    pw_deinit();
    // free the module state structure itself, since it was allocated on the heap at the beginning of pipewire_open
    free(state);
    message(3, "all resources are cleanned up");
    // if there are any more memory leaks past this point, then I forgot to free something, and I have no idea what. If you recently made memory allocation changes in this module, or if you added another heap allocated value, make sure you free it here, in the appropriate order, aka don't free the state structure before you free all of its members
    return 0;
}

// set the play command for the pipewire backend
static const char *pipewire_get_play_command()
{
    return "pw-play -";
}

static spd_audio_plugin_t pipewire_exports = {
    .name = "pipewire",
    .open = pipewire_open,
    .begin = pipewire_begin,
    .close = pipewire_close,
    .stop = pipewire_stop,
    .feed_sync_overlap = pipewire_feed_sync_overlap,
    .end = pipewire_end,
    .get_playcmd = pipewire_get_play_command,
    .set_volume = pipewire_set_volume,
    .set_loglevel = pipewire_set_log_level
};

spd_audio_plugin_t *pipewire_plugin_get(void)
{
    return &pipewire_exports;
}

spd_audio_plugin_t *__attribute__((weak))
SPD_AUDIO_PLUGIN_ENTRY(void)
{
    return &pipewire_exports;
}
