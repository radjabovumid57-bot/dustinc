#include "sound.h"

#ifdef __ANDROID__
#include <aaudio/AAudio.h>
#include <pthread.h>

#include "app_android.h"
#else
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#endif
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SOUNDS 128
#define VOICES 16
#define BIGGEST (64u << 20)

typedef struct {
    int16_t* samples;
    uint32_t count; /* all channels together */
    uint32_t rate;
    uint16_t channels;
} sound;

#ifndef __ANDROID__
typedef struct {
    HWAVEOUT out; /* NULL: free */
    WAVEHDR header;
    int16_t* data;
    int32_t handle;
} voice;

static voice voices[VOICES];
#endif

static sound sounds[SOUNDS];
static int32_t sound_count;
static int32_t started;

#ifndef __ANDROID__
static void release(voice* v) {
    if (!v->out) return;
    waveOutReset(v->out);
    waveOutUnprepareHeader(v->out, &v->header, sizeof v->header);
    waveOutClose(v->out);
    free(v->data);
    memset(v, 0, sizeof *v);
}
#endif

/* Numbers from 1; 0 means there is no sound. */
static int32_t keep(int16_t* samples, uint32_t count, uint32_t rate, uint16_t channels) {
    if (sound_count == SOUNDS) {
        free(samples);
        return 0;
    }
    sounds[sound_count].samples = samples;
    sounds[sound_count].count = count;
    sounds[sound_count].rate = rate;
    sounds[sound_count].channels = channels;
    return ++sound_count;
}

static uint32_t number(const unsigned char* at, int bytes) {
    uint32_t value = 0;
    for (int i = bytes - 1; i >= 0; --i) value = value << 8 | at[i];
    return value;
}

/* A WAV file with plain 8 or 16-bit samples; 0 if it cannot be read. */
int32_t sound_load(const char* path) {
#ifdef __ANDROID__
    size_t length_of_file = 0;
    unsigned char* data = app_read(path, &length_of_file);
    const uint32_t size = (uint32_t)length_of_file;
    const bool read = data && length_of_file >= 44 && length_of_file <= BIGGEST;
#else
    wchar_t name[1024];
    if (!MultiByteToWideChar(CP_UTF8, 0, path, -1, name, 1024)) return 0;
    HANDLE file = CreateFileW(name, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (file == INVALID_HANDLE_VALUE) return 0;
    const DWORD size = GetFileSize(file, NULL);
    unsigned char* data = size >= 44 && size <= BIGGEST ? (unsigned char*)malloc(size) : NULL;
    DWORD got = 0;
    const bool read = data && ReadFile(file, data, size, &got, NULL) && got == size;
    CloseHandle(file);
#endif
    int32_t made = 0;
    if (read && !memcmp(data, "RIFF", 4) && !memcmp(data + 8, "WAVE", 4)) {
        uint32_t rate = 0;
        uint16_t channels = 0, bits = 0, format = 0;
        for (size_t at = 12; at + 8 <= size;) {
            const uint32_t length = number(data + at + 4, 4);
            const unsigned char* body = data + at + 8;
            if (length > size - at - 8) break;
            if (!memcmp(data + at, "fmt ", 4) && length >= 16) {
                format = (uint16_t)number(body, 2);
                channels = (uint16_t)number(body + 2, 2);
                rate = number(body + 4, 4);
                bits = (uint16_t)number(body + 14, 2);
            } else if (!memcmp(data + at, "data", 4) && format == 1 &&
                       (channels == 1 || channels == 2) && (bits == 8 || bits == 16) &&
                       rate >= 4000 && rate <= 192000) {
                const uint32_t count = length / (bits / 8u) / channels * channels;
                int16_t* samples = count ? (int16_t*)malloc(count * sizeof *samples) : NULL;
                for (uint32_t i = 0; samples && i < count; ++i)
                    samples[i] = bits == 16 ? (int16_t)number(body + 2 * i, 2)
                                            : (int16_t)((body[i] - 128) * 256);
                if (samples) made = keep(samples, count, rate, channels);
                break;
            }
            at += 8 + length + (length & 1);
        }
    }
    free(data);
    return made;
}

/* A pure tone, faded at both ends so that it does not click. */
int32_t sound_tone(double frequency, double seconds) {
    const uint32_t rate = 44100;
    if (!(frequency >= 20 && frequency <= 20000 && seconds > 0 && seconds <= 30)) return 0;
    const uint32_t count = (uint32_t)(seconds * rate) + 1;
    int16_t* samples = (int16_t*)malloc(count * sizeof *samples);
    if (!samples) return 0;
    const uint32_t fade = rate / 200;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t edge = i < count - i ? i : count - i;
        const double strength = edge < fade ? (double)edge / fade : 1.0;
        samples[i] = (int16_t)(sin(6.283185307179586 * frequency * i / rate) * 24000 * strength);
    }
    return keep(samples, count, rate, 1);
}

#ifndef __ANDROID__
/* A voice to stop it with, or 0 if nothing could be played. */
int32_t sound_play(int32_t which, double volume, bool loop) {
    if (which < 1 || which > sound_count) return 0;
    const sound* s = &sounds[which - 1];
    voice* v = NULL;
    for (int i = 0; i < VOICES; ++i) {
        if (voices[i].out && (voices[i].header.dwFlags & WHDR_DONE)) release(&voices[i]);
        if (!voices[i].out && !v) v = &voices[i];
    }
    if (!v) return 0; /* sixteen sounds are already playing */
    const double level = !(volume > 0) ? 0 : volume > 1 ? 1 : volume;
    v->data = (int16_t*)malloc(s->count * sizeof *v->data);
    if (!v->data) return 0;
    for (uint32_t i = 0; i < s->count; ++i) v->data[i] = (int16_t)(s->samples[i] * level);

    WAVEFORMATEX format;
    memset(&format, 0, sizeof format);
    format.wFormatTag = WAVE_FORMAT_PCM;
    format.nChannels = s->channels;
    format.nSamplesPerSec = s->rate;
    format.wBitsPerSample = 16;
    format.nBlockAlign = (WORD)(2 * s->channels);
    format.nAvgBytesPerSec = s->rate * format.nBlockAlign;
    if (waveOutOpen(&v->out, WAVE_MAPPER, &format, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) {
        free(v->data);
        memset(v, 0, sizeof *v);
        return 0; /* no sound device */
    }
    v->header.lpData = (LPSTR)v->data;
    v->header.dwBufferLength = s->count * (DWORD)sizeof *v->data;
    if (waveOutPrepareHeader(v->out, &v->header, sizeof v->header) != MMSYSERR_NOERROR) {
        release(v);
        return 0;
    }
    if (loop) {
        v->header.dwFlags |= WHDR_BEGINLOOP | WHDR_ENDLOOP;
        v->header.dwLoops = 0xFFFFFFFFu;
    }
    if (waveOutWrite(v->out, &v->header, sizeof v->header) != MMSYSERR_NOERROR) {
        release(v);
        return 0;
    }
    v->handle = ++started;
    return v->handle;
}

static voice* find(int32_t handle) {
    for (int i = 0; handle > 0 && i < VOICES; ++i)
        if (voices[i].out && voices[i].handle == handle) return &voices[i];
    return NULL;
}

bool sound_playing(int32_t handle) {
    const voice* v = find(handle);
    return v && !(v->header.dwFlags & WHDR_DONE);
}

void sound_stop(int32_t handle) {
    voice* v = find(handle);
    if (v) release(v);
}

void sound_stop_all(void) {
    for (int i = 0; i < VOICES; ++i) release(&voices[i]);
}
#else
/* One stream; the voices are mixed into it on the system's audio thread. */
typedef struct {
    const sound* from; /* NULL: free */
    double at;         /* the frame being played */
    float volume;
    bool loop;
    int32_t handle;
} voice;

#define RATE 44100

static voice voices[VOICES];
static AAudioStream* stream;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static bool broken;

static aaudio_data_callback_result_t mix(AAudioStream* s, void* user, void* into, int32_t frames) {
    int16_t* out = (int16_t*)into;
    (void)s, (void)user;
    memset(out, 0, (size_t)frames * 2 * sizeof *out);
    pthread_mutex_lock(&lock);
    for (int i = 0; i < VOICES; ++i) {
        voice* v = &voices[i];
        if (!v->from) continue;
        const uint32_t length = v->from->count / v->from->channels;
        const double step = (double)v->from->rate / RATE;
        for (int32_t f = 0; f < frames; ++f) {
            if (v->at >= length) {
                if (!v->loop) {
                    v->from = NULL;
                    break;
                }
                v->at = fmod(v->at, length);
            }
            const int16_t* sample = v->from->samples + (size_t)v->at * v->from->channels;
            for (int side = 0; side < 2; ++side) {
                int value = out[2 * f + side] +
                            (int)(sample[v->from->channels == 2 ? side : 0] * v->volume);
                out[2 * f + side] = (int16_t)(value > 32767 ? 32767 : value < -32768 ? -32768 : value);
            }
            v->at += step;
        }
    }
    pthread_mutex_unlock(&lock);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

/* Headphones were pulled out, for example: a new stream is made on the next play. */
static void failed(AAudioStream* s, void* user, aaudio_result_t why) {
    (void)s, (void)user, (void)why;
    broken = true;
}

static bool start_stream(void) {
    AAudioStreamBuilder* builder = NULL;
    if (stream && !broken) return true;
    if (stream) AAudioStream_close(stream), stream = NULL, broken = false;
    if (AAudio_createStreamBuilder(&builder) != AAUDIO_OK) return false;
    AAudioStreamBuilder_setSampleRate(builder, RATE);
    AAudioStreamBuilder_setChannelCount(builder, 2);
    AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setDataCallback(builder, mix, NULL);
    AAudioStreamBuilder_setErrorCallback(builder, failed, NULL);
    const aaudio_result_t opened = AAudioStreamBuilder_openStream(builder, &stream);
    AAudioStreamBuilder_delete(builder);
    if (opened != AAUDIO_OK) {
        stream = NULL;
        return false;
    }
    if (AAudioStream_requestStart(stream) != AAUDIO_OK) {
        AAudioStream_close(stream);
        stream = NULL;
        return false;
    }
    return true;
}

void dust_sound_pause(bool paused) {
    if (!stream) return;
    if (paused) AAudioStream_requestPause(stream);
    else AAudioStream_requestStart(stream);
}

int32_t sound_play(int32_t which, double volume, bool loop) {
    if (which < 1 || which > sound_count || !start_stream()) return 0;
    int32_t handle = 0;
    pthread_mutex_lock(&lock);
    for (int i = 0; i < VOICES && !handle; ++i) {
        voice* v = &voices[i];
        if (v->from) continue;
        v->from = &sounds[which - 1];
        v->at = 0;
        v->volume = (float)(!(volume > 0) ? 0 : volume > 1 ? 1 : volume);
        v->loop = loop;
        handle = v->handle = ++started;
    }
    pthread_mutex_unlock(&lock);
    return handle; /* 0: sixteen sounds are already playing */
}

static void silence(int32_t handle) { /* 0 means every voice */
    pthread_mutex_lock(&lock);
    for (int i = 0; i < VOICES; ++i)
        if (!handle || voices[i].handle == handle) voices[i].from = NULL;
    pthread_mutex_unlock(&lock);
}

bool sound_playing(int32_t handle) {
    bool found = false;
    pthread_mutex_lock(&lock);
    for (int i = 0; handle > 0 && i < VOICES; ++i)
        found = found || (voices[i].from && voices[i].handle == handle);
    pthread_mutex_unlock(&lock);
    return found;
}

void sound_stop(int32_t handle) {
    if (handle > 0) silence(handle);
}

void sound_stop_all(void) { silence(0); }
#endif
