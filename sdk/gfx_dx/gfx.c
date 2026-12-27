#include "gfx.h"

#define INITGUID
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <d3d11shader.h>

#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void die(const char* message, const char* detail) {
    fflush(stdout);
    fprintf(stderr, "gfx: %s%s\n", message, detail);
    exit(101);
}

/* ---- small growable string, used by the GLSL-to-HLSL translator ---- */

typedef struct {
    char* data;
    size_t len, cap;
} sb;

static void sb_add(sb* s, const char* text) {
    size_t n = strlen(text);
    if (s->len + n + 1 > s->cap) {
        s->cap = (s->len + n + 1) * 2;
        s->data = (char*)realloc(s->data, s->cap);
        if (!s->data) die("out of memory", "");
    }
    memcpy(s->data + s->len, text, n + 1);
    s->len += n;
}

static void sb_fmt(sb* s, const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    sb_add(s, buf);
}

static void sb_free(sb* s) {
    free(s->data);
    s->data = NULL;
    s->len = s->cap = 0;
}

/* ---- the window, and the Direct3D 11 device behind it ---- */

static HWND window;
static bool closed;
static int size_x, size_y;          /* the size the program asked for */
static double scale = 1.0;           /* screen pixels per program pixel: always 1 here */

static ID3D11Device* device;
static ID3D11DeviceContext* ctx;
static IDXGISwapChain* swapchain;
static ID3D11Texture2D* canvas_tex;  /* what everything is drawn into */
static ID3D11RenderTargetView* canvas_rtv;
static ID3D11Texture2D* depth_tex;
static ID3D11DepthStencilView* depth_view;
static ID3D11Texture2D* staging;     /* a CPU-readable copy of canvas_tex */
static ID3D11DepthStencilState* depth_on, *depth_off;
static ID3D11BlendState* blend_state;
static ID3D11RasterizerState* raster_state;
static ID3D11SamplerState* sampler;
static ID3D11InputLayout* layout;        /* the flat (2D) vertex format */
static ID3D11InputLayout* solid_layout;  /* the 3D vertex format */
static void reset_3d(void);

static bool need_resolve = true;         /* staging does not match canvas_tex */
static bool staging_mapped;
static D3D11_MAPPED_SUBRESOURCE resolved;

static LRESULT CALLBACK on_message(HWND h, UINT message, WPARAM w, LPARAM l) {
    if (message == WM_CLOSE) {
        closed = true;
        return 0;
    }
    return DefWindowProcW(h, message, w, l);
}

/* ---- textures: an id is one more than its index below ---- */

typedef struct {
    ID3D11Texture2D* tex;
    ID3D11ShaderResourceView* srv;
    int width, height;
} texture_slot;

static texture_slot* textures;
static uint32_t texture_count, texture_cap;
static uint32_t white;

/* Lines of text already turned into textures, so that each is drawn once. */
#define CACHED 64
typedef struct {
    char* text;
    int32_t size;
    uint32_t texture;
    int width, height; /* in the program's pixels */
    unsigned used;
} line_picture;
static line_picture cache[CACHED];
static unsigned clock_of_use;

/* A 3D model: a buffer of (position, normal, colour) vertices. */
#define MESHES 1024
typedef struct {
    ID3D11Buffer* buffer;
    UINT count;
} mesh;
static mesh meshes[MESHES];
static uint32_t mesh_count;

static uint32_t make_texture(const unsigned char* rgba, int width, int height) {
    D3D11_TEXTURE2D_DESC td;
    memset(&td, 0, sizeof td);
    td.Width = (UINT)width;
    td.Height = (UINT)height;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA sd;
    memset(&sd, 0, sizeof sd);
    sd.pSysMem = rgba;
    sd.SysMemPitch = (UINT)width * 4;
    ID3D11Texture2D* tex = NULL;
    if (FAILED(device->lpVtbl->CreateTexture2D(device, &td, &sd, &tex)))
        die("cannot create a texture", "");
    D3D11_SHADER_RESOURCE_VIEW_DESC vd;
    memset(&vd, 0, sizeof vd);
    vd.Format = td.Format;
    vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    vd.Texture2D.MipLevels = 1;
    ID3D11ShaderResourceView* srv = NULL;
    device->lpVtbl->CreateShaderResourceView(device, (ID3D11Resource*)tex, &vd, &srv);
    if (texture_count == texture_cap) {
        texture_cap = texture_cap ? texture_cap * 2 : 64;
        textures = (texture_slot*)realloc(textures, texture_cap * sizeof(texture_slot));
        if (!textures) die("out of memory", "");
    }
    textures[texture_count].tex = tex;
    textures[texture_count].srv = srv;
    textures[texture_count].width = width;
    textures[texture_count].height = height;
    return ++texture_count;
}

static void release_texture(uint32_t id) {
    if (!id || id > texture_count) return;
    texture_slot* t = &textures[id - 1];
    if (t->srv) t->srv->lpVtbl->Release(t->srv);
    if (t->tex) t->tex->lpVtbl->Release(t->tex);
    t->srv = NULL;
    t->tex = NULL;
}

static void bind_texture(uint32_t id) {
    ID3D11ShaderResourceView* srv = id && id <= texture_count ? textures[id - 1].srv : NULL;
    ctx->lpVtbl->PSSetShaderResources(ctx, 0, 1, &srv);
    ctx->lpVtbl->PSSetSamplers(ctx, 0, 1, &sampler);
}

/* ---- shaders: a "program" is a vertex and a pixel shader together, with the
   uniforms gfx_uniform() can reach by name, found by compiler reflection ---- */

typedef struct {
    char name[64];
    int stage; /* 0 vertex, 1 pixel */
    UINT offset;
} uniform_slot;

typedef struct {
    ID3D11VertexShader* vs;
    ID3D11PixelShader* ps;
    ID3D11Buffer* vs_cbuf;
    ID3D11Buffer* ps_cbuf;
    unsigned char* vs_shadow;
    unsigned char* ps_shadow;
    UINT vs_size, ps_size;
    uniform_slot uniforms[16];
    int uniform_count;
} program_t;

#define PROGRAMS 256
static program_t programs[PROGRAMS];
static uint32_t program_count;
static uint32_t basic, current, solid;

static void build_uniforms(program_t* p, ID3DBlob* code, int stage) {
    ID3D11ShaderReflection* refl = NULL;
    if (FAILED(D3DReflect(code->lpVtbl->GetBufferPointer(code), code->lpVtbl->GetBufferSize(code),
                           &IID_ID3D11ShaderReflection, (void**)&refl)) || !refl)
        return;
    D3D11_SHADER_DESC sd;
    refl->lpVtbl->GetDesc(refl, &sd);
    for (UINT i = 0; i < sd.ConstantBuffers; ++i) {
        ID3D11ShaderReflectionConstantBuffer* cb = refl->lpVtbl->GetConstantBufferByIndex(refl, i);
        D3D11_SHADER_BUFFER_DESC bd;
        cb->lpVtbl->GetDesc(cb, &bd);
        unsigned char** shadow = stage == 0 ? &p->vs_shadow : &p->ps_shadow;
        UINT* size = stage == 0 ? &p->vs_size : &p->ps_size;
        *size = bd.Size;
        *shadow = (unsigned char*)calloc(bd.Size ? bd.Size : 16, 1);
        if (!*shadow) die("out of memory", "");
        for (UINT j = 0; j < bd.Variables; ++j) {
            ID3D11ShaderReflectionVariable* v = cb->lpVtbl->GetVariableByIndex(cb, j);
            D3D11_SHADER_VARIABLE_DESC vd;
            v->lpVtbl->GetDesc(v, &vd);
            if (p->uniform_count < 16) {
                strncpy(p->uniforms[p->uniform_count].name, vd.Name, 63);
                p->uniforms[p->uniform_count].stage = stage;
                p->uniforms[p->uniform_count].offset = vd.StartOffset;
                ++p->uniform_count;
            }
        }
        D3D11_BUFFER_DESC cbd;
        memset(&cbd, 0, sizeof cbd);
        cbd.ByteWidth = (bd.Size + 15) & ~15u;
        cbd.Usage = D3D11_USAGE_DEFAULT;
        cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        ID3D11Buffer** buf = stage == 0 ? &p->vs_cbuf : &p->ps_cbuf;
        device->lpVtbl->CreateBuffer(device, &cbd, NULL, buf);
    }
    refl->lpVtbl->Release(refl);
}

static void set_uniform_raw(program_t* p, const char* name, const void* data, UINT size) {
    for (int i = 0; i < p->uniform_count; ++i)
        if (!strcmp(p->uniforms[i].name, name)) {
            const bool vertex = p->uniforms[i].stage == 0;
            unsigned char* shadow = vertex ? p->vs_shadow : p->ps_shadow;
            ID3D11Buffer* buf = vertex ? p->vs_cbuf : p->ps_cbuf;
            if (!buf) return;
            memcpy(shadow + p->uniforms[i].offset, data, size);
            ctx->lpVtbl->UpdateSubresource(ctx, (ID3D11Resource*)buf, 0, NULL, shadow, 0, 0);
            return;
        }
}

static void bind_program(uint32_t id) {
    program_t* p = &programs[id - 1];
    ctx->lpVtbl->VSSetShader(ctx, p->vs, NULL, 0);
    ctx->lpVtbl->PSSetShader(ctx, p->ps, NULL, 0);
    if (p->vs_cbuf) ctx->lpVtbl->VSSetConstantBuffers(ctx, 0, 1, &p->vs_cbuf);
    if (p->ps_cbuf) ctx->lpVtbl->PSSetConstantBuffers(ctx, 0, 1, &p->ps_cbuf);
}

/* Compiles HLSL and links a vertex and a pixel shader into a new program. */
static uint32_t link_program(const char* vertex_hlsl, const char* pixel_hlsl, ID3DBlob** vs_blob) {
    ID3DBlob *vb = NULL, *pb = NULL, *err = NULL;
    if (FAILED(D3DCompile(vertex_hlsl, strlen(vertex_hlsl), "vs", NULL, NULL, "main", "vs_5_0", 0,
                          0, &vb, &err))) {
        char msg[2048] = "";
        if (err) {
            strncpy(msg, (const char*)err->lpVtbl->GetBufferPointer(err), sizeof msg - 1);
            err->lpVtbl->Release(err);
        }
        die("a vertex shader does not compile:\n", msg);
    }
    if (err) {
        err->lpVtbl->Release(err);
        err = NULL;
    }
    if (FAILED(D3DCompile(pixel_hlsl, strlen(pixel_hlsl), "ps", NULL, NULL, "main", "ps_5_0", 0, 0,
                          &pb, &err))) {
        char msg[2048] = "";
        if (err) {
            strncpy(msg, (const char*)err->lpVtbl->GetBufferPointer(err), sizeof msg - 1);
            err->lpVtbl->Release(err);
        }
        vb->lpVtbl->Release(vb);
        die("a pixel shader does not compile:\n", msg);
    }
    if (err) err->lpVtbl->Release(err);
    if (program_count == PROGRAMS) die("too many shaders", "");
    program_t* p = &programs[program_count];
    memset(p, 0, sizeof *p);
    device->lpVtbl->CreateVertexShader(device, vb->lpVtbl->GetBufferPointer(vb),
                                       vb->lpVtbl->GetBufferSize(vb), NULL, &p->vs);
    device->lpVtbl->CreatePixelShader(device, pb->lpVtbl->GetBufferPointer(pb),
                                      pb->lpVtbl->GetBufferSize(pb), NULL, &p->ps);
    build_uniforms(p, vb, 0);
    build_uniforms(p, pb, 1);
    if (vs_blob) *vs_blob = vb; else vb->lpVtbl->Release(vb);
    pb->lpVtbl->Release(pb);
    return ++program_count;
}

/* ---- the default 2D shader: a textured, tinted triangle ---- */

static const char* basic_vs =
    "struct VS_IN { float2 position : TEXCOORD0; float3 color : TEXCOORD1; float2 uv : TEXCOORD2; };\n"
    "struct VS_OUT { float4 pos : SV_POSITION; float3 tone : TEXCOORD0; float2 at : TEXCOORD1; };\n"
    "VS_OUT main(VS_IN input) {\n"
    "    VS_OUT o;\n"
    "    o.pos = float4(input.position, 0.0, 1.0);\n"
    "    o.tone = input.color;\n"
    "    o.at = input.uv;\n"
    "    return o;\n"
    "}\n";
static const char* basic_ps =
    "Texture2D image : register(t0);\n"
    "SamplerState image_s : register(s0);\n"
    "struct PS_IN { float4 pos : SV_POSITION; float3 tone : TEXCOORD0; float2 at : TEXCOORD1; };\n"
    "float4 main(PS_IN input) : SV_TARGET {\n"
    "    return image.Sample(image_s, input.at) * float4(input.tone, 1.0);\n"
    "}\n";

static void make_basic_shader(void) {
    ID3DBlob* vs_blob = NULL;
    basic = link_program(basic_vs, basic_ps, &vs_blob);
    current = basic;
    D3D11_INPUT_ELEMENT_DESC elements[3] = {
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 1, DXGI_FORMAT_R32G32B32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 2, DXGI_FORMAT_R32G32_FLOAT, 0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    device->lpVtbl->CreateInputLayout(device, elements, 3, vs_blob->lpVtbl->GetBufferPointer(vs_blob),
                                      vs_blob->lpVtbl->GetBufferSize(vs_blob), &layout);
    vs_blob->lpVtbl->Release(vs_blob);
}

/* ---- the GLSL-to-HLSL translator behind the public gfx_shader() ---- */

typedef struct {
    char qual[8], type[16], name[32];
} glsl_decl;

static void strip_version(char* text) {
    char* v = strstr(text, "#version");
    if (!v) return;
    char* nl = strchr(v, '\n');
    memmove(v, nl ? nl + 1 : v + strlen(v), strlen(nl ? nl + 1 : v + strlen(v)) + 1);
}

/* The body, "{...}", of "void main() {...}"; *end becomes its closing brace. */
static char* find_body(char* text, char** end) {
    char* kw = strstr(text, "void main");
    char* brace = kw ? strchr(kw, '{') : NULL;
    if (!brace) die("a shader has no void main()", "");
    int depth = 1;
    char* p = brace + 1;
    while (depth > 0 && *p) {
        if (*p == '{') ++depth;
        else if (*p == '}') --depth;
        ++p;
    }
    *end = p - 1;
    return brace + 1;
}

static int parse_decls(char* text, glsl_decl* out, int max) {
    int n = 0;
    for (char* stmt = strtok(text, ";"); stmt; stmt = strtok(NULL, ";")) {
        char* lay = strstr(stmt, "layout");
        if (lay) {
            char* close = strchr(lay, ')');
            if (close) memmove(lay, close + 1, strlen(close + 1) + 1);
        }
        char qual[8] = "", type[16] = "", name[32] = "";
        if (sscanf(stmt, "%7s %15s %31s", qual, type, name) != 3) continue;
        if (strcmp(qual, "in") && strcmp(qual, "out") && strcmp(qual, "uniform")) continue;
        if (n >= max) die("a shader declares too many in/out/uniform variables", "");
        strcpy(out[n].qual, qual);
        strcpy(out[n].type, type);
        strcpy(out[n].name, name);
        ++n;
    }
    return n;
}

static const char* hlsl_type(const char* glsl) {
    if (!strcmp(glsl, "vec2")) return "float2";
    if (!strcmp(glsl, "vec3")) return "float3";
    if (!strcmp(glsl, "vec4")) return "float4";
    if (!strcmp(glsl, "mat3")) return "float3x3";
    if (!strcmp(glsl, "mat4")) return "float4x4";
    return glsl; /* float, int, bool */
}

/* Copies a GLSL statement block, translating a few builtins to HLSL ones. */
static void emit_body(sb* out, const char* body) {
    static const char* from[] = {"vec2",  "vec3", "vec4",       "mat3", "mat4",
                                 "mix",   "fract", "mod",        "inversesqrt", NULL};
    static const char* to[] = {"float2", "float3", "float4", "float3x3", "float4x4",
                               "lerp",   "frac",   "fmod",   "rsqrt"};
    size_t i = 0;
    while (body[i]) {
        if (!strncmp(body + i, "texture(", 8) &&
            (i == 0 || !(isalnum((unsigned char)body[i - 1]) || body[i - 1] == '_'))) {
            i += 8;
            char name[32];
            int n = 0;
            while (body[i] && body[i] != ',' && n < 31) name[n++] = body[i++];
            name[n] = 0;
            while (body[i] == ',' || body[i] == ' ') ++i;
            sb_fmt(out, "%s.Sample(%s_s, ", name, name);
            continue;
        }
        if (isalpha((unsigned char)body[i]) || body[i] == '_') {
            size_t n = 0;
            while (isalnum((unsigned char)body[i + n]) || body[i + n] == '_') ++n;
            const bool boundary = (i == 0 || !(isalnum((unsigned char)body[i - 1]) ||
                                               body[i - 1] == '_')) &&
                                  !(isalnum((unsigned char)body[i + n]) || body[i + n] == '_');
            bool matched = false;
            if (boundary)
                for (int k = 0; from[k]; ++k)
                    if (strlen(from[k]) == n && !strncmp(body + i, from[k], n)) {
                        sb_add(out, to[k]);
                        i += n;
                        matched = true;
                        break;
                    }
            if (matched) continue;
            char word[64];
            size_t m = n < 63 ? n : 63;
            memcpy(word, body + i, m);
            word[m] = 0;
            sb_add(out, word);
            i += n;
            continue;
        }
        char one[2] = {body[i], 0};
        sb_add(out, one);
        ++i;
    }
}

/* The vertex attributes the flat 2D vertex buffer offers, by name. */
static bool attribute_of(const char* name, int* semantic_index, UINT* offset) {
    if (!strcmp(name, "position")) { *semantic_index = 0; *offset = 0; return true; }
    if (!strcmp(name, "color")) { *semantic_index = 1; *offset = 8; return true; }
    if (!strcmp(name, "uv")) { *semantic_index = 2; *offset = 20; return true; }
    return false;
}

uint32_t gfx_shader(const char* vertex_glsl, const char* fragment_glsl) {
    if (!device) die("open a window before making a shader", "");
    char vs_src[4096], fs_src[4096];
    strncpy(vs_src, vertex_glsl, sizeof vs_src - 1);
    vs_src[sizeof vs_src - 1] = 0;
    strncpy(fs_src, fragment_glsl, sizeof fs_src - 1);
    fs_src[sizeof fs_src - 1] = 0;
    strip_version(vs_src);
    strip_version(fs_src);
    char *vs_end, *fs_end;
    char* vs_body = find_body(vs_src, &vs_end);
    char* fs_body = find_body(fs_src, &fs_end);
    *vs_end = 0;
    *fs_end = 0;
    char* vs_main = strstr(vs_src, "void main");
    char* fs_main = strstr(fs_src, "void main");
    *vs_main = 0;
    *fs_main = 0;

    glsl_decl vs_decls[16], fs_decls[16];
    int vs_n = parse_decls(vs_src, vs_decls, 16);
    int fs_n = parse_decls(fs_src, fs_decls, 16);

    /* Varyings: the vertex shader's "out" variables, in a shared struct. */
    typedef struct { char name[32], type[16]; } varying;
    varying varyings[16];
    int varying_n = 0;
    for (int i = 0; i < vs_n; ++i)
        if (!strcmp(vs_decls[i].qual, "out") && varying_n < 16) {
            strcpy(varyings[varying_n].name, vs_decls[i].name);
            strcpy(varyings[varying_n].type, vs_decls[i].type);
            ++varying_n;
        }

    sb vs, fs;
    memset(&vs, 0, sizeof vs);
    memset(&fs, 0, sizeof fs);

    /* ---- vertex shader ---- */
    sb_add(&vs, "struct VS_IN {\n");
    char vs_alias[2048] = "";
    for (int i = 0; i < vs_n; ++i)
        if (!strcmp(vs_decls[i].qual, "in")) {
            int index;
            UINT offset;
            if (!attribute_of(vs_decls[i].name, &index, &offset))
                die("a vertex shader input must be named position, color or uv: ",
                    vs_decls[i].name);
            sb_fmt(&vs, "    %s %s : TEXCOORD%d;\n", hlsl_type(vs_decls[i].type),
                   vs_decls[i].name, index);
            char line[128];
            snprintf(line, sizeof line, "    %s %s = input.%s;\n", hlsl_type(vs_decls[i].type),
                     vs_decls[i].name, vs_decls[i].name);
            strncat(vs_alias, line, sizeof vs_alias - strlen(vs_alias) - 1);
        }
    sb_add(&vs, "};\nstruct VS_OUT {\n    float4 pos : SV_POSITION;\n");
    for (int i = 0; i < varying_n; ++i)
        sb_fmt(&vs, "    %s %s : TEXCOORD%d;\n", hlsl_type(varyings[i].type), varyings[i].name, i);
    sb_add(&vs, "};\n");
    int vs_uniform_n = 0;
    for (int i = 0; i < vs_n; ++i) if (!strcmp(vs_decls[i].qual, "uniform")) ++vs_uniform_n;
    if (vs_uniform_n) {
        sb_add(&vs, "cbuffer VSParams : register(b0) {\n");
        for (int i = 0; i < vs_n; ++i)
            if (!strcmp(vs_decls[i].qual, "uniform"))
                sb_fmt(&vs, "    %s %s;\n", hlsl_type(vs_decls[i].type), vs_decls[i].name);
        sb_add(&vs, "};\n");
    }
    sb_add(&vs, "VS_OUT main(VS_IN input) {\n");
    sb_add(&vs, vs_alias);
    for (int i = 0; i < varying_n; ++i)
        sb_fmt(&vs, "    %s %s;\n", hlsl_type(varyings[i].type), varyings[i].name);
    sb_add(&vs, "    float4 gl_Position;\n    {\n");
    emit_body(&vs, vs_body);
    sb_add(&vs, "\n    }\n    VS_OUT output;\n    output.pos = gl_Position;\n");
    for (int i = 0; i < varying_n; ++i)
        sb_fmt(&vs, "    output.%s = %s;\n", varyings[i].name, varyings[i].name);
    sb_add(&vs, "    return output;\n}\n");

    /* ---- fragment (pixel) shader ---- */
    sb_add(&fs, "struct PS_IN {\n    float4 pos : SV_POSITION;\n");
    for (int i = 0; i < varying_n; ++i)
        sb_fmt(&fs, "    %s %s : TEXCOORD%d;\n", hlsl_type(varyings[i].type), varyings[i].name, i);
    sb_add(&fs, "};\n");
    char ps_out_name[32] = "", ps_out_type[16] = "float4";
    int ps_uniform_n = 0;
    for (int i = 0; i < fs_n; ++i) {
        if (!strcmp(fs_decls[i].qual, "in")) {
            bool found = false;
            for (int j = 0; j < varying_n; ++j) found = found || !strcmp(varyings[j].name, fs_decls[i].name);
            if (!found)
                die("a fragment shader input has no matching vertex output: ", fs_decls[i].name);
        } else if (!strcmp(fs_decls[i].qual, "out")) {
            strcpy(ps_out_name, fs_decls[i].name);
            strcpy(ps_out_type, hlsl_type(fs_decls[i].type));
        } else if (!strcmp(fs_decls[i].qual, "uniform")) {
            if (!strcmp(fs_decls[i].type, "sampler2D"))
                sb_fmt(&fs, "Texture2D %s : register(t0);\nSamplerState %s_s : register(s0);\n",
                       fs_decls[i].name, fs_decls[i].name);
            else
                ++ps_uniform_n;
        }
    }
    if (!*ps_out_name) die("a fragment shader needs an out vec4 for its colour", "");
    if (ps_uniform_n) {
        sb_add(&fs, "cbuffer PSParams : register(b0) {\n");
        for (int i = 0; i < fs_n; ++i)
            if (!strcmp(fs_decls[i].qual, "uniform") && strcmp(fs_decls[i].type, "sampler2D"))
                sb_fmt(&fs, "    %s %s;\n", hlsl_type(fs_decls[i].type), fs_decls[i].name);
        sb_add(&fs, "};\n");
    }
    sb_fmt(&fs, "float4 main(PS_IN input) : SV_TARGET {\n");
    for (int i = 0; i < fs_n; ++i)
        if (!strcmp(fs_decls[i].qual, "in"))
            sb_fmt(&fs, "    %s %s = input.%s;\n", hlsl_type(fs_decls[i].type), fs_decls[i].name,
                   fs_decls[i].name);
    sb_fmt(&fs, "    %s %s;\n    {\n", ps_out_type, ps_out_name);
    emit_body(&fs, fs_body);
    sb_fmt(&fs, "\n    }\n    return %s;\n}\n", ps_out_name);

    const uint32_t id = link_program(vs.data, fs.data, NULL);
    sb_free(&vs);
    sb_free(&fs);
    return id;
}

/* ---- the default built-in state, and the flat 2D vertex buffer ---- */

static ID3D11Buffer* vertex_buffer;
static size_t vertex_buffer_cap;
static float* vertices;
static size_t count, capacity;

static void set_up(void) {
    D3D11_RASTERIZER_DESC rd;
    memset(&rd, 0, sizeof rd);
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    device->lpVtbl->CreateRasterizerState(device, &rd, &raster_state);
    ctx->lpVtbl->RSSetState(ctx, raster_state);

    D3D11_DEPTH_STENCIL_DESC dd;
    memset(&dd, 0, sizeof dd);
    device->lpVtbl->CreateDepthStencilState(device, &dd, &depth_off);
    dd.DepthEnable = TRUE;
    dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    dd.DepthFunc = D3D11_COMPARISON_LESS;
    device->lpVtbl->CreateDepthStencilState(device, &dd, &depth_on);
    ctx->lpVtbl->OMSetDepthStencilState(ctx, depth_off, 0);

    D3D11_BLEND_DESC bd;
    memset(&bd, 0, sizeof bd);
    bd.RenderTarget[0].BlendEnable = TRUE;
    bd.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    device->lpVtbl->CreateBlendState(device, &bd, &blend_state);
    ctx->lpVtbl->OMSetBlendState(ctx, blend_state, NULL, 0xFFFFFFFFu);

    D3D11_SAMPLER_DESC sdesc;
    memset(&sdesc, 0, sizeof sdesc);
    sdesc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sdesc.AddressU = sdesc.AddressV = sdesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sdesc.MaxLOD = D3D11_FLOAT32_MAX;
    device->lpVtbl->CreateSamplerState(device, &sdesc, &sampler);

    ctx->lpVtbl->IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    reset_3d();
    const unsigned char one[4] = {255, 255, 255, 255};
    white = make_texture(one, 1, 1);
    make_basic_shader();
    ctx->lpVtbl->IASetInputLayout(ctx, layout);
    bind_program(current);
    bind_texture(white);
}

bool gfx_open(const char* title, int32_t width, int32_t height, bool visible) {
    if (window || width < 1 || height < 1) return false;

    WNDCLASSW kind;
    memset(&kind, 0, sizeof kind);
    kind.style = CS_OWNDC;
    kind.lpfnWndProc = on_message;
    kind.hInstance = GetModuleHandleW(NULL);
    kind.hCursor = LoadCursor(NULL, IDC_ARROW);
    kind.lpszClassName = L"dustinc-dx";
    RegisterClassW(&kind);

    wchar_t name[256];
    if (!MultiByteToWideChar(CP_UTF8, 0, title, -1, name, 256)) name[0] = 0;
    RECT area = {0, 0, width, height};
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRect(&area, style, FALSE);
    window = CreateWindowW(L"dustinc-dx", name, style, CW_USEDEFAULT, CW_USEDEFAULT,
                           area.right - area.left, area.bottom - area.top, NULL, NULL,
                           kind.hInstance, NULL);
    if (!window) return false;

    DXGI_SWAP_CHAIN_DESC scd;
    memset(&scd, 0, sizeof scd);
    scd.BufferDesc.Width = (UINT)width;
    scd.BufferDesc.Height = (UINT)height;
    scd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    scd.BufferDesc.RefreshRate.Numerator = 60;
    scd.BufferDesc.RefreshRate.Denominator = 1;
    scd.SampleDesc.Count = 1;
    scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.BufferCount = 1;
    scd.OutputWindow = window;
    scd.Windowed = TRUE;
    scd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
                                        D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL got;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, levels, 3,
                                               D3D11_SDK_VERSION, &scd, &swapchain, &device, &got,
                                               &ctx);
    if (FAILED(hr))
        hr = D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_WARP, NULL, 0, levels, 3,
                                           D3D11_SDK_VERSION, &scd, &swapchain, &device, &got, &ctx);
    if (FAILED(hr)) {
        gfx_close();
        return false;
    }

    D3D11_TEXTURE2D_DESC ct;
    memset(&ct, 0, sizeof ct);
    ct.Width = (UINT)width;
    ct.Height = (UINT)height;
    ct.MipLevels = 1;
    ct.ArraySize = 1;
    ct.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    ct.SampleDesc.Count = 1;
    ct.Usage = D3D11_USAGE_DEFAULT;
    ct.BindFlags = D3D11_BIND_RENDER_TARGET;
    device->lpVtbl->CreateTexture2D(device, &ct, NULL, &canvas_tex);
    device->lpVtbl->CreateRenderTargetView(device, (ID3D11Resource*)canvas_tex, NULL, &canvas_rtv);

    D3D11_TEXTURE2D_DESC dt = ct;
    dt.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    dt.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    device->lpVtbl->CreateTexture2D(device, &dt, NULL, &depth_tex);
    device->lpVtbl->CreateDepthStencilView(device, (ID3D11Resource*)depth_tex, NULL, &depth_view);

    ID3D11RenderTargetView* rtvs[1] = {canvas_rtv};
    ctx->lpVtbl->OMSetRenderTargets(ctx, 1, rtvs, depth_view);

    D3D11_TEXTURE2D_DESC st = ct;
    st.Usage = D3D11_USAGE_STAGING;
    st.BindFlags = 0;
    st.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    device->lpVtbl->CreateTexture2D(device, &st, NULL, &staging);

    D3D11_VIEWPORT vp = {0, 0, (float)width, (float)height, 0.0f, 1.0f};
    ctx->lpVtbl->RSSetViewports(ctx, 1, &vp);

    size_x = width;
    size_y = height;
    closed = false;
    need_resolve = true;

    set_up();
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
    if (!device) return;
    ID3D11Texture2D* back = NULL;
    if (SUCCEEDED(swapchain->lpVtbl->GetBuffer(swapchain, 0, &IID_ID3D11Texture2D, (void**)&back))) {
        ctx->lpVtbl->CopyResource(ctx, (ID3D11Resource*)back, (ID3D11Resource*)canvas_tex);
        back->lpVtbl->Release(back);
    }
    swapchain->lpVtbl->Present(swapchain, 0, 0);
}

void gfx_close(void) {
    if (staging_mapped) {
        ctx->lpVtbl->Unmap(ctx, (ID3D11Resource*)staging, 0);
        staging_mapped = false;
    }
    for (uint32_t i = 0; i < texture_count; ++i) release_texture(i + 1);
    free(textures);
    textures = NULL;
    texture_count = texture_cap = 0;
    for (int i = 0; i < CACHED; ++i) free(cache[i].text);
    memset(cache, 0, sizeof cache);
    clock_of_use = 0;
    for (uint32_t i = 0; i < mesh_count; ++i)
        if (meshes[i].buffer) meshes[i].buffer->lpVtbl->Release(meshes[i].buffer);
    memset(meshes, 0, sizeof meshes);
    mesh_count = 0;
    for (uint32_t i = 0; i < program_count; ++i) {
        program_t* p = &programs[i];
        if (p->vs) p->vs->lpVtbl->Release(p->vs);
        if (p->ps) p->ps->lpVtbl->Release(p->ps);
        if (p->vs_cbuf) p->vs_cbuf->lpVtbl->Release(p->vs_cbuf);
        if (p->ps_cbuf) p->ps_cbuf->lpVtbl->Release(p->ps_cbuf);
        free(p->vs_shadow);
        free(p->ps_shadow);
    }
    memset(programs, 0, sizeof programs);
    program_count = basic = current = solid = 0;
#define RELEASE(x) if (x) { (x)->lpVtbl->Release(x); x = NULL; }
    RELEASE(vertex_buffer);
    RELEASE(layout);
    RELEASE(solid_layout);
    RELEASE(sampler);
    RELEASE(raster_state);
    RELEASE(blend_state);
    RELEASE(depth_on);
    RELEASE(depth_off);
    RELEASE(staging);
    RELEASE(depth_view);
    RELEASE(depth_tex);
    RELEASE(canvas_rtv);
    RELEASE(canvas_tex);
    RELEASE(ctx);
    RELEASE(swapchain);
    RELEASE(device);
#undef RELEASE
    if (window) DestroyWindow(window);
    window = NULL;
    vertex_buffer_cap = 0;
    free(vertices);
    vertices = NULL;
    count = capacity = 0;
}

void gfx_clear(double r, double g, double b) {
    if (!device) return;
    const float c[4] = {(float)r, (float)g, (float)b, 1.0f};
    ctx->lpVtbl->ClearRenderTargetView(ctx, canvas_rtv, c);
    ctx->lpVtbl->ClearDepthStencilView(ctx, depth_view, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL,
                                       1.0f, 0);
    need_resolve = true;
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
    if (device && count) {
        if (capacity > vertex_buffer_cap) {
            if (vertex_buffer) vertex_buffer->lpVtbl->Release(vertex_buffer);
            D3D11_BUFFER_DESC vb;
            memset(&vb, 0, sizeof vb);
            vb.ByteWidth = (UINT)(capacity * sizeof(float));
            vb.Usage = D3D11_USAGE_DYNAMIC;
            vb.BindFlags = D3D11_BIND_VERTEX_BUFFER;
            vb.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            device->lpVtbl->CreateBuffer(device, &vb, NULL, &vertex_buffer);
            vertex_buffer_cap = capacity;
        }
        D3D11_MAPPED_SUBRESOURCE mapped;
        if (SUCCEEDED(ctx->lpVtbl->Map(ctx, (ID3D11Resource*)vertex_buffer, 0,
                                       D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
            memcpy(mapped.pData, vertices, count * sizeof(float));
            ctx->lpVtbl->Unmap(ctx, (ID3D11Resource*)vertex_buffer, 0);
            const UINT stride = 7 * sizeof(float), offset = 0;
            ctx->lpVtbl->IASetVertexBuffers(ctx, 0, 1, &vertex_buffer, &stride, &offset);
            ctx->lpVtbl->Draw(ctx, (UINT)(count / 7), 0);
            need_resolve = true;
        }
    }
    count = 0;
}

/* 0 selects the built-in shader that only passes the colour on. */
void gfx_use(uint32_t program) {
    if (!device) return;
    current = program ? program : basic;
    bind_program(current);
}

void gfx_uniform(const char* name, double value) {
    if (!device) return;
    const float v = (float)value;
    set_uniform_raw(&programs[current - 1], name, &v, sizeof v);
}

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

/* Copies canvas_tex into staging and maps it, unless already done since the
   last draw. (0, 0) in the result is the top left corner, like the canvas. */
static void resolve_pixels(void) {
    if (!need_resolve) return;
    if (staging_mapped) {
        ctx->lpVtbl->Unmap(ctx, (ID3D11Resource*)staging, 0);
        staging_mapped = false;
    }
    ctx->lpVtbl->CopyResource(ctx, (ID3D11Resource*)staging, (ID3D11Resource*)canvas_tex);
    if (SUCCEEDED(ctx->lpVtbl->Map(ctx, (ID3D11Resource*)staging, 0, D3D11_MAP_READ, 0, &resolved)))
        staging_mapped = true;
    need_resolve = false;
}

/* 0xRRGGBB of the frame being drawn; (0, 0) is the top left corner. */
uint32_t gfx_pixel(int32_t x, int32_t y) {
    if (!device || x < 0 || y < 0 || x >= size_x || y >= size_y) return 0;
    resolve_pixels();
    if (!staging_mapped) return 0;
    const unsigned char* row = (const unsigned char*)resolved.pData + (size_t)y * resolved.RowPitch;
    const unsigned char* p = row + (size_t)x * 4;
    return (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
}

bool gfx_save_bmp(const char* path) {
    if (!device) return false;
    resolve_pixels();
    if (!staging_mapped) return false;
    const uint32_t row_bytes = ((uint32_t)size_x * 3 + 3) & ~3u, bytes = row_bytes * (uint32_t)size_y;
    unsigned char* data = (unsigned char*)calloc(bytes, 1);
    wchar_t name[1024];
    if (!data || !MultiByteToWideChar(CP_UTF8, 0, path, -1, name, 1024)) {
        free(data);
        return false;
    }
    /* BMP rows go bottom-up; the canvas is top-down. */
    for (int y = 0; y < size_y; ++y) {
        const unsigned char* src =
            (const unsigned char*)resolved.pData + (size_t)y * resolved.RowPitch;
        unsigned char* dst = data + (size_t)(size_y - 1 - y) * row_bytes;
        for (int x = 0; x < size_x; ++x) {
            dst[x * 3] = src[x * 4 + 2];
            dst[x * 3 + 1] = src[x * 4 + 1];
            dst[x * 3 + 2] = src[x * 4];
        }
    }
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
    HANDLE out =
        CreateFileW(name, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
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

/* One letter per pixel, rows from the top. '.' is transparent. */
uint32_t gfx_texture(const char* pixels, int32_t width, int32_t height) {
    static const char letters[] = "kwrgbyonspc";
    static const uint32_t colors[] = {0x101018, 0xF4F4F4, 0xE0484C, 0x4CC060, 0x4C7CE8, 0xFFE45C,
                                      0xF59440, 0x8C5A3C, 0x8890A0, 0x9C64C8, 0x78D8F0};
    if (!device) die("open a window before making a texture", "");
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
    const uint32_t texture = make_texture(data, width, height);
    free(data);
    return texture;
}

/* Draws the texture centred on (x, y), over what has been drawn so far. */
void gfx_sprite(uint32_t texture, double x, double y, double width, double height) {
    if (!device) return;
    gfx_draw();
    const double l = x - width / 2, r = x + width / 2, b = y - height / 2, t = y + height / 2;
    add_vertex(l, t, 1, 1, 1, 0, 0);
    add_vertex(l, b, 1, 1, 1, 0, 1);
    add_vertex(r, b, 1, 1, 1, 1, 1);
    add_vertex(l, t, 1, 1, 1, 0, 0);
    add_vertex(r, b, 1, 1, 1, 1, 1);
    add_vertex(r, t, 1, 1, 1, 1, 0);
    bind_texture(texture);
    gfx_draw();
    bind_texture(white);
}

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
    uint32_t texture = 0;
    if (!device) die("open a window before loading an image", "");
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

int32_t gfx_texture_width(uint32_t texture) {
    return device && texture && texture <= texture_count ? textures[texture - 1].width : 0;
}
int32_t gfx_texture_height(uint32_t texture) {
    return device && texture && texture <= texture_count ? textures[texture - 1].height : 0;
}

/* ---- text, drawn by Windows with its own font, so any alphabet works ---- */

/* A new texture of white letters; `room` gets its size. 0 if there is nothing. */
static uint32_t draw_line(const char* text, int32_t size, int* out_width, int* out_height) {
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
    uint32_t made = 0;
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
    const uint32_t made = draw_line(text, size, &width, &height);
    if (!made) return NULL;
    release_texture(oldest->texture);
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
    if (!device) return 0;
    const line_picture* picture = picture_of(text, size);
    return picture ? picture->width : 0;
}

/* One line with its top left corner at (x, y); size is its height in pixels. */
void gfx_text(const char* text, double x, double y, int32_t size, double r, double g, double b) {
    if (!device) return;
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
    bind_texture(picture->texture);
    gfx_draw();
    bind_texture(white);
}

/* ---- 3D ---- */

#define PI 3.14159265358979323846

static float* corners; /* position, normal, colour of the mesh being made */
static size_t used, room;
static double eye[3], target[3], lens, light[3], shade;

static void reset_3d(void) {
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
    if (!device) die("open a window before making a model", "");
    if (!used || used % 27 || mesh_count == MESHES) {
        used = 0;
        return 0;
    }
    D3D11_BUFFER_DESC vb;
    memset(&vb, 0, sizeof vb);
    vb.ByteWidth = (UINT)(used * sizeof(float));
    vb.Usage = D3D11_USAGE_IMMUTABLE;
    vb.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    D3D11_SUBRESOURCE_DATA sd;
    memset(&sd, 0, sizeof sd);
    sd.pSysMem = corners;
    mesh* m = &meshes[mesh_count];
    device->lpVtbl->CreateBuffer(device, &vb, &sd, &m->buffer);
    m->count = (UINT)(used / 9);
    used = 0;
    return ++mesh_count;
}

int32_t gfx3d_size(uint32_t which) {
    return which >= 1 && which <= mesh_count ? (int32_t)(meshes[which - 1].count / 3) : 0;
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

/* 4x4 matrices by columns: m[c*4+r] is row r, column c, as a vertex uses it as
   column0*x + column1*y + column2*z + column3*w. */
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

static const char* solid_vs =
    "cbuffer VSParams : register(b0) {\n    float4 whole[4];\n    float4 model[4];\n};\n"
    "struct VS_IN { float3 position : TEXCOORD0; float3 facing : TEXCOORD1; float3 paint : TEXCOORD2; };\n"
    "struct VS_OUT { float4 pos : SV_POSITION; float3 normal : TEXCOORD0; float3 tone : TEXCOORD1; };\n"
    "float4 xform4(float4 v, float4 m[4]) { return m[0]*v.x + m[1]*v.y + m[2]*v.z + m[3]*v.w; }\n"
    "float3 xform3(float3 v, float4 m[4]) { return (m[0]*v.x + m[1]*v.y + m[2]*v.z).xyz; }\n"
    "VS_OUT main(VS_IN input) {\n"
    "    VS_OUT o;\n"
    "    float4 world = xform4(float4(input.position, 1.0), model);\n"
    "    o.pos = xform4(world, whole);\n"
    "    o.normal = xform3(input.facing, model);\n"
    "    o.tone = input.paint;\n"
    "    return o;\n"
    "}\n";
static const char* solid_ps =
    "cbuffer PSParams : register(b0) {\n    float3 light;\n    float ambient;\n};\n"
    "struct PS_IN { float4 pos : SV_POSITION; float3 normal : TEXCOORD0; float3 tone : TEXCOORD1; };\n"
    "float4 main(PS_IN input) : SV_TARGET {\n"
    "    float lit = max(dot(normalize(input.normal), light), 0.0);\n"
    "    return float4(input.tone * (ambient + (1.0 - ambient) * lit), 1.0);\n"
    "}\n";

static void make_solid_shader(void) {
    ID3DBlob* vs_blob = NULL;
    solid = link_program(solid_vs, solid_ps, &vs_blob);
    D3D11_INPUT_ELEMENT_DESC elements[3] = {
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 1, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 2, DXGI_FORMAT_R32G32B32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    device->lpVtbl->CreateInputLayout(device, elements, 3, vs_blob->lpVtbl->GetBufferPointer(vs_blob),
                                      vs_blob->lpVtbl->GetBufferSize(vs_blob), &solid_layout);
    vs_blob->lpVtbl->Release(vs_blob);
}

/* Turns are in radians: around z first, then x, then y (heading). */
void gfx3d_draw(uint32_t which, double x, double y, double z, double turn_x, double turn_y,
                double turn_z, double scale_) {
    double whole[16], model[16], around[3][16], part[16], twice[16];
    if (!device || which < 1 || which > mesh_count) return;
    gfx_draw(); /* 2D triangles already given stay underneath */
    if (!solid) make_solid_shader();
    bind_program(solid);
    camera_matrix(whole);
    turn(around[0], 0, turn_x);
    turn(around[1], 1, turn_y);
    turn(around[2], 2, turn_z);
    multiply(around[1], around[0], part);
    multiply(part, around[2], twice);
    for (int i = 0; i < 12; ++i) twice[i] *= scale_; /* the three columns of axes */
    identity(model);
    memcpy(model, twice, 12 * sizeof(double));
    model[12] = x, model[13] = y, model[14] = z;
    float wf[16], mf[16];
    for (int i = 0; i < 16; ++i) wf[i] = (float)whole[i], mf[i] = (float)model[i];
    program_t* p = &programs[solid - 1];
    set_uniform_raw(p, "whole", wf, sizeof wf);
    set_uniform_raw(p, "model", mf, sizeof mf);
    double towards[3] = {light[0], light[1], light[2]};
    unit(towards);
    float light3[3] = {(float)towards[0], (float)towards[1], (float)towards[2]};
    float amb = (float)shade;
    set_uniform_raw(p, "light", light3, sizeof light3);
    set_uniform_raw(p, "ambient", &amb, sizeof amb);
    ctx->lpVtbl->IASetInputLayout(ctx, solid_layout);
    const UINT stride = 9 * sizeof(float), offset = 0;
    ctx->lpVtbl->IASetVertexBuffers(ctx, 0, 1, &meshes[which - 1].buffer, &stride, &offset);
    ctx->lpVtbl->OMSetDepthStencilState(ctx, depth_on, 0);
    ctx->lpVtbl->Draw(ctx, meshes[which - 1].count, 0);
    ctx->lpVtbl->OMSetDepthStencilState(ctx, depth_off, 0);
    ctx->lpVtbl->IASetInputLayout(ctx, layout);
    bind_program(current);
    need_resolve = true;
}

/* ---- Wavefront .obj: "v x y z", "vn x y z" and "f a b c ..." ---- */

FILE* __cdecl _wfopen(const wchar_t*, const wchar_t*); /* hidden in strict C99 */

static FILE* open_model(const char* path, unsigned char** keep) {
    wchar_t name[1024];
    *keep = NULL;
    if (!MultiByteToWideChar(CP_UTF8, 0, path, -1, name, 1024)) return NULL;
    return _wfopen(name, L"rb");
}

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
    if (!device) die("open a window before loading a model", "");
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
