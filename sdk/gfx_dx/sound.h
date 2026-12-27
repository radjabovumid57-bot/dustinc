/* Sounds: the Windows wave output, or AAudio on Android. Use from one thread. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

int32_t sound_load(const char* path);
int32_t sound_tone(double frequency, double seconds);
int32_t sound_play(int32_t sound, double volume, bool loop);
bool sound_playing(int32_t voice);
void sound_stop(int32_t voice);
void sound_stop_all(void);
