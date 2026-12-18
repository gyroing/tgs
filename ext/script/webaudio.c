/*
 * Native PCM audio output sink for Web Audio API (AudioContext) in QuickJS.
 * Uses PulseAudio (libpulse-simple), ALSA, or silent mode (SOIE_AUDIO=none).
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#define _POSIX_C_SOURCE 200809L
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <pthread.h>
#include <quickjs.h>

#if !defined(SOIE_AUDIO_PULSE) && !defined(SOIE_AUDIO_ALSA) && !defined(SOIE_AUDIO_NONE)
#define SOIE_AUDIO_NONE 1
#endif

#if defined(SOIE_AUDIO_PULSE)
#include <pulse/simple.h>
#include <pulse/error.h>
#elif defined(SOIE_AUDIO_ALSA)
#include <alsa/asoundlib.h>
#endif

#define WA_MAX_STREAMS 16
#define WA_CHUNK_FRAMES 512

struct wa_stream {
	int used;
	JSContext *js;
	int rate;
	int channels;
	int closing;
	int suspended;
	int has_thread;
	pthread_t thread;
	pthread_mutex_t mu;
	pthread_cond_t cv;

	int16_t *ring;		/* stereo interleaved: ring_cap * 2 samples */
	size_t ring_cap;	/* capacity in frames */
	size_t rpos;		/* read index in frames */
	size_t wpos;		/* write index in frames */
	size_t count;		/* queued frames */

#if defined(SOIE_AUDIO_PULSE)
	pa_simple *pa;
#elif defined(SOIE_AUDIO_ALSA)
	snd_pcm_t *pcm;
#endif
};

static struct wa_stream g_streams[WA_MAX_STREAMS];
static pthread_mutex_t g_wa_lock = PTHREAD_MUTEX_INITIALIZER;

static int16_t float_to_s16(float v)
{
	if (!(v == v))	/* NaN */
		return 0;
	if (v > 1.0f)
		v = 1.0f;
	else if (v < -1.0f)
		v = -1.0f;
	return (int16_t)(v * 32767.0f);
}

static void *wa_writer_thread(void *arg)
{
	struct wa_stream *st = arg;
	int16_t chunk[WA_CHUNK_FRAMES * 2];

	for (;;) {
		size_t take, first, second;

		pthread_mutex_lock(&st->mu);
		while (!st->closing && (st->suspended || st->count == 0))
			pthread_cond_wait(&st->cv, &st->mu);
		if (st->closing) {
			pthread_mutex_unlock(&st->mu);
			break;
		}
		take = st->count < WA_CHUNK_FRAMES ? st->count : WA_CHUNK_FRAMES;
		first = st->ring_cap - st->rpos;
		if (first > take)
			first = take;
		memcpy(chunk, st->ring + st->rpos * 2, first * 2 * sizeof(int16_t));
		second = take - first;
		if (second > 0)
			memcpy(chunk + first * 2, st->ring, second * 2 * sizeof(int16_t));
		st->rpos = (st->rpos + take) % st->ring_cap;
		st->count -= take;
		pthread_mutex_unlock(&st->mu);

#if defined(SOIE_AUDIO_PULSE)
		if (st->pa) {
			int err = 0;
			if (pa_simple_write(st->pa, chunk, take * 4, &err) < 0)
				break;
		}
#elif defined(SOIE_AUDIO_ALSA)
		if (st->pcm) {
			size_t off = 0;
			while (off < take && !st->closing) {
				snd_pcm_sframes_t n = snd_pcm_writei(st->pcm,
					chunk + off * 2, take - off);
				if (n < 0) {
					n = snd_pcm_recover(st->pcm, (int)n, 1);
					if (n < 0)
						break;
				} else {
					off += (size_t)n;
				}
			}
		}
#else
		(void)chunk;
#endif
	}
	return NULL;
}

static void wa_close_slot(int idx)
{
	struct wa_stream *st;

	if (idx < 0 || idx >= WA_MAX_STREAMS)
		return;
	st = &g_streams[idx];
	if (!st->used)
		return;

	if (st->has_thread) {
		pthread_mutex_lock(&st->mu);
		st->closing = 1;
		pthread_cond_signal(&st->cv);
		pthread_mutex_unlock(&st->mu);
		pthread_join(st->thread, NULL);
		st->has_thread = 0;
	}

#if defined(SOIE_AUDIO_PULSE)
	if (st->pa) {
		pa_simple_free(st->pa);
		st->pa = NULL;
	}
#elif defined(SOIE_AUDIO_ALSA)
	if (st->pcm) {
		snd_pcm_close(st->pcm);
		st->pcm = NULL;
	}
#endif
	free(st->ring);
	st->ring = NULL;
	pthread_cond_destroy(&st->cv);
	pthread_mutex_destroy(&st->mu);
	st->used = 0;
	st->js = NULL;
}

void soie_webaudio_cleanup_ctx(JSContext *js)
{
	int i;

	pthread_mutex_lock(&g_wa_lock);
	for (i = 0; i < WA_MAX_STREAMS; i++) {
		if (g_streams[i].used && g_streams[i].js == js)
			wa_close_slot(i);
	}
	pthread_mutex_unlock(&g_wa_lock);
}

static JSValue n_audio_open(JSContext *js, JSValueConst this_val, int argc,
	JSValueConst *argv)
{
	const char *env = getenv("SOIE_AUDIO");
	int32_t rate = 44100, channels = 2;
	int i, slot = -1;
	struct wa_stream *st;

	(void)this_val;
	if (argc > 0 && JS_ToInt32(js, &rate, argv[0]))
		return JS_EXCEPTION;
	if (argc > 1 && JS_ToInt32(js, &channels, argv[1]))
		return JS_EXCEPTION;
	if (rate < 8000) rate = 8000;
	if (rate > 192000) rate = 192000;
	if (channels < 1) channels = 1;
	if (channels > 2) channels = 2;

	if (env && !strcmp(env, "none"))
		return JS_NewInt32(js, 0);

#if defined(SOIE_AUDIO_NONE)
	return JS_NewInt32(js, 0);
#else
	pthread_mutex_lock(&g_wa_lock);
	for (i = 0; i < WA_MAX_STREAMS; i++) {
		if (!g_streams[i].used) {
			slot = i;
			break;
		}
	}
	if (slot < 0) {
		pthread_mutex_unlock(&g_wa_lock);
		return JS_NewInt32(js, 0);
	}
	st = &g_streams[slot];
	memset(st, 0, sizeof(*st));
	st->used = 1;
	st->js = js;
	st->rate = rate;
	st->channels = 2;
	st->ring_cap = (size_t)(rate / 2);	/* 500 ms buffer */
	if (st->ring_cap < 4096)
		st->ring_cap = 4096;
	st->ring = calloc(st->ring_cap * 2, sizeof(int16_t));
	pthread_mutex_init(&st->mu, NULL);
	pthread_cond_init(&st->cv, NULL);
	if (!st->ring) {
		wa_close_slot(slot);
		pthread_mutex_unlock(&g_wa_lock);
		return JS_NewInt32(js, 0);
	}

#if defined(SOIE_AUDIO_PULSE)
	{
		pa_sample_spec ss;
		pa_buffer_attr ba;
		int perr = 0;

		ss.format = PA_SAMPLE_S16LE;
		ss.rate = (uint32_t)rate;
		ss.channels = 2;
		ba.maxlength = (uint32_t)-1;
		ba.tlength = (uint32_t)rate * 4u / 16u;	/* ~62 ms target latency */
		ba.prebuf = (uint32_t)-1;
		ba.minreq = (uint32_t)-1;
		ba.fragsize = (uint32_t)-1;
		st->pa = pa_simple_new(NULL, "tgs", PA_STREAM_PLAYBACK,
			(env && *env) ? env : NULL, "webaudio", &ss, NULL, &ba, &perr);
		if (!st->pa) {
			wa_close_slot(slot);
			pthread_mutex_unlock(&g_wa_lock);
			return JS_NewInt32(js, 0);
		}
	}
#elif defined(SOIE_AUDIO_ALSA)
	if (snd_pcm_open(&st->pcm, (env && *env) ? env : "default",
	    SND_PCM_STREAM_PLAYBACK, 0) < 0) {
		st->pcm = NULL;
		wa_close_slot(slot);
		pthread_mutex_unlock(&g_wa_lock);
		return JS_NewInt32(js, 0);
	}
	if (snd_pcm_set_params(st->pcm, SND_PCM_FORMAT_S16,
	    SND_PCM_ACCESS_RW_INTERLEAVED, 2, (unsigned)rate, 1, 60000) < 0) {
		wa_close_slot(slot);
		pthread_mutex_unlock(&g_wa_lock);
		return JS_NewInt32(js, 0);
	}
#endif

	if (pthread_create(&st->thread, NULL, wa_writer_thread, st) != 0) {
		wa_close_slot(slot);
		pthread_mutex_unlock(&g_wa_lock);
		return JS_NewInt32(js, 0);
	}
	st->has_thread = 1;
	pthread_mutex_unlock(&g_wa_lock);
	return JS_NewInt32(js, slot + 1);
#endif
}

static const float *get_f32_view(JSContext *js, JSValueConst val,
	size_t *out_len, JSValue *out_ab)
{
	size_t boff = 0, blen = 0, bpe = 0, ab_len = 0;
	uint8_t *ptr;
	JSValue ab;

	*out_ab = JS_UNDEFINED;
	*out_len = 0;
	if (JS_IsNull(val) || JS_IsUndefined(val))
		return NULL;
	ab = JS_GetTypedArrayBuffer(js, val, &boff, &blen, &bpe);
	if (JS_IsException(ab)) {
		JS_FreeValue(js, JS_GetException(js));
		return NULL;
	}
	if (bpe != sizeof(float)) {
		JS_FreeValue(js, ab);
		return NULL;
	}
	ptr = JS_GetArrayBuffer(js, &ab_len, ab);
	if (!ptr || boff + blen > ab_len) {
		JS_FreeValue(js, ab);
		return NULL;
	}
	*out_ab = ab;
	*out_len = blen / sizeof(float);
	return (const float *)(ptr + boff);
}

static JSValue n_audio_write(JSContext *js, JSValueConst this_val, int argc,
	JSValueConst *argv)
{
	int32_t id = 0, req_frames = 0;
	size_t l_len = 0, r_len = 0, frames, space, i;
	JSValue l_ab = JS_UNDEFINED, r_ab = JS_UNDEFINED;
	const float *lp, *rp;
	struct wa_stream *st;

	(void)this_val;
	if (argc < 2 || JS_ToInt32(js, &id, argv[0]))
		return JS_EXCEPTION;
	if (id <= 0 || id > WA_MAX_STREAMS)
		return JS_NewInt32(js, 0);
	lp = get_f32_view(js, argv[1], &l_len, &l_ab);
	if (!lp || l_len == 0) {
		JS_FreeValue(js, l_ab);
		return JS_NewInt32(js, 0);
	}
	rp = argc > 2 ? get_f32_view(js, argv[2], &r_len, &r_ab) : NULL;
	frames = l_len;
	if (rp && r_len < frames)
		frames = r_len;
	if (argc > 3 && !JS_IsUndefined(argv[3]) && !JS_IsNull(argv[3])) {
		if (!JS_ToInt32(js, &req_frames, argv[3]) && req_frames >= 0 &&
		    (size_t)req_frames < frames)
			frames = (size_t)req_frames;
	}

	pthread_mutex_lock(&g_wa_lock);
	st = &g_streams[id - 1];
	if (!st->used || st->js != js) {
		pthread_mutex_unlock(&g_wa_lock);
		JS_FreeValue(js, l_ab);
		JS_FreeValue(js, r_ab);
		return JS_NewInt32(js, 0);
	}
	pthread_mutex_lock(&st->mu);
	if (st->closing || st->suspended || !st->ring) {
		frames = 0;
	} else {
		space = st->ring_cap - st->count;
		if (frames > space)
			frames = space;
		for (i = 0; i < frames; i++) {
			size_t pos = st->wpos * 2;
			int16_t ls = float_to_s16(lp[i]);
			int16_t rs = rp ? float_to_s16(rp[i]) : ls;
			st->ring[pos] = ls;
			st->ring[pos + 1] = rs;
			st->wpos = (st->wpos + 1) % st->ring_cap;
		}
		st->count += frames;
		if (frames > 0)
			pthread_cond_signal(&st->cv);
	}
	pthread_mutex_unlock(&st->mu);
	pthread_mutex_unlock(&g_wa_lock);

	JS_FreeValue(js, l_ab);
	JS_FreeValue(js, r_ab);
	return JS_NewInt32(js, (int32_t)frames);
}

static JSValue n_audio_queued(JSContext *js, JSValueConst this_val, int argc,
	JSValueConst *argv)
{
	int32_t id = 0;
	size_t q = 0;
	struct wa_stream *st;

	(void)this_val;
	if (argc < 1 || JS_ToInt32(js, &id, argv[0]))
		return JS_EXCEPTION;
	if (id <= 0 || id > WA_MAX_STREAMS)
		return JS_NewInt32(js, 0);
	pthread_mutex_lock(&g_wa_lock);
	st = &g_streams[id - 1];
	if (st->used && st->js == js) {
		pthread_mutex_lock(&st->mu);
		q = st->count;
		pthread_mutex_unlock(&st->mu);
	}
	pthread_mutex_unlock(&g_wa_lock);
	return JS_NewInt32(js, (int32_t)q);
}

static JSValue n_audio_suspend(JSContext *js, JSValueConst this_val, int argc,
	JSValueConst *argv)
{
	int32_t id = 0;
	int susp;
	struct wa_stream *st;

	(void)this_val;
	if (argc < 2 || JS_ToInt32(js, &id, argv[0]))
		return JS_EXCEPTION;
	susp = JS_ToBool(js, argv[1]);
	if (id <= 0 || id > WA_MAX_STREAMS)
		return JS_UNDEFINED;
	pthread_mutex_lock(&g_wa_lock);
	st = &g_streams[id - 1];
	if (st->used && st->js == js) {
		pthread_mutex_lock(&st->mu);
		st->suspended = susp;
		if (susp) {
			st->rpos = 0;
			st->wpos = 0;
			st->count = 0;
		} else {
			pthread_cond_signal(&st->cv);
		}
		pthread_mutex_unlock(&st->mu);
	}
	pthread_mutex_unlock(&g_wa_lock);
	return JS_UNDEFINED;
}

static JSValue n_audio_close(JSContext *js, JSValueConst this_val, int argc,
	JSValueConst *argv)
{
	int32_t id = 0;

	(void)this_val;
	if (argc < 1 || JS_ToInt32(js, &id, argv[0]))
		return JS_EXCEPTION;
	if (id <= 0 || id > WA_MAX_STREAMS)
		return JS_UNDEFINED;
	pthread_mutex_lock(&g_wa_lock);
	if (g_streams[id - 1].used && g_streams[id - 1].js == js)
		wa_close_slot(id - 1);
	pthread_mutex_unlock(&g_wa_lock);
	return JS_UNDEFINED;
}

static JSValue n_audio_backend(JSContext *js, JSValueConst this_val, int argc,
	JSValueConst *argv)
{
	const char *env = getenv("SOIE_AUDIO");

	(void)this_val;
	(void)argc;
	(void)argv;
	if (env && !strcmp(env, "none"))
		return JS_NewString(js, "none");
#if defined(SOIE_AUDIO_PULSE)
	return JS_NewString(js, "pulse");
#elif defined(SOIE_AUDIO_ALSA)
	return JS_NewString(js, "alsa");
#else
	return JS_NewString(js, "none");
#endif
}

const JSCFunctionListEntry soie_webaudio_natives[] = {
	JS_CFUNC_DEF("audioOpen", 2, n_audio_open),
	JS_CFUNC_DEF("audioWrite", 4, n_audio_write),
	JS_CFUNC_DEF("audioQueued", 1, n_audio_queued),
	JS_CFUNC_DEF("audioSuspend", 2, n_audio_suspend),
	JS_CFUNC_DEF("audioClose", 1, n_audio_close),
	JS_CFUNC_DEF("audioBackend", 0, n_audio_backend),
};

const size_t soie_webaudio_natives_count =
	sizeof(soie_webaudio_natives) / sizeof(soie_webaudio_natives[0]);
