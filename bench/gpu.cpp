#include <cstdint>
#include <cstdio>

extern "C" {
#include "gfx.h"
}

static const char *VERTEX =
    "#version 330\nin vec2 position; void main() { gl_Position = vec4(position, 0.0, 1.0); }\n";
static const char *FRAGMENT =
    "#version 330\nuniform float seed; out vec4 pixel;\n"
    "void main() {\n"
    "    vec2 p = (gl_FragCoord.xy / vec2(1280.0, 720.0)) * 4.0 - vec2(2.0);\n"
    "    vec2 c = vec2(-0.7269 + 0.00001 * seed, 0.1889);\n"
    "    vec2 z = p;\n"
    "    int n = 0;\n"
    "    for (int i = 0; i < 300; i++) {\n"
    "        float x = z.x * z.x - z.y * z.y + c.x;\n"
    "        float y = 2.0 * z.x * z.y + c.y;\n"
    "        z = vec2(x, y);\n"
    "        if (z.x * z.x + z.y * z.y > 16.0) break;\n"
    "        n = i;\n"
    "    }\n"
    "    float v = float(n) / 300.0;\n"
    "    pixel = vec4(v, v * 0.5, 1.0 - v, 1.0);\n"
    "}\n";

int main() {
    if (!gfx_open("gpu", 1280, 720, false)) {
        std::fprintf(stderr, "cannot open OpenGL 3.3\n");
        return 1;
    }
    uint32_t program = gfx_shader(VERTEX, FRAGMENT);
    gfx_use(program);
    const int frames = 12000;
    unsigned long long checksum = 0;
    double start = gfx_time();
    for (int frame = 0; frame < frames; frame++) {
        gfx_uniform("seed", (double)(frame % 60));
        gfx_vertex(-1.0, -1.0, 0.0, 0.0, 0.0);
        gfx_vertex(1.0, -1.0, 0.0, 0.0, 0.0);
        gfx_vertex(1.0, 1.0, 0.0, 0.0, 0.0);
        gfx_vertex(-1.0, -1.0, 0.0, 0.0, 0.0);
        gfx_vertex(1.0, 1.0, 0.0, 0.0, 0.0);
        gfx_vertex(-1.0, 1.0, 0.0, 0.0, 0.0);
        gfx_draw();
        checksum += gfx_pixel(640, 360);
    }
    double elapsed = gfx_time() - start;
    gfx_close();
    std::printf("%d %d %llu\n", frames, (int)(elapsed * 1000.0), checksum);
    return 0;
}
