#include "gfx.h"

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __ANDROID__
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#define pCreateShader glCreateShader
#define pShaderSource glShaderSource
#define pCompileShader glCompileShader
#define pGetShaderiv glGetShaderiv
#define pGetShaderInfoLog glGetShaderInfoLog
#define pDeleteShader glDeleteShader
#define pCreateProgram glCreateProgram
#define pAttachShader glAttachShader
#define pBindAttribLocation glBindAttribLocation
#define pLinkProgram glLinkProgram
#define pGetProgramiv glGetProgramiv
#define pGetProgramInfoLog glGetProgramInfoLog
#define pUseProgram glUseProgram
#define pGetUniformLocation glGetUniformLocation
#define pUniform1f glUniform1f
#define pUniform3f glUniform3f
#define pUniformMatrix4fv glUniformMatrix4fv
#define pGenVertexArrays glGenVertexArrays
#define pBindVertexArray glBindVertexArray
#define pGenBuffers glGenBuffers
#define pBindBuffer glBindBuffer
#define pBufferData glBufferData
#define pEnableVertexAttribArray glEnableVertexAttribArray
#define pVertexAttribPointer glVertexAttribPointer
#define GL_ARRAY_BUFFER_ GL_ARRAY_BUFFER
#define GL_STREAM_DRAW_ GL_STREAM_DRAW
#define GL_FRAGMENT_SHADER_ GL_FRAGMENT_SHADER
#define GL_VERTEX_SHADER_ GL_VERTEX_SHADER
#define GL_COMPILE_STATUS_ GL_COMPILE_STATUS
#define GL_LINK_STATUS_ GL_LINK_STATUS
#else
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>

/* Everything after OpenGL 1.1 is fetched from the driver. */
#define GL_ARRAY_BUFFER_ 0x8892
#define GL_STREAM_DRAW_ 0x88E0
#define GL_FRAGMENT_SHADER_ 0x8B30
#define GL_VERTEX_SHADER_ 0x8B31
#define GL_COMPILE_STATUS_ 0x8B81
#define GL_LINK_STATUS_ 0x8B82

#define GL_FUNCTIONS(X)                                                                  \
    X(GLuint, CreateShader, (GLenum))                                                    \
    X(void, ShaderSource, (GLuint, GLsizei, const char* const*, const GLint*))           \
    X(void, CompileShader, (GLuint))                                                     \
    X(void, GetShaderiv, (GLuint, GLenum, GLint*))                                       \
    X(void, GetShaderInfoLog, (GLuint, GLsizei, GLsizei*, char*))                        \
    X(void, DeleteShader, (GLuint))                                                      \
    X(GLuint, CreateProgram, (void))                                                     \
    X(void, AttachShader, (GLuint, GLuint))                                              \
    X(void, BindAttribLocation, (GLuint, GLuint, const char*))                           \
    X(void, LinkProgram, (GLuint))                                                       \
    X(void, GetProgramiv, (GLuint, GLenum, GLint*))                                      \
    X(void, GetProgramInfoLog, (GLuint, GLsizei, GLsizei*, char*))                       \
    X(void, UseProgram, (GLuint))                                                        \
    X(GLint, GetUniformLocation, (GLuint, const char*))                                  \
    X(void, Uniform1f, (GLint, GLfloat))                                                 \
    X(void, Uniform3f, (GLint, GLfloat, GLfloat, GLfloat))                               \
    X(void, UniformMatrix4fv, (GLint, GLsizei, GLboolean, const GLfloat*))               \
    X(void, GenVertexArrays, (GLsizei, GLuint*))                                         \
    X(void, BindVertexArray, (GLuint))                                                   \
    X(void, GenBuffers, (GLsizei, GLuint*))                                              \
    X(void, BindBuffer, (GLenum, GLuint))                                                \
    X(void, BufferData, (GLenum, ptrdiff_t, const void*, GLenum))                        \
    X(void, EnableVertexAttribArray, (GLuint))                                           \
    X(void, VertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void*))

#define DECLARE(result, name, params) static result(APIENTRY* p##name) params;
GL_FUNCTIONS(DECLARE)

static HWND window;
static HDC device;
static HGLRC context;
#endif

#ifdef __ANDROID__
static int context; /* 1 while a window is open */
#endif
static bool closed;
static int size_x, size_y; /* the size the program asked for */
/* Screen pixels per program pixel: 1 on Windows, more on a phone. */
static double scale = 1.0;
static GLuint basic, current, white;
static float* vertices;
static size_t count, capacity;
static GLuint flat_array, flat_buffer; /* what 2D drawing uses */
static void reset_3d(void);

/* Lines of text already turned into textures, so that each is drawn once. */
#define CACHED 64
typedef struct {
    char* text;
    int32_t size;
    GLuint texture;
    int width, height; /* in the program's pixels */
    unsigned used;
} line_picture;
static line_picture cache[CACHED];
static unsigned clock_of_use;

static void die(const char* message, const char* detail) {
    fflush(stdout);
    fprintf(stderr, "gfx: %s%s\n", message, detail);
    exit(101);
}

#ifndef __ANDROID__
static LRESULT CALLBACK on_message(HWND h, UINT message, WPARAM w, LPARAM l) {
    if (message == WM_CLOSE) {
        closed = true;
        return 0;
    }
    return DefWindowProcW(h, message, w, l);
}
#endif

static GLuint compile(GLenum kind, const char* source) {
    GLuint shader = pCreateShader(kind);
    GLint ok = 0;
#ifdef __ANDROID__
    /* Phones speak OpenGL ES, so desktop GLSL 3.30 becomes GLSL ES 3.00. */
    const char* parts[2] = {"", source};
    if (!strncmp(source, "#version 330", 12)) {
        parts[0] = "#version 300 es\nprecision highp float;\n";
        parts[1] = source + 12;
    }
    pShaderSource(shader, 2, parts, NULL);
#else
    pShaderSource(shader, 1, &source, NULL);
#endif
    pCompileShader(shader);
    pGetShaderiv(shader, GL_COMPILE_STATUS_, &ok);
    if (!ok) {
        char log[2048] = "";
        pGetShaderInfoLog(shader, sizeof log, NULL, log);
        die("shader does not compile:\n", log);
    }
    return shader;
}

#ifdef __ANDROID__
/* OpenGL ES 3.0 cannot be asked how large a texture is. */
#define TEXTURES 8192
static int texture_sizes[TEXTURES][2];
static void remember_size(GLuint texture, int width, int height) {
    if (texture < TEXTURES) texture_sizes[texture][0] = width, texture_sizes[texture][1] = height;
}
#else
static void remember_size(GLuint texture, int width, int height) {
    (void)texture, (void)width, (void)height;
}
#endif

static GLuint make_texture(const unsigned char* rgba, int width, int height) {
    GLuint texture = 0;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    remember_size(texture, width, height);
    glBindTexture(GL_TEXTURE_2D, white);
    return texture;
}

uint32_t gfx_shader(const char* vertex, const char* fragment) {
    if (!context) die("open a window before making a shader", "");
    GLuint v = compile(GL_VERTEX_SHADER_, vertex), f = compile(GL_FRAGMENT_SHADER_, fragment);
    GLuint program = pCreateProgram();
    GLint ok = 0;
    pAttachShader(program, v);
    pAttachShader(program, f);
    pBindAttribLocation(program, 0, "position");
    pBindAttribLocation(program, 1, "color");
    pBindAttribLocation(program, 2, "uv");
    pLinkProgram(program);
    pGetProgramiv(program, GL_LINK_STATUS_, &ok);
    if (!ok) {
        char log[2048] = "";
        pGetProgramInfoLog(program, sizeof log, NULL, log);
        die("shader does not link:\n", log);
    }
    pDeleteShader(v);
    pDeleteShader(f);
    return program;
}

static void set_up(void) {
    static const char* vertex_source =
        "#version 330\nin vec2 position; in vec3 color; in vec2 uv; out vec3 tone; out vec2 at;\n"
        "void main() { tone = color; at = uv; gl_Position = vec4(position, 0.0, 1.0); }\n";
    static const char* fragment_source =
        "#version 330\nin vec3 tone; in vec2 at; uniform sampler2D image; out vec4 pixel;\n"
        "void main() { pixel = texture(image, at) * vec4(tone, 1.0); }\n";
    GLuint array, buffer;
    pGenVertexArrays(1, &array);
    pBindVertexArray(array);
    pGenBuffers(1, &buffer);
    pBindBuffer(GL_ARRAY_BUFFER_, buffer);
    pEnableVertexAttribArray(0);
    pEnableVertexAttribArray(1);
    pEnableVertexAttribArray(2);
    pVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 7 * sizeof(float), (void*)0);
    pVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 7 * sizeof(float), (void*)(2 * sizeof(float)));
    pVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, 7 * sizeof(float), (void*)(5 * sizeof(float)));
    flat_array = array;
    flat_buffer = buffer;
    reset_3d();
    /* Plain triangles are textured with a single white pixel. */
    const unsigned char one[4] = {255, 255, 255, 255};
    white = make_texture(one, 1, 1);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    basic = current = gfx_shader(vertex_source, fragment_source);
    pUseProgram(current);
    glBindTexture(GL_TEXTURE_2D, white);
}

#ifndef __ANDROID__
bool gfx_open(const char* title, int32_t width, int32_t height, bool visible) {
    if (window || width < 1 || height < 1) return false;

    WNDCLASSW kind;
    memset(&kind, 0, sizeof kind);
    kind.style = CS_OWNDC;
    kind.lpfnWndProc = on_message;
    kind.hInstance = GetModuleHandleW(NULL);
    kind.hCursor = LoadCursor(NULL, IDC_ARROW);
    kind.lpszClassName = L"dustinc";
    RegisterClassW(&kind);

    wchar_t name[256];
    if (!MultiByteToWideChar(CP_UTF8, 0, title, -1, name, 256)) name[0] = 0;
    RECT area = {0, 0, width, height};
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRect(&area, style, FALSE);
    window = CreateWindowW(L"dustinc", name, style, CW_USEDEFAULT, CW_USEDEFAULT,
                           area.right - area.left, area.bottom - area.top, NULL, NULL,
                           kind.hInstance, NULL);
    if (!window) return false;
    device = GetDC(window);

    PIXELFORMATDESCRIPTOR format;
    memset(&format, 0, sizeof format);
    format.nSize = sizeof format;
    format.nVersion = 1;
    format.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    format.iPixelType = PFD_TYPE_RGBA;
    format.cColorBits = 32;
    format.cDepthBits = 24;
    if (!SetPixelFormat(device, ChoosePixelFormat(device, &format), &format) ||
        !(context = wglCreateContext(device)) || !wglMakeCurrent(device, context)) {
        gfx_close();
        return false;
    }
    bool complete = true;
#define LOAD(result, function, params)                                        \
    {                                                                         \
        PROC found = wglGetProcAddress("gl" #function);                       \
        memcpy(&p##function, &found, sizeof found);                           \
        complete = complete && found != NULL;                                 \
    }
    GL_FUNCTIONS(LOAD)
    if (!complete) { /* the driver is older than OpenGL 3.3 */
        gfx_close();
        return false;
    }
    size_x = width;
    size_y = height;
    closed = false;

    set_up();
    glViewport(0, 0, width, height);
    if (visible) ShowWindow(window, SW_SHOW);
    return true;
}

bool gfx_poll(void) {
    MSG message;
    while (PeekMessageW(&message, NULL, 0, 0, PM_REMOVE)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return window != NULL && !closed;
}

void gfx_present(void) {
    if (device) SwapBuffers(device);
}

void gfx_close(void) {
    if (context) {
        wglMakeCurrent(NULL, NULL);
        wglDeleteContext(context); /* frees the shaders and buffers too */
    }
    if (window) {
        ReleaseDC(window, device);
        DestroyWindow(window);
    }
    for (int i = 0; i < CACHED; ++i) free(cache[i].text);
    memset(cache, 0, sizeof cache);
    free(vertices);
    vertices = NULL;
    count = capacity = 0;
    context = NULL;
    device = NULL;
    window = NULL;
}
#endif

#ifdef __ANDROID__
static void black_bars(void);
#endif

void gfx_clear(double r, double g, double b) {
    if (!context) return;
#ifdef __ANDROID__
    black_bars();
#endif
    glClearColor((float)r, (float)g, (float)b, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
}

static void add_vertex(double x, double y, double r, double g, double b, double u, double v) {
    if (count + 7 > capacity) {
        capacity = capacity ? capacity * 2 : 160;
        vertices = (float*)realloc(vertices, capacity * sizeof(float));
        if (!vertices) die("out of memory", "");
    }
    const double values[7] = {x, y, r, g, b, u, v};
    for (int i = 0; i < 7; ++i) vertices[count++] = (float)values[i];
}

void gfx_vertex(double x, double y, double r, double g, double b) {
    add_vertex(x, y, r, g, b, 0.0, 0.0);
}

void gfx_draw(void) {
    if (context && count) {
        pBufferData(GL_ARRAY_BUFFER_, (ptrdiff_t)(count * sizeof(float)), vertices,
                    GL_STREAM_DRAW_);
        glDrawArrays(GL_TRIANGLES, 0, (GLsizei)(count / 7));
    }
    count = 0;
}

/* 0 selects the built-in shader that only passes the colour on. */
void gfx_use(uint32_t program) {
    if (!context) return;
    current = program ? program : basic;
    pUseProgram(current);
}

void gfx_uniform(const char* name, double value) {
    if (context) pUniform1f(pGetUniformLocation(current, name), (float)value);
}

#ifndef __ANDROID__
/* A Windows virtual key: 27 is Escape, 65 is A, 37..40 are the arrows. */
bool gfx_key(int32_t code) {
    return window && GetForegroundWindow() == window && (GetAsyncKeyState(code) & 0x8000) != 0;
}

double gfx_time(void) {
    LARGE_INTEGER now, rate;
    static LARGE_INTEGER first;
    QueryPerformanceFrequency(&rate);
    QueryPerformanceCounter(&now);
    if (!first.QuadPart) first = now;
    return (double)(now.QuadPart - first.QuadPart) / (double)rate.QuadPart;
}

/* 0xRRGGBB of the frame being drawn; (0, 0) is the top left corner. */
uint32_t gfx_pixel(int32_t x, int32_t y) {
    unsigned char c[4] = {0, 0, 0, 0};
    if (!context || x < 0 || y < 0 || x >= size_x || y >= size_y) return 0;
    glReadPixels(x, size_y - 1 - y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, c);
    return (uint32_t)c[0] << 16 | (uint32_t)c[1] << 8 | c[2];
}

bool gfx_save_bmp(const char* path) {
    if (!context) return false;
    const uint32_t row = ((uint32_t)size_x * 3 + 3) & ~3u, bytes = row * (uint32_t)size_y;
    unsigned char* data = (unsigned char*)calloc(bytes, 1);
    wchar_t name[1024];
    if (!data || !MultiByteToWideChar(CP_UTF8, 0, path, -1, name, 1024)) {
        free(data);
        return false;
    }
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadPixels(0, 0, size_x, size_y, 0x80E0 /* GL_BGR */, GL_UNSIGNED_BYTE, data);
    BITMAPFILEHEADER file;
    BITMAPINFOHEADER info;
    memset(&file, 0, sizeof file);
    memset(&info, 0, sizeof info);
    file.bfType = 0x4D42;
    file.bfOffBits = sizeof file + sizeof info;
    file.bfSize = file.bfOffBits + bytes;
    info.biSize = sizeof info;
    info.biWidth = size_x;
    info.biHeight = size_y;
    info.biPlanes = 1;
    info.biBitCount = 24;
    DWORD written = 0;
    bool ok = false;
    HANDLE out = CreateFileW(name, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                             NULL);
    if (out != INVALID_HANDLE_VALUE) {
        ok = WriteFile(out, &file, sizeof file, &written, NULL) &&
             WriteFile(out, &info, sizeof info, &written, NULL) &&
             WriteFile(out, data, bytes, &written, NULL);
        CloseHandle(out);
    }
    free(data);
    return ok;
}

/* The mouse in the coordinates of the window: -1..1, y up. */
static void mouse(double* x, double* y) {
    POINT at = {0, 0};
    *x = *y = 0.0;
    if (!window || !GetCursorPos(&at) || !ScreenToClient(window, &at)) return;
    *x = 2.0 * at.x / size_x - 1.0;
    *y = 1.0 - 2.0 * at.y / size_y;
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

bool gfx_mouse_down(void) { return gfx_key(VK_LBUTTON); }
#endif

/* One letter per pixel, rows from the top. '.' is transparent. */
uint32_t gfx_texture(const char* pixels, int32_t width, int32_t height) {
    static const char letters[] = "kwrgbyonspc";
    static const uint32_t colors[] = {0x101018, 0xF4F4F4, 0xE0484C, 0x4CC060, 0x4C7CE8, 0xFFE45C,
                                      0xF59440, 0x8C5A3C, 0x8890A0, 0x9C64C8, 0x78D8F0};
    if (!context) die("open a window before making a texture", "");
    if (width < 1 || height < 1 || width > 1024 || height > 1024 ||
        strlen(pixels) != (size_t)width * (size_t)height)
        die("a texture needs width * height letters", "");
    unsigned char* data = (unsigned char*)calloc((size_t)width * (size_t)height, 4);
    if (!data) die("out of memory", "");
    for (int i = 0; i < width * height; ++i) {
        const char* found = strchr(letters, pixels[i]);
        if (pixels[i] == '.') continue;
        if (!found) die("unknown colour letter in a texture", "");
        const uint32_t c = colors[found - letters];
        data[4 * i] = (unsigned char)(c >> 16);
        data[4 * i + 1] = (unsigned char)(c >> 8);
        data[4 * i + 2] = (unsigned char)c;
        data[4 * i + 3] = 255;
    }
    const GLuint texture = make_texture(data, width, height);
    free(data);
    return texture;
}

/* Draws the texture centred on (x, y), over what has been drawn so far. */
void gfx_sprite(uint32_t texture, double x, double y, double width, double height) {
    if (!context) return;
    gfx_draw();
    const double l = x - width / 2, r = x + width / 2, b = y - height / 2, t = y + height / 2;
    add_vertex(l, t, 1, 1, 1, 0, 0);
    add_vertex(l, b, 1, 1, 1, 0, 1);
    add_vertex(r, b, 1, 1, 1, 1, 1);
    add_vertex(l, t, 1, 1, 1, 0, 0);
    add_vertex(r, b, 1, 1, 1, 1, 1);
    add_vertex(r, t, 1, 1, 1, 1, 0);
    glBindTexture(GL_TEXTURE_2D, texture);
    gfx_draw();
    glBindTexture(GL_TEXTURE_2D, white);
}

#ifndef __ANDROID__
/* ---- image files, read by GDI+, which is part of Windows ---- */

typedef struct {
    UINT32 version;
    void* callback;
    BOOL no_thread, no_codecs;
} plus_input;
typedef struct {
    UINT width, height;
    INT stride, format;
    void* first;
    UINT_PTR reserved;
} plus_bits;
typedef struct {
    INT x, y, width, height;
} plus_area;

#define PLUS_FUNCTIONS(X)                                                             \
    X(GdiplusStartup, (ULONG_PTR*, const plus_input*, void*))                         \
    X(GdipCreateBitmapFromFile, (const wchar_t*, void**))                             \
    X(GdipGetImageWidth, (void*, UINT*))                                              \
    X(GdipGetImageHeight, (void*, UINT*))                                             \
    X(GdipBitmapLockBits, (void*, const plus_area*, UINT, INT, plus_bits*))           \
    X(GdipBitmapUnlockBits, (void*, plus_bits*))                                      \
    X(GdipDisposeImage, (void*))

#define DECLARE_PLUS(name, params) static int(WINAPI* p##name) params;
PLUS_FUNCTIONS(DECLARE_PLUS)

static bool start_images(void) {
    static int state; /* 0 not tried, 1 ready, -1 unavailable */
    if (state) return state > 0;
    state = -1;
    HMODULE library = LoadLibraryW(L"gdiplus.dll");
    if (!library) return false;
    bool complete = true;
#define LOAD_PLUS(name, params)                        \
    {                                                  \
        FARPROC found = GetProcAddress(library, #name);\
        memcpy(&p##name, &found, sizeof found);        \
        complete = complete && found != NULL;          \
    }
    PLUS_FUNCTIONS(LOAD_PLUS)
    ULONG_PTR token;
    const plus_input input = {1, NULL, FALSE, FALSE};
    if (complete && pGdiplusStartup(&token, &input, NULL) == 0) state = 1;
    return state > 0;
}

/* A texture from a PNG, JPEG, BMP or GIF file; 0 if it cannot be read. */
uint32_t gfx_image(const char* path) {
    wchar_t name[1024];
    void* picture = NULL;
    UINT width = 0, height = 0;
    plus_bits bits;
    GLuint texture = 0;
    if (!context) die("open a window before loading an image", "");
    if (!start_images() || !MultiByteToWideChar(CP_UTF8, 0, path, -1, name, 1024) ||
        pGdipCreateBitmapFromFile(name, &picture) != 0)
        return 0;
    pGdipGetImageWidth(picture, &width);
    pGdipGetImageHeight(picture, &height);
    const plus_area all = {0, 0, (INT)width, (INT)height};
    if (width >= 1 && height >= 1 && width <= 4096 && height <= 4096 &&
        pGdipBitmapLockBits(picture, &all, 1 /* read */, 0x26200A /* 32-bit ARGB */, &bits) == 0) {
        unsigned char* data = (unsigned char*)malloc((size_t)width * height * 4);
        if (!data) die("out of memory", "");
        for (UINT y = 0; y < height; ++y) {
            const unsigned char* from = (const unsigned char*)bits.first + (ptrdiff_t)bits.stride * (ptrdiff_t)y;
            unsigned char* to = data + (size_t)y * width * 4;
            for (UINT x = 0; x < width; ++x, from += 4, to += 4) { /* BGRA to RGBA */
                to[0] = from[2];
                to[1] = from[1];
                to[2] = from[0];
                to[3] = from[3];
            }
        }
        texture = make_texture(data, (int)width, (int)height);
        free(data);
        pGdipBitmapUnlockBits(picture, &bits);
    }
    pGdipDisposeImage(picture);
    return texture;
}

#endif

#ifdef __ANDROID__
static int32_t texture_size(uint32_t texture, int which) {
    return context && texture && texture < TEXTURES ? texture_sizes[texture][which] : 0;
}
int32_t gfx_texture_width(uint32_t texture) { return texture_size(texture, 0); }
int32_t gfx_texture_height(uint32_t texture) { return texture_size(texture, 1); }
#else
static int32_t texture_size(uint32_t texture, GLenum which) {
    GLint value = 0;
    if (!context || !texture) return 0;
    glBindTexture(GL_TEXTURE_2D, texture);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, which, &value);
    glBindTexture(GL_TEXTURE_2D, white);
    return value;
}
int32_t gfx_texture_width(uint32_t texture) { return texture_size(texture, GL_TEXTURE_WIDTH); }
int32_t gfx_texture_height(uint32_t texture) { return texture_size(texture, GL_TEXTURE_HEIGHT); }
#endif

/* ---- text, drawn by Windows with its own font, so any alphabet works ---- */

#ifndef __ANDROID__
/* A new texture of white letters; `room` gets its size. 0 if there is nothing. */
static GLuint draw_line(const char* text, int32_t size, int* out_width, int* out_height) {
    const int length = MultiByteToWideChar(CP_UTF8, 0, text, -1, NULL, 0);
    if (length < 2 || length > 1024) return 0;
    wchar_t wide[1024];
    MultiByteToWideChar(CP_UTF8, 0, text, -1, wide, 1024);
    HDC canvas = CreateCompatibleDC(NULL);
    HFONT font = CreateFontW(-size, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                             DEFAULT_PITCH, L"Segoe UI");
    SelectObject(canvas, font);
    SIZE room = {0, 0};
    GetTextExtentPoint32W(canvas, wide, length - 1, &room);
    GLuint made = 0;
    if (room.cx >= 1 && room.cy >= 1 && room.cx <= 4096) {
        BITMAPINFO info;
        memset(&info, 0, sizeof info);
        info.bmiHeader.biSize = sizeof info.bmiHeader;
        info.bmiHeader.biWidth = room.cx;
        info.bmiHeader.biHeight = -room.cy; /* rows from the top */
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        unsigned char* pixels = NULL;
        HBITMAP bitmap = CreateDIBSection(canvas, &info, DIB_RGB_COLORS, (void**)&pixels, NULL, 0);
        if (bitmap) {
            HGDIOBJ before = SelectObject(canvas, bitmap);
            SetTextColor(canvas, RGB(255, 255, 255));
            SetBkColor(canvas, RGB(0, 0, 0));
            TextOutW(canvas, 0, 0, wide, length - 1);
            GdiFlush();
            for (long i = 0; i < (long)room.cx * room.cy; ++i) {
                unsigned char* at = pixels + 4 * i;
                at[3] = at[2];
                at[0] = at[1] = at[2] = 255;
            }
            made = make_texture(pixels, room.cx, room.cy);
            *out_width = room.cx;
            *out_height = room.cy;
            SelectObject(canvas, before);
            DeleteObject(bitmap);
        }
    }
    DeleteDC(canvas);
    DeleteObject(font);
    return made;
}
#else
static GLuint draw_line(const char* text, int32_t size, int* out_width, int* out_height);
#endif

/* White letters on black; the brightness becomes the opacity. */
static line_picture* picture_of(const char* text, int32_t size) {
    line_picture* oldest = &cache[0];
    for (int i = 0; i < CACHED; ++i) {
        if (cache[i].text && cache[i].size == size && !strcmp(cache[i].text, text)) {
            cache[i].used = ++clock_of_use;
            return &cache[i];
        }
        if (cache[i].used < oldest->used) oldest = &cache[i];
    }
    if (size < 4 || size > 256) return NULL;
    int width = 0, height = 0;
    const GLuint made = draw_line(text, size, &width, &height);
    if (!made) return NULL;
    if (oldest->text) glDeleteTextures(1, &oldest->texture);
    free(oldest->text);
    oldest->text = (char*)malloc(strlen(text) + 1);
    if (!oldest->text) die("out of memory", "");
    strcpy(oldest->text, text);
    oldest->size = size;
    oldest->width = (int)(width / scale + 0.5);
    oldest->height = (int)(height / scale + 0.5);
    oldest->texture = made;
    oldest->used = ++clock_of_use;
    return oldest;
}

int32_t gfx_text_width(const char* text, int32_t size) {
    if (!context) return 0;
    const line_picture* picture = picture_of(text, size);
    return picture ? picture->width : 0;
}

/* One line with its top left corner at (x, y); size is its height in pixels. */
void gfx_text(const char* text, double x, double y, int32_t size, double r, double g, double b) {
    if (!context) return;
    gfx_draw();
    const line_picture* picture = picture_of(text, size);
    if (!picture) return;
    /* Start on a whole pixel, or the letters blur. */
    const int left_pixel = (int)((x + 1.0) * size_x / 2.0 + 0.5);
    const int top_pixel = (int)((1.0 - y) * size_y / 2.0 + 0.5);
    const double left = 2.0 * left_pixel / size_x - 1.0, top = 1.0 - 2.0 * top_pixel / size_y;
    const double right = left + 2.0 * picture->width / size_x;
    const double bottom = top - 2.0 * picture->height / size_y;
    add_vertex(left, top, r, g, b, 0, 0);
    add_vertex(left, bottom, r, g, b, 0, 1);
    add_vertex(right, bottom, r, g, b, 1, 1);
    add_vertex(left, top, r, g, b, 0, 0);
    add_vertex(right, bottom, r, g, b, 1, 1);
    add_vertex(right, top, r, g, b, 1, 0);
    glBindTexture(GL_TEXTURE_2D, picture->texture);
    gfx_draw();
    glBindTexture(GL_TEXTURE_2D, white);
}

/* ---- 3D ---- */

#define MESHES 1024
#define GL_STATIC_DRAW_ 0x88E4
#define PI 3.14159265358979323846

typedef struct {
    GLuint array, buffer;
    GLsizei count;
} mesh;

static mesh meshes[MESHES];
static uint32_t mesh_count;
static GLuint solid; /* the 3D shader */
static float* corners; /* position, normal, colour of the mesh being made */
static size_t used, room;
static double eye[3], target[3], lens, light[3], shade;

static void reset_3d(void) { /* the context is new: nothing of the old one survives */
    mesh_count = 0;
    solid = 0;
    used = 0;
    eye[0] = 0, eye[1] = 0, eye[2] = 4;
    target[0] = target[1] = target[2] = 0;
    lens = 60;
    light[0] = 0.4, light[1] = 0.8, light[2] = 0.6;
    shade = 0.3;
}

void gfx3d_vertex(double x, double y, double z, double nx, double ny, double nz, double r,
                  double g, double b) {
    const double values[9] = {x, y, z, nx, ny, nz, r, g, b};
    if (used + 9 > room) {
        if (room > (1u << 24)) die("a model is too large", "");
        room = room ? room * 2 : 900;
        corners = (float*)realloc(corners, room * sizeof(float));
        if (!corners) die("out of memory", "");
    }
    for (int i = 0; i < 9; ++i) corners[used++] = (float)values[i];
}

static void cross(const double* a, const double* b, double* out) {
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}
static double dot(const double* a, const double* b) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}
static void unit(double* v) {
    const double length = sqrt(dot(v, v));
    if (length > 1e-12) v[0] /= length, v[1] /= length, v[2] /= length;
}

/* Corners counter-clockwise seen from outside; the normal follows from that. */
void gfx3d_triangle(double ax, double ay, double az, double bx, double by, double bz, double cx,
                    double cy, double cz, double r, double g, double b) {
    const double u[3] = {bx - ax, by - ay, bz - az}, v[3] = {cx - ax, cy - ay, cz - az};
    double n[3];
    cross(u, v, n);
    unit(n);
    gfx3d_vertex(ax, ay, az, n[0], n[1], n[2], r, g, b);
    gfx3d_vertex(bx, by, bz, n[0], n[1], n[2], r, g, b);
    gfx3d_vertex(cx, cy, cz, n[0], n[1], n[2], r, g, b);
}

/* The vertices given since the last mesh become a model; 0 if there are none. */
uint32_t gfx3d_mesh(void) {
    if (!context) die("open a window before making a model", "");
    if (!used || used % 27 || mesh_count == MESHES) {
        used = 0;
        return 0;
    }
    mesh* m = &meshes[mesh_count];
    pGenVertexArrays(1, &m->array);
    pBindVertexArray(m->array);
    pGenBuffers(1, &m->buffer);
    pBindBuffer(GL_ARRAY_BUFFER_, m->buffer);
    pBufferData(GL_ARRAY_BUFFER_, (ptrdiff_t)(used * sizeof(float)), corners, GL_STATIC_DRAW_);
    for (int i = 0; i < 3; ++i) {
        pEnableVertexAttribArray((GLuint)i);
        pVertexAttribPointer((GLuint)i, 3, GL_FLOAT, GL_FALSE, 9 * sizeof(float),
                             (void*)(size_t)(3 * i * sizeof(float)));
    }
    m->count = (GLsizei)(used / 9);
    used = 0;
    pBindVertexArray(flat_array);
    pBindBuffer(GL_ARRAY_BUFFER_, flat_buffer);
    return ++mesh_count;
}

int32_t gfx3d_size(uint32_t which) {
    return which >= 1 && which <= mesh_count ? meshes[which - 1].count / 3 : 0;
}

void gfx3d_camera(double x, double y, double z, double at_x, double at_y, double at_z) {
    eye[0] = x, eye[1] = y, eye[2] = z;
    target[0] = at_x, target[1] = at_y, target[2] = at_z;
}
void gfx3d_lens(double degrees) { lens = degrees < 1 ? 1 : degrees > 170 ? 170 : degrees; }
void gfx3d_light(double x, double y, double z, double ambient) {
    light[0] = x, light[1] = y, light[2] = z;
    shade = ambient < 0 ? 0 : ambient > 1 ? 1 : ambient;
}

/* 4x4 matrices by columns, as OpenGL reads them. out may not be a or b. */
static void multiply(const double* a, const double* b, double* out) {
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r) {
            double sum = 0;
            for (int i = 0; i < 4; ++i) sum += a[i * 4 + r] * b[c * 4 + i];
            out[c * 4 + r] = sum;
        }
}
static void identity(double* m) {
    memset(m, 0, 16 * sizeof(double));
    m[0] = m[5] = m[10] = m[15] = 1;
}
/* Turns around one axis (0 x, 1 y, 2 z), in radians. */
static void turn(double* m, int axis, double angle) {
    const int a = (axis + 1) % 3, b = (axis + 2) % 3;
    identity(m);
    m[a * 4 + a] = m[b * 4 + b] = cos(angle);
    m[a * 4 + b] = sin(angle);
    m[b * 4 + a] = -sin(angle);
}

static void camera_matrix(double* out) {
    double forward[3] = {target[0] - eye[0], target[1] - eye[1], target[2] - eye[2]};
    double up[3] = {0, 1, 0}, side[3], above[3], view[16], projection[16];
    unit(forward);
    if (fabs(forward[1]) > 0.999) up[1] = 0, up[2] = -1; /* looking straight down or up */
    cross(forward, up, side);
    unit(side);
    cross(side, forward, above);
    identity(view);
    for (int i = 0; i < 3; ++i) {
        view[i * 4] = side[i];
        view[i * 4 + 1] = above[i];
        view[i * 4 + 2] = -forward[i];
    }
    view[12] = -dot(side, eye);
    view[13] = -dot(above, eye);
    view[14] = dot(forward, eye);
    const double near_at = 0.1, far_at = 1000, f = 1.0 / tan(lens * PI / 360.0);
    memset(projection, 0, sizeof projection);
    projection[0] = f * size_y / size_x;
    projection[5] = f;
    projection[10] = (far_at + near_at) / (near_at - far_at);
    projection[11] = -1;
    projection[14] = 2 * far_at * near_at / (near_at - far_at);
    multiply(projection, view, out);
}

static void send_matrix(const char* name, const double* m) {
    float values[16];
    for (int i = 0; i < 16; ++i) values[i] = (float)m[i];
    pUniformMatrix4fv(pGetUniformLocation(solid, name), 1, GL_FALSE, values);
}

static GLuint solid_shader(void) {
    static const char* vertex =
        "#version 330\nlayout(location = 0) in vec3 position; layout(location = 1) in vec3 facing;\n"
        "layout(location = 2) in vec3 paint; uniform mat4 whole; uniform mat4 model;\n"
        "out vec3 normal; out vec3 tone;\n"
        "void main() { normal = mat3(model) * facing; tone = paint;\n"
        "  gl_Position = whole * model * vec4(position, 1.0); }\n";
    static const char* fragment =
        "#version 330\nin vec3 normal; in vec3 tone; out vec4 pixel;\n"
        "uniform vec3 light; uniform float ambient;\n"
        "void main() { float lit = max(dot(normalize(normal), light), 0.0);\n"
        "  pixel = vec4(tone * (ambient + (1.0 - ambient) * lit), 1.0); }\n";
    GLuint v = compile(GL_VERTEX_SHADER_, vertex), f = compile(GL_FRAGMENT_SHADER_, fragment);
    GLuint program = pCreateProgram();
    GLint ok = 0;
    pAttachShader(program, v);
    pAttachShader(program, f);
    pLinkProgram(program);
    pGetProgramiv(program, GL_LINK_STATUS_, &ok);
    if (!ok) die("the 3D shader does not link", "");
    pDeleteShader(v);
    pDeleteShader(f);
    return program;
}

/* Turns are in radians: around z first, then x, then y (heading). */
void gfx3d_draw(uint32_t which, double x, double y, double z, double turn_x, double turn_y,
                double turn_z, double scale) {
    double whole[16], model[16], around[3][16], part[16], twice[16];
    if (!context || which < 1 || which > mesh_count) return;
    gfx_draw(); /* 2D triangles already given stay underneath */
    if (!solid) solid = solid_shader();
    pUseProgram(solid);
    camera_matrix(whole);
    turn(around[0], 0, turn_x);
    turn(around[1], 1, turn_y);
    turn(around[2], 2, turn_z);
    multiply(around[1], around[0], part);
    multiply(part, around[2], twice);
    for (int i = 0; i < 12; ++i) twice[i] *= scale; /* the three columns of axes */
    identity(model);
    memcpy(model, twice, 12 * sizeof(double));
    model[12] = x, model[13] = y, model[14] = z;
    send_matrix("whole", whole);
    send_matrix("model", model);
    double towards[3] = {light[0], light[1], light[2]};
    unit(towards);
    pUniform3f(pGetUniformLocation(solid, "light"), (float)towards[0], (float)towards[1],
               (float)towards[2]);
    pUniform1f(pGetUniformLocation(solid, "ambient"), (float)shade);
    pBindVertexArray(meshes[which - 1].array);
    glEnable(GL_DEPTH_TEST);
    glDrawArrays(GL_TRIANGLES, 0, meshes[which - 1].count);
    glDisable(GL_DEPTH_TEST);
    pBindVertexArray(flat_array);
    pBindBuffer(GL_ARRAY_BUFFER_, flat_buffer);
    pUseProgram(current);
}

/* ---- Wavefront .obj: "v x y z", "vn x y z" and "f a b c ..." ---- */

#ifndef __ANDROID__
FILE* __cdecl _wfopen(const wchar_t*, const wchar_t*); /* hidden in strict C99 */

static FILE* open_model(const char* path, unsigned char** keep) {
    wchar_t name[1024];
    *keep = NULL;
    if (!MultiByteToWideChar(CP_UTF8, 0, path, -1, name, 1024)) return NULL;
    return _wfopen(name, L"rb");
}
#else
static FILE* open_model(const char* path, unsigned char** keep);
#endif

typedef struct {
    double* at;
    long count, room;
} points;

static void keep_point(points* p, const double* v) {
    if (p->count == p->room) {
        p->room = p->room ? p->room * 2 : 256;
        p->at = (double*)realloc(p->at, (size_t)p->room * 3 * sizeof(double));
        if (!p->at) die("out of memory", "");
    }
    memcpy(p->at + 3 * p->count++, v, 3 * sizeof(double));
}

/* Indices count from 1; negative ones count back from the last. -1: none. */
static long index_of(long written, long count) {
    const long i = written > 0 ? written - 1 : written < 0 ? count + written : -1;
    return i >= 0 && i < count ? i : -1;
}

uint32_t gfx3d_load(const char* path, double r, double g, double b) {
    unsigned char* keep = NULL;
    char line[1024];
    points places = {0, 0, 0}, normals = {0, 0, 0};
    bool good = true;
    if (!context) die("open a window before loading a model", "");
    FILE* file = open_model(path, &keep);
    if (!file) return 0;
    used = 0;
    while (good && fgets(line, sizeof line, file)) {
        double v[3];
        if (line[0] == 'v' && line[1] == ' ') {
            good = sscanf(line + 2, "%lf %lf %lf", &v[0], &v[1], &v[2]) == 3;
            if (good) keep_point(&places, v);
        } else if (line[0] == 'v' && line[1] == 'n') {
            good = sscanf(line + 2, "%lf %lf %lf", &v[0], &v[1], &v[2]) == 3;
            if (good) keep_point(&normals, v);
        } else if (line[0] == 'f' && line[1] == ' ') {
            /* A face is a fan of triangles around its first corner. */
            long first[2], last[2], now[2];
            int seen = 0;
            for (char* word = strtok(line + 2, " \t\r\n"); word && good;
                 word = strtok(NULL, " \t\r\n")) {
                const char* slash = strchr(word, '/');
                const char* third = slash ? strchr(slash + 1, '/') : NULL;
                now[0] = index_of(strtol(word, NULL, 10), places.count);
                now[1] = third ? index_of(strtol(third + 1, NULL, 10), normals.count) : -1;
                good = now[0] >= 0;
                if (!good) break;
                if (seen == 0) memcpy(first, now, sizeof now);
                if (seen >= 2) {
                    const long* corner[3] = {first, last, now};
                    const double* p[3];
                    for (int i = 0; i < 3; ++i) p[i] = places.at + 3 * corner[i][0];
                    if (first[1] >= 0 && last[1] >= 0 && now[1] >= 0) {
                        for (int i = 0; i < 3; ++i) {
                            const double* n = normals.at + 3 * corner[i][1];
                            gfx3d_vertex(p[i][0], p[i][1], p[i][2], n[0], n[1], n[2], r, g, b);
                        }
                    } else {
                        gfx3d_triangle(p[0][0], p[0][1], p[0][2], p[1][0], p[1][1], p[1][2],
                                       p[2][0], p[2][1], p[2][2], r, g, b);
                    }
                }
                memcpy(last, now, sizeof now);
                ++seen;
            }
        }
    }
    fclose(file);
    free(keep);
    free(places.at);
    free(normals.at);
    if (!good) used = 0;
    return gfx3d_mesh();
}

#ifdef __ANDROID__
#include "gfx_android.inc"
#endif
