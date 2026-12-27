use std::ffi::CString;

#[link(name = "gfx")]
extern "C" {
    fn gfx_open(title: *const i8, width: i32, height: i32, visible: bool) -> bool;
    fn gfx_close();
    fn gfx_shader(vertex: *const i8, fragment: *const i8) -> u32;
    fn gfx_use(program: u32);
    fn gfx_uniform(name: *const i8, value: f64);
    fn gfx_vertex(x: f64, y: f64, r: f64, g: f64, b: f64);
    fn gfx_draw();
    fn gfx_pixel(x: i32, y: i32) -> u32;
    fn gfx_time() -> f64;
}

const VERTEX: &str =
    "#version 330\nin vec2 position; void main() { gl_Position = vec4(position, 0.0, 1.0); }\n";
const FRAGMENT: &str =
    "#version 330\nuniform float seed; out vec4 pixel;\n\
void main() {\n\
    vec2 p = (gl_FragCoord.xy / vec2(1280.0, 720.0)) * 4.0 - vec2(2.0);\n\
    vec2 c = vec2(-0.7269 + 0.00001 * seed, 0.1889);\n\
    vec2 z = p;\n\
    int n = 0;\n\
    for (int i = 0; i < 300; i++) {\n\
        float x = z.x * z.x - z.y * z.y + c.x;\n\
        float y = 2.0 * z.x * z.y + c.y;\n\
        z = vec2(x, y);\n\
        if (z.x * z.x + z.y * z.y > 16.0) break;\n\
        n = i;\n\
    }\n\
    float v = float(n) / 300.0;\n\
    pixel = vec4(v, v * 0.5, 1.0 - v, 1.0);\n\
}\n";

fn main() {
    let vertex = CString::new(VERTEX).unwrap();
    let fragment = CString::new(FRAGMENT).unwrap();
    let seed = CString::new("seed").unwrap();
    let title = CString::new("gpu").unwrap();
    unsafe {
        if !gfx_open(title.as_ptr(), 1280, 720, false) {
            eprintln!("cannot open OpenGL 3.3");
            std::process::exit(1);
        }
        let program = gfx_shader(vertex.as_ptr(), fragment.as_ptr());
        gfx_use(program);
        let frames = 12000;
        let mut checksum: u64 = 0;
        let start = gfx_time();
        for frame in 0..frames {
            gfx_uniform(seed.as_ptr(), (frame % 60) as f64);
            gfx_vertex(-1.0, -1.0, 0.0, 0.0, 0.0);
            gfx_vertex(1.0, -1.0, 0.0, 0.0, 0.0);
            gfx_vertex(1.0, 1.0, 0.0, 0.0, 0.0);
            gfx_vertex(-1.0, -1.0, 0.0, 0.0, 0.0);
            gfx_vertex(1.0, 1.0, 0.0, 0.0, 0.0);
            gfx_vertex(-1.0, 1.0, 0.0, 0.0, 0.0);
            gfx_draw();
            checksum += gfx_pixel(640, 360) as u64;
        }
        let elapsed = gfx_time() - start;
        gfx_close();
        println!("{} {} {}", frames, (elapsed * 1000.0) as i64, checksum);
    }
}
