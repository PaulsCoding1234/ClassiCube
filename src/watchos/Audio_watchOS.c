/*
Audio backend for Apple Watch
	Mixes all currently playing sounds together, the native app then outputs that through the speaker
Copyright 2014-2025 ClassiCube | Licensed under BSD-3
*/
#include "../Core.h"
#ifdef CC_BUILD_WATCHOS
#include "../Audio.h"
#include "../Errors.h"
#include "../Logger.h"
#include "../Platform.h"
#include "CCWatch.h"
#include <math.h>
#include <os/lock.h>

/* A sound that is currently being played */
struct Voice {
	const cc_int16* samples; /* NULL if nothing is being played */
	int frames, channels;
	double pos, step;
	float volume;
};
#define MAX_VOICES 8
/* The sounds and music are recorded really quietly, so would barely be audible on the tiny speaker */
#define SOUND_GAIN 5.0f
#define MUSIC_GAIN 2.0f

/* Music, which is played as a queue of chunks */
struct AudioContext {
	int count, volume;
	int head, queued; /* Which chunks are waiting to be played */
	cc_bool playing;
	struct Voice chunks[AUDIO_MAX_BUFFERS];
	int channels;
	double step;
};
struct AudioContext music_ctx;

/* Guards everything, as it's also accessed by the realtime audio thread */
/*  (this type of lock is suitable for that, as it avoids priority inversion) */
static os_unfair_lock audio_lock = OS_UNFAIR_LOCK_INIT;
static struct Voice voices[MAX_VOICES];


/*########################################################################################################################*
*---------------------------------------------------------Mixing----------------------------------------------------------*
*#########################################################################################################################*/
/* Returns number of samples that were added */
static int MixVoice(struct Voice* v, float* left, float* right, int count) {
	int i, idx, next, r = v->channels - 1;
	const cc_int16 *a, *b;
	float t;

	for (i = 0; i < count; i++, v->pos += v->step) 
	{
		idx = (int)v->pos;
		if (idx >= v->frames) { v->samples = NULL; return i; }

		next = idx + 1 < v->frames ? idx + 1 : idx;
		a    = &v->samples[idx  * v->channels];
		b    = &v->samples[next * v->channels];
		t    = (float)(v->pos - idx);

		left[i]  += (a[0] + (b[0] - a[0]) * t) * v->volume;
		right[i] += (a[r] + (b[r] - a[r]) * t) * v->volume;
	}
	return i;
}

static cc_bool MixMusic(struct AudioContext* ctx, float* left, float* right, int count) {
	struct Voice* v;
	int i = 0;
	if (!ctx->playing) return false;

	while (i < count && ctx->queued) 
	{
		v = &ctx->chunks[ctx->head];
		v->volume = MUSIC_GAIN * ctx->volume / (100.0f * 32768.0f);
		i += MixVoice(v, left + i, right + i, count - i);
		if (v->samples) break;

		ctx->head = (ctx->head + 1) % AUDIO_MAX_BUFFERS;
		ctx->queued--;
	}
	return i > 0;
}

bool CCWatch_MixAudio(float* left, float* right, int count) {
	bool any;
	int i;
	Mem_Set(left,  0, count * sizeof(float));
	Mem_Set(right, 0, count * sizeof(float));

	os_unfair_lock_lock(&audio_lock);
	any = MixMusic(&music_ctx, left, right, count);
	for (i = 0; i < MAX_VOICES; i++) 
	{
		if (!voices[i].samples) continue;
		MixVoice(&voices[i], left, right, count);
		any = true;
	}
	os_unfair_lock_unlock(&audio_lock);
	if (!any) return false;

	/* Smoothly limits loud sounds, instead of harshly cutting them off */
	for (i = 0; i < count; i++) 
	{
		left[i]  = tanhf(left[i]);
		right[i] = tanhf(right[i]);
	}
	return true;
}


/*########################################################################################################################*
*---------------------------------------------------------Sounds----------------------------------------------------------*
*#########################################################################################################################*/
static double CalcStep(int sampleRate, int rate) { return (double)sampleRate * rate / (100.0 * CCWATCH_SAMPLE_RATE); }

/* The speaker is only turned on when it's actually needed, to save battery */
static void UpdateEnabled(void) {
	Watch_SetAudioEnabled(Audio_SoundsVolume > 0 || music_ctx.count > 0);
}

cc_result AudioPool_Play(struct AudioData* data) {
	struct Voice v;
	int i;
	v.samples  = (const cc_int16*)data->chunk.data;
	v.channels = data->channels;
	v.frames   = data->chunk.size / (2 * data->channels);
	v.pos      = 0.0;
	v.step     = CalcStep(data->sampleRate, data->rate);
	v.volume   = SOUND_GAIN * data->volume / (100.0f * 32768.0f);

	os_unfair_lock_lock(&audio_lock);
	for (i = 0; i < MAX_VOICES; i++) 
	{
		if (voices[i].samples) continue;
		voices[i] = v;
		break;
	}
	os_unfair_lock_unlock(&audio_lock);
	return 0;
}

void AudioPool_Close(void) {
	os_unfair_lock_lock(&audio_lock);
	Mem_Set(voices, 0, sizeof(voices));
	os_unfair_lock_unlock(&audio_lock);
	UpdateEnabled();
}

cc_bool AudioBackend_Init(void) { UpdateEnabled(); return true; }
void AudioBackend_Tick(void) { }
void AudioBackend_Free(void) { Watch_SetAudioEnabled(false); }
void AudioBackend_LoadSounds(void) { Sounds_LoadDefault(); }


/*########################################################################################################################*
*----------------------------------------------------------Music----------------------------------------------------------*
*#########################################################################################################################*/
static void ResetContext(struct AudioContext* ctx, int count) {
	os_unfair_lock_lock(&audio_lock);
	Mem_Set(ctx, 0, sizeof(*ctx));
	ctx->count  = count;
	ctx->volume = 100;
	os_unfair_lock_unlock(&audio_lock);
	UpdateEnabled();
}

cc_result Audio_Init(struct AudioContext* ctx, int buffers) {
	ResetContext(ctx, buffers);
	Watch_RequestMusic();
	return 0;
}
void Audio_Close(struct AudioContext* ctx) { ResetContext(ctx, 0); }

void Audio_SetVolume(struct AudioContext* ctx, int volume) {
	os_unfair_lock_lock(&audio_lock);
	ctx->volume = volume;
	os_unfair_lock_unlock(&audio_lock);
}

cc_result StreamContext_SetFormat(struct AudioContext* ctx, int channels, int sampleRate, int playbackRate) {
	ctx->channels = channels;
	ctx->step     = CalcStep(sampleRate, playbackRate);
	return 0;
}

cc_result StreamContext_Enqueue(struct AudioContext* ctx, struct AudioChunk* chunk) {
	struct Voice* v;
	os_unfair_lock_lock(&audio_lock);
	if (ctx->queued < AUDIO_MAX_BUFFERS) {
		v = &ctx->chunks[(ctx->head + ctx->queued) % AUDIO_MAX_BUFFERS];
		v->samples  = (const cc_int16*)chunk->data;
		v->channels = ctx->channels;
		v->frames   = chunk->size / (2 * ctx->channels);
		v->pos      = 0.0;
		v->step     = ctx->step;
		ctx->queued++;
	}
	os_unfair_lock_unlock(&audio_lock);
	return 0;
}

static void SetPlaying(struct AudioContext* ctx, cc_bool playing) {
	os_unfair_lock_lock(&audio_lock);
	ctx->playing = playing;
	os_unfair_lock_unlock(&audio_lock);
}
cc_result StreamContext_Play(struct AudioContext* ctx)  { SetPlaying(ctx, true);  return 0; }
cc_result StreamContext_Pause(struct AudioContext* ctx) { SetPlaying(ctx, false); return 0; }

cc_result StreamContext_Update(struct AudioContext* ctx, int* inUse) {
	os_unfair_lock_lock(&audio_lock);
	*inUse = ctx->queued;
	os_unfair_lock_unlock(&audio_lock);
	return 0;
}


/*########################################################################################################################*
*-----------------------------------------------------------Misc----------------------------------------------------------*
*#########################################################################################################################*/
cc_bool Audio_DescribeError(cc_result res, cc_string* dst) { return false; }
void Audio_Warn(cc_result res, const char* action) { Logger_Warn(res, action, Audio_DescribeError); }

cc_result Audio_AllocChunks(cc_uint32 size, struct AudioChunk* chunks, int numChunks) {
	cc_uint8* dst = (cc_uint8*)Mem_TryAlloc(numChunks, size);
	int i;
	if (!dst) return ERR_OUT_OF_MEMORY;

	for (i = 0; i < numChunks; i++) 
	{
		chunks[i].data = dst + size * i;
		chunks[i].size = size;
	}
	return 0;
}
void Audio_FreeChunks(struct AudioChunk* chunks, int numChunks) { Mem_Free(chunks[0].data); }
#endif
