/* Starts a dustinc program as an Android app, without any Java. */
#include "app_android.h"

#include <android/asset_manager.h>
#include <android/input.h>
#include <android/keycodes.h>
#include <android/log.h>
#include <android_native_app_glue.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int dust_program(void); /* the program's main, renamed by the build */

static struct android_app* app;
static JNIEnv* env;
static bool resumed, touching, touched, tapped;
static bool held[256], pressed[256];
static float touch_x, touch_y;
static pthread_t printer;
static int saved_output = -1;

/* print() and panic messages go to the Android log, tag "dustinc". */
static void* print_log(void* from) {
    FILE* lines = fdopen((int)(intptr_t)from, "r");
    char line[1024];
    while (lines && fgets(line, sizeof line, lines)) {
        line[strcspn(line, "\n")] = 0;
        __android_log_write(ANDROID_LOG_INFO, "dustinc", line);
    }
    if (lines) fclose(lines);
    return NULL;
}

static void start_log(void) {
    int ends[2];
    if (pipe(ends)) return;
    saved_output = open("/dev/null", 1);
    dup2(ends[1], 1);
    dup2(ends[1], 2);
    close(ends[1]);
    setvbuf(stdout, NULL, _IOLBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    pthread_create(&printer, NULL, print_log, (void*)(intptr_t)ends[0]);
}

static void finish_log(void) {
    if (saved_output < 0) return;
    fflush(stdout);
    dup2(saved_output, 1); /* closes the pipe, so the printer ends */
    dup2(saved_output, 2);
    saved_output = -1;
    pthread_join(printer, NULL);
}

static void on_command(struct android_app* a, int32_t command) {
    (void)a;
    if (command == APP_CMD_RESUME) resumed = true;
    if (command == APP_CMD_PAUSE) resumed = false, touching = false;
    if ((command == APP_CMD_RESUME || command == APP_CMD_PAUSE) && dust_sound_pause)
        dust_sound_pause(!resumed);
}

static int virtual_key(int32_t key) {
    if (key >= AKEYCODE_A && key <= AKEYCODE_Z) return 'A' + (key - AKEYCODE_A);
    if (key >= AKEYCODE_0 && key <= AKEYCODE_9) return '0' + (key - AKEYCODE_0);
    switch (key) {
    case AKEYCODE_BACK:
    case AKEYCODE_ESCAPE: return 27;
    case AKEYCODE_SPACE: return 32;
    case AKEYCODE_ENTER: return 13;
    case AKEYCODE_DPAD_LEFT: return 37;
    case AKEYCODE_DPAD_UP: return 38;
    case AKEYCODE_DPAD_RIGHT: return 39;
    case AKEYCODE_DPAD_DOWN: return 40;
    default: return 0;
    }
}

static int32_t on_input(struct android_app* a, AInputEvent* event) {
    (void)a;
    if (AInputEvent_getType(event) == AINPUT_EVENT_TYPE_MOTION) {
        const int32_t action = AMotionEvent_getAction(event) & AMOTION_EVENT_ACTION_MASK;
        touch_x = AMotionEvent_getX(event, 0);
        touch_y = AMotionEvent_getY(event, 0);
        touched = true;
        if (action == AMOTION_EVENT_ACTION_DOWN) touching = tapped = true;
        if (action == AMOTION_EVENT_ACTION_UP || action == AMOTION_EVENT_ACTION_CANCEL)
            touching = false;
        return 1;
    }
    const int key = virtual_key(AKeyEvent_getKeyCode(event));
    if (!key) return 0;
    held[key] = AKeyEvent_getAction(event) == AKEY_EVENT_ACTION_DOWN;
    if (held[key]) pressed[key] = true;
    return 1;
}

bool app_poll(bool wait) {
    /* A tap or a back gesture can begin and end at once: it stays visible until
       the next call. */
    memset(pressed, 0, sizeof pressed);
    tapped = false;
    for (;;) {
        const bool idle = wait && (!resumed || !app->window);
        struct android_poll_source* source = NULL;
        const int what = ALooper_pollOnce(idle ? -1 : 0, NULL, NULL, (void**)&source);
        if (what >= 0 && source) source->process(app, source);
        if (app->destroyRequested) return false;
        if (what == ALOOPER_POLL_TIMEOUT || what == ALOOPER_POLL_ERROR) {
            if (!idle) return true;
        }
    }
}

ANativeWindow* app_window(void) { return app->window; }
bool app_key(int code) { return code > 0 && code < 256 && (held[code] || pressed[code]); }
bool app_touching(void) { return touching || tapped; }
bool app_touch(float* x, float* y) {
    *x = touch_x;
    *y = touch_y;
    return touched;
}
JNIEnv* app_env(void) { return env; }

unsigned char* app_read(const char* path, size_t* size) {
    FILE* file = fopen(path, "rb");
    if (file) {
        long length = 0;
        unsigned char* data = NULL;
        if (!fseek(file, 0, SEEK_END) && (length = ftell(file)) > 0 && !fseek(file, 0, SEEK_SET) &&
            (data = (unsigned char*)malloc((size_t)length)) &&
            fread(data, 1, (size_t)length, file) != (size_t)length)
            free(data), data = NULL;
        fclose(file);
        *size = data ? (size_t)length : 0;
        return data;
    }
    AAsset* asset = AAssetManager_open(app->activity->assetManager, path, AASSET_MODE_BUFFER);
    if (!asset) return NULL;
    const off_t length = AAsset_getLength(asset);
    unsigned char* data = length > 0 ? (unsigned char*)malloc((size_t)length) : NULL;
    if (data && AAsset_read(asset, data, (size_t)length) != length) free(data), data = NULL;
    AAsset_close(asset);
    *size = data ? (size_t)length : 0;
    return data;
}

/* What exit() means in the program and its libraries: a panic ends it here. */
void app_exit(int code) {
    printf("program ended with %d\n", code);
    finish_log();
    _exit(code);
}

void android_main(struct android_app* state) {
    app = state;
    app->onAppCmd = on_command;
    app->onInputEvent = on_input;
    (*app->activity->vm)->AttachCurrentThread(app->activity->vm, &env, NULL);
    start_log();
    if (chdir(app->activity->internalDataPath)) {}
#ifdef DUST_CHECK_LEAKS
    setenv("DUST_LEAK_CHECK", "1", 1);
#endif
    const int code = dust_program();
    printf("program ended with %d\n", code);
    finish_log();
    /* _exit and not exit: Android's own threads are still running, and exit()
       would take the C library apart under them. */
    ANativeActivity_finish(app->activity);
    while (app_poll(true) || !app->destroyRequested) {}
    _exit(0); /* the next start must begin with fresh global variables */
}
