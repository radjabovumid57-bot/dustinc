/* A window behind sdk/gfx_dx/gfx.dust: Direct3D 11 on Windows. Same API as
   sdk/gfx (OpenGL); pick whichever --sdk directory to build against. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

bool gfx_open(const char* title, int32_t width, int32_t height, bool visible);
bool gfx_poll(void);
void gfx_present(void);
void gfx_close(void);
void gfx_clear(double r, double g, double b);
void gfx_vertex(double x, double y, double r, double g, double b);
void gfx_draw(void);
uint32_t gfx_shader(const char* vertex, const char* fragment);
void gfx_use(uint32_t program);
void gfx_uniform(const char* name, double value);
bool gfx_key(int32_t code);
double gfx_time(void);
uint32_t gfx_pixel(int32_t x, int32_t y);
bool gfx_save_bmp(const char* path);
double gfx_mouse_x(void);
double gfx_mouse_y(void);
bool gfx_mouse_down(void);
uint32_t gfx_texture(const char* pixels, int32_t width, int32_t height);
void gfx_sprite(uint32_t texture, double x, double y, double width, double height);
uint32_t gfx_image(const char* path);
int32_t gfx_texture_width(uint32_t texture);
int32_t gfx_texture_height(uint32_t texture);
void gfx_text(const char* text, double x, double y, int32_t size, double r, double g, double b);
int32_t gfx_text_width(const char* text, int32_t size);

/* 3D, behind sdk/gfx_dx/gfx3d.dust. y points up; the camera looks towards -z at first. */
void gfx3d_vertex(double x, double y, double z, double nx, double ny, double nz, double r,
                  double g, double b);
void gfx3d_triangle(double ax, double ay, double az, double bx, double by, double bz, double cx,
                    double cy, double cz, double r, double g, double b);
uint32_t gfx3d_mesh(void);
uint32_t gfx3d_load(const char* path, double r, double g, double b);
int32_t gfx3d_size(uint32_t mesh);
void gfx3d_camera(double x, double y, double z, double at_x, double at_y, double at_z);
void gfx3d_lens(double degrees);
void gfx3d_light(double x, double y, double z, double ambient);
void gfx3d_draw(uint32_t mesh, double x, double y, double z, double turn_x, double turn_y,
                double turn_z, double scale);
