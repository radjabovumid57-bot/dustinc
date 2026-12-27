"""GPU benchmark: heavy Mandelbrot fragment shader in a hidden 1280x720 window."""
import ctypes
import pathlib
import sys

root = pathlib.Path(__file__).resolve().parent.parent
dll = ctypes.WinDLL(str(root / "build" / "bench-all" / "gfx.dll"))

dll.gfx_open.argtypes = [ctypes.c_char_p, ctypes.c_int32, ctypes.c_int32, ctypes.c_bool]
dll.gfx_open.restype = ctypes.c_bool
dll.gfx_close.argtypes = []
dll.gfx_close.restype = None
dll.gfx_shader.argtypes = [ctypes.c_char_p, ctypes.c_char_p]
dll.gfx_shader.restype = ctypes.c_uint32
dll.gfx_use.argtypes = [ctypes.c_uint32]
dll.gfx_use.restype = None
dll.gfx_uniform.argtypes = [ctypes.c_char_p, ctypes.c_double]
dll.gfx_uniform.restype = None
dll.gfx_vertex.argtypes = [ctypes.c_double] * 5
dll.gfx_vertex.restype = None
dll.gfx_draw.argtypes = []
dll.gfx_draw.restype = None
dll.gfx_pixel.argtypes = [ctypes.c_int32, ctypes.c_int32]
dll.gfx_pixel.restype = ctypes.c_uint32
dll.gfx_time.argtypes = []
dll.gfx_time.restype = ctypes.c_double

VERTEX = "#version 330\nin vec2 position; void main() { gl_Position = vec4(position, 0.0, 1.0); }\n"
FRAGMENT = """#version 330
uniform float seed; out vec4 pixel;
void main() {
    vec2 p = (gl_FragCoord.xy / vec2(1280.0, 720.0)) * 4.0 - vec2(2.0);
    vec2 c = vec2(-0.7269 + 0.00001 * seed, 0.1889);
    vec2 z = p;
    int n = 0;
    for (int i = 0; i < 300; i++) {
        float x = z.x * z.x - z.y * z.y + c.x;
        float y = 2.0 * z.x * z.y + c.y;
        z = vec2(x, y);
        if (z.x * z.x + z.y * z.y > 16.0) break;
        n = i;
    }
    float v = float(n) / 300.0;
    pixel = vec4(v, v * 0.5, 1.0 - v, 1.0);
}
"""


def main():
    if not dll.gfx_open(b"gpu", 1280, 720, False):
        print("cannot open OpenGL 3.3", file=sys.stderr)
        return 1
    program = dll.gfx_shader(VERTEX.encode(), FRAGMENT.encode())
    dll.gfx_use(program)
    frames = 12000
    checksum = 0
    start = dll.gfx_time()
    for frame in range(frames):
        dll.gfx_uniform(b"seed", float(frame % 60))
        dll.gfx_vertex(-1.0, -1.0, 0.0, 0.0, 0.0)
        dll.gfx_vertex(1.0, -1.0, 0.0, 0.0, 0.0)
        dll.gfx_vertex(1.0, 1.0, 0.0, 0.0, 0.0)
        dll.gfx_vertex(-1.0, -1.0, 0.0, 0.0, 0.0)
        dll.gfx_vertex(1.0, 1.0, 0.0, 0.0, 0.0)
        dll.gfx_vertex(-1.0, 1.0, 0.0, 0.0, 0.0)
        dll.gfx_draw()
        checksum += dll.gfx_pixel(640, 360)
    elapsed = dll.gfx_time() - start
    dll.gfx_close()
    print(frames, int(elapsed * 1000.0), checksum)
    return 0


if __name__ == "__main__":
    sys.exit(main())
