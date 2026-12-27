/* The Android side of a gfx program: its window, input and files. */
#pragma once
#include <android/native_window.h>
#include <jni.h>
#include <stdbool.h>
#include <stddef.h>

/* Handles what Android has to say; with `wait`, sleeps until the program is on
   the screen again. False once the program is being closed. */
bool app_poll(bool wait);
ANativeWindow* app_window(void); /* NULL while there is no screen to draw on */
bool app_key(int code);          /* a Windows virtual key, as gfx_key takes */
bool app_touching(void);
bool app_touch(float* x, float* y); /* screen pixels; false before the first touch */
JNIEnv* app_env(void);
/* A file of the program or one packed into the APK; free() it. NULL if missing. */
unsigned char* app_read(const char* path, size_t* size);
/* Provided by sound.c when the program uses it. */
void dust_sound_pause(bool paused) __attribute__((weak));
