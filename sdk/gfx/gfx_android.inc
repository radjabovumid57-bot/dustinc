/* The Android half of gfx.c: EGL, touches, and text and pictures drawn by the
   system's own classes through JNI. Included at the end of gfx.c. */
#include "app_android.h"

#include <android/bitmap.h>
#include <time.h>

static EGLDisplay display = EGL_NO_DISPLAY;
static EGLSurface surface = EGL_NO_SURFACE;
static EGLContext egl = EGL_NO_CONTEXT;
static EGLConfig config;
static ANativeWindow* shown;
/* Where the program's picture is on the screen: centred, keeping its shape. */
static int view_x, view_y, view_width = 1, view_height = 1, screen_height = 1;

static void forget_lines(void) {
    for (int i = 0; i < CACHED; ++i) {
        if (cache[i].text && context) glDeleteTextures(1, &cache[i].texture);
        free(cache[i].text);
    }
    memset(cache, 0, sizeof cache);
}

static void place_view(void) {
    EGLint width = 0, height = 0;
    if (surface == EGL_NO_SURFACE) return;
    eglQuerySurface(display, surface, EGL_WIDTH, &width);
    eglQuerySurface(display, surface, EGL_HEIGHT, &height);
    if (width < 1 || height < 1) return;
    const double across = (double)width / size_x, down = (double)height / size_y;
    const double fit = across < down ? across : down;
    if (fit != scale) forget_lines(); /* drawn again at the new size */
    scale = fit;
    view_width = (int)(size_x * fit + 0.5);
    view_height = (int)(size_y * fit + 0.5);
    view_x = (width - view_width) / 2;
    view_y = (height - view_height) / 2;
    screen_height = height;
    glViewport(view_x, view_y, view_width, view_height);
    glScissor(view_x, view_y, view_width, view_height);
}

static void black_bars(void) {
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
}

/* The screen goes away whenever the program does; the context and everything
   drawn into textures and models stays. */
static void follow_screen(void) {
    ANativeWindow* window = app_window();
    if (window == shown) return;
    if (surface != EGL_NO_SURFACE) {
        eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglDestroySurface(display, surface);
        surface = EGL_NO_SURFACE;
    }
    shown = window;
    if (!window) return;
    surface = eglCreateWindowSurface(display, config, window, NULL);
    if (surface == EGL_NO_SURFACE || !eglMakeCurrent(display, surface, surface, egl))
        die("cannot draw on the screen", "");
    if (context) place_view();
}

bool gfx_open(const char* title, int32_t width, int32_t height, bool visible) {
    static const EGLint wanted[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE,
                                    EGL_WINDOW_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8,
                                    EGL_BLUE_SIZE, 8, EGL_DEPTH_SIZE, 24, EGL_NONE};
    static const EGLint version[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    EGLint found = 0;
    (void)title, (void)visible; /* an app has one window, always on the screen */
    if (context || width < 1 || height < 1) return false;
    while (!app_window())
        if (!app_poll(true)) return false;
    display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (!eglInitialize(display, NULL, NULL) ||
        !eglChooseConfig(display, wanted, &config, 1, &found) || found < 1)
        return false;
    egl = eglCreateContext(display, config, EGL_NO_CONTEXT, version);
    if (egl == EGL_NO_CONTEXT) return false;
    size_x = width;
    size_y = height;
    closed = false;
    shown = NULL;
    follow_screen();
    context = 1; /* what set_up() does needs an open window */
    set_up();
    glDisable(GL_DITHER);
    scale = 0; /* so that place_view starts afresh */
    place_view();
    return true;
}

bool gfx_poll(void) {
    if (!context) return false;
    if (!app_poll(true)) closed = true;
    follow_screen();
    return !closed;
}

void gfx_present(void) {
    if (surface == EGL_NO_SURFACE) return;
    eglSwapBuffers(display, surface);
    place_view(); /* the phone may have been turned */
}

void gfx_close(void) {
    if (!context) return;
    forget_lines();
    eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (surface != EGL_NO_SURFACE) eglDestroySurface(display, surface);
    eglDestroyContext(display, egl);
    eglTerminate(display);
    surface = EGL_NO_SURFACE;
    egl = EGL_NO_CONTEXT;
    shown = NULL;
    free(vertices);
    vertices = NULL;
    count = capacity = 0;
    context = 0;
}

bool gfx_key(int32_t code) { return context && app_key(code); }

double gfx_time(void) {
    static struct timespec first;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (!first.tv_sec && !first.tv_nsec) first = now;
    return (double)(now.tv_sec - first.tv_sec) + (now.tv_nsec - first.tv_nsec) / 1e9;
}

/* The pixel of the screen in the middle of a pixel of the program. */
static uint32_t read_pixel(int x, int y) {
    unsigned char c[4] = {0, 0, 0, 0};
    glReadPixels(view_x + (int)((x + 0.5) * scale), view_y + (int)((size_y - y - 0.5) * scale), 1,
                 1, GL_RGBA, GL_UNSIGNED_BYTE, c);
    return (uint32_t)c[0] << 16 | (uint32_t)c[1] << 8 | c[2];
}

uint32_t gfx_pixel(int32_t x, int32_t y) {
    if (!context || x < 0 || y < 0 || x >= size_x || y >= size_y) return 0;
    return read_pixel(x, y);
}

static void put32(unsigned char* at, uint32_t value) {
    for (int i = 0; i < 4; ++i) at[i] = (unsigned char)(value >> (8 * i));
}

bool gfx_save_bmp(const char* path) {
    if (!context) return false;
    const uint32_t row = ((uint32_t)size_x * 3 + 3) & ~3u, bytes = row * (uint32_t)size_y;
    unsigned char head[54] = {'B', 'M'};
    unsigned char* line = (unsigned char*)calloc(row, 1);
    FILE* file = line ? fopen(path, "wb") : NULL;
    put32(head + 2, 54 + bytes);
    put32(head + 10, 54);
    put32(head + 14, 40);
    put32(head + 18, (uint32_t)size_x);
    put32(head + 22, (uint32_t)size_y);
    head[26] = 1;
    head[28] = 24;
    bool ok = file && fwrite(head, 1, 54, file) == 54;
    for (int y = size_y - 1; ok && y >= 0; --y) {
        for (int x = 0; x < size_x; ++x) {
            const uint32_t c = read_pixel(x, y);
            line[3 * x] = (unsigned char)c;
            line[3 * x + 1] = (unsigned char)(c >> 8);
            line[3 * x + 2] = (unsigned char)(c >> 16);
        }
        ok = fwrite(line, 1, row, file) == row;
    }
    if (file) ok = !fclose(file) && ok;
    free(line);
    return ok;
}

/* The last touch in the coordinates of the window: -1..1, y up. */
static void mouse(double* x, double* y) {
    float tx = 0, ty = 0;
    *x = *y = 0.0;
    if (!context || !app_touch(&tx, &ty)) return;
    const int top = screen_height - view_y - view_height;
    *x = 2.0 * (tx - view_x) / view_width - 1.0;
    *y = 1.0 - 2.0 * (ty - top) / view_height;
}
double gfx_mouse_x(void) {
    double x, y;
    mouse(&x, &y);
    return x;
}
double gfx_mouse_y(void) {
    double x, y;
    mouse(&x, &y);
    return y;
}
bool gfx_mouse_down(void) { return context && app_touching(); }

static FILE* open_model(const char* path, unsigned char** keep) {
    size_t size = 0;
    *keep = app_read(path, &size);
    return *keep ? fmemopen(*keep, size, "rb") : NULL;
}

/* ---- pictures and text, by android.graphics ---- */

#define CLASS(name) (*env)->FindClass(env, name)
#define METHOD(class, name, type) (*env)->GetMethodID(env, class, name, type)

static jbyteArray java_bytes(JNIEnv* env, const void* data, size_t size) {
    jbyteArray bytes = (*env)->NewByteArray(env, (jsize)size);
    if (bytes) (*env)->SetByteArrayRegion(env, bytes, 0, (jsize)size, (const jbyte*)data);
    return bytes;
}

/* A texture from an android.graphics.Bitmap; 0 if it is not RGBA. */
static GLuint bitmap_texture(JNIEnv* env, jobject bitmap, bool white_letters, int* width,
                             int* height) {
    AndroidBitmapInfo info;
    void* pixels = NULL;
    if (!bitmap || AndroidBitmap_getInfo(env, bitmap, &info) ||
        info.format != ANDROID_BITMAP_FORMAT_RGBA_8888 || info.width > 4096 ||
        info.height > 4096 || AndroidBitmap_lockPixels(env, bitmap, &pixels))
        return 0;
    unsigned char* data = (unsigned char*)malloc((size_t)info.width * info.height * 4);
    if (!data) die("out of memory", "");
    for (uint32_t y = 0; y < info.height; ++y)
        memcpy(data + (size_t)y * info.width * 4,
               (const unsigned char*)pixels + (size_t)y * info.stride, (size_t)info.width * 4);
    AndroidBitmap_unlockPixels(env, bitmap);
    if (white_letters)
        for (size_t i = 0; i < (size_t)info.width * info.height; ++i)
            data[4 * i] = data[4 * i + 1] = data[4 * i + 2] = 255;
    *width = (int)info.width;
    *height = (int)info.height;
    const GLuint texture = make_texture(data, *width, *height);
    free(data);
    return texture;
}

uint32_t gfx_image(const char* path) {
    JNIEnv* env = app_env();
    size_t size = 0;
    if (!context) die("open a window before loading an image", "");
    unsigned char* data = app_read(path, &size);
    if (!data || (*env)->PushLocalFrame(env, 16)) {
        free(data);
        return 0;
    }
    jclass options_class = CLASS("android/graphics/BitmapFactory$Options");
    jobject options = (*env)->NewObject(env, options_class,
                                        METHOD(options_class, "<init>", "()V"));
    (*env)->SetBooleanField(env, options,
                            (*env)->GetFieldID(env, options_class, "inPremultiplied", "Z"),
                            JNI_FALSE);
    jclass factory = CLASS("android/graphics/BitmapFactory");
    jobject bitmap = (*env)->CallStaticObjectMethod(
        env, factory,
        (*env)->GetStaticMethodID(env, factory, "decodeByteArray",
                                  "([BIILandroid/graphics/BitmapFactory$Options;)"
                                  "Landroid/graphics/Bitmap;"),
        java_bytes(env, data, size), 0, (jint)size, options);
    free(data);
    int width = 0, height = 0;
    GLuint texture = 0;
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    else texture = bitmap_texture(env, bitmap, false, &width, &height);
    (*env)->PopLocalFrame(env, NULL);
    return texture;
}

static GLuint draw_line(const char* text, int32_t size, int* out_width, int* out_height) {
    JNIEnv* env = app_env();
    const size_t length = strlen(text);
    if (!length || length > 4096 || (*env)->PushLocalFrame(env, 32)) return 0;
    jclass string_class = CLASS("java/lang/String");
    jobject line = (*env)->NewObject(
        env, string_class, METHOD(string_class, "<init>", "([BLjava/lang/String;)V"),
        java_bytes(env, text, length), (*env)->NewStringUTF(env, "UTF-8"));
    jclass paint_class = CLASS("android/graphics/Paint");
    jobject paint = (*env)->NewObject(env, paint_class, METHOD(paint_class, "<init>", "(I)V"),
                                      1 /* anti-alias */);
    (*env)->CallVoidMethod(env, paint, METHOD(paint_class, "setTextSize", "(F)V"),
                           (jfloat)(size * scale));
    (*env)->CallVoidMethod(env, paint, METHOD(paint_class, "setColor", "(I)V"), (jint)-1);
    const jfloat width = (*env)->CallFloatMethod(
        env, paint, METHOD(paint_class, "measureText", "(Ljava/lang/String;)F"), line);
    /* negative above the baseline, positive below */
    const jfloat ascent = (*env)->CallFloatMethod(env, paint, METHOD(paint_class, "ascent", "()F"));
    const jfloat descent =
        (*env)->CallFloatMethod(env, paint, METHOD(paint_class, "descent", "()F"));
    GLuint made = 0;
    const int wide = (int)ceil(width), tall = (int)ceil(descent - ascent);
    if (wide >= 1 && tall >= 1 && wide <= 4096 && tall <= 4096) {
        jclass config_class = CLASS("android/graphics/Bitmap$Config");
        jobject argb = (*env)->GetStaticObjectField(
            env, config_class,
            (*env)->GetStaticFieldID(env, config_class, "ARGB_8888",
                                     "Landroid/graphics/Bitmap$Config;"));
        jclass bitmap_class = CLASS("android/graphics/Bitmap");
        jobject bitmap = (*env)->CallStaticObjectMethod(
            env, bitmap_class,
            (*env)->GetStaticMethodID(
                env, bitmap_class, "createBitmap",
                "(IILandroid/graphics/Bitmap$Config;)Landroid/graphics/Bitmap;"),
            wide, tall, argb);
        jclass canvas_class = CLASS("android/graphics/Canvas");
        jobject canvas = (*env)->NewObject(
            env, canvas_class,
            METHOD(canvas_class, "<init>", "(Landroid/graphics/Bitmap;)V"), bitmap);
        (*env)->CallVoidMethod(
            env, canvas,
            METHOD(canvas_class, "drawText", "(Ljava/lang/String;FFLandroid/graphics/Paint;)V"),
            line, (jfloat)0, -ascent, paint);
        if (!(*env)->ExceptionCheck(env))
            made = bitmap_texture(env, bitmap, true, out_width, out_height);
    }
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    (*env)->PopLocalFrame(env, NULL);
    return made;
}
