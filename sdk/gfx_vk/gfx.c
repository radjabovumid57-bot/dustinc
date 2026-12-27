#include "gfx.h"

#define VK_USE_PLATFORM_WIN32_KHR
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <vulkan/vulkan.h>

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

/* ---- small growable string, used by the GLSL layout rewriter ---- */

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

/* ---- the window, and the Vulkan device behind it ---- */

static HWND window;
static bool closed;
static int size_x, size_y;  /* the size the program asked for */
static double scale = 1.0;  /* screen pixels per program pixel: always 1 here */

static VkInstance instance;
static VkSurfaceKHR surface;
static VkPhysicalDevice phys;
static VkDevice device;
static uint32_t queue_family;
static VkQueue queue;
static VkSwapchainKHR swapchain;
static VkImage* swap_images;
static uint32_t swap_image_count;
static VkFence acquire_fence;
static VkCommandPool cmd_pool;
static VkCommandBuffer cmd;

static VkImage canvas_image;         /* what everything is drawn into */
static VkDeviceMemory canvas_memory;
static VkImageView canvas_view;
static VkImage depth_image;
static VkDeviceMemory depth_memory;
static VkImageView depth_view;
static VkFormat depth_format;
static VkImageAspectFlags depth_aspect;
static VkRenderPass render_pass;
static VkFramebuffer framebuffer;

static VkBuffer staging_buffer;      /* a CPU-readable copy of canvas_image */
static VkDeviceMemory staging_memory;
static void* staging_mapped;

static VkDescriptorSetLayout desc_layout;
static VkDescriptorPool desc_pool;
static VkDescriptorSet desc_set;
static VkPipelineLayout pipeline_layout;
static VkSampler sampler;
static void reset_3d(void);

static bool need_resolve = true;     /* staging does not match canvas_image */

static LRESULT CALLBACK on_message(HWND h, UINT message, WPARAM w, LPARAM l) {
    if (message == WM_CLOSE) {
        closed = true;
        return 0;
    }
    return DefWindowProcW(h, message, w, l);
}

/* Records nothing by itself; every operation begins here, records a few
   commands into the single shared command buffer, then ends with
   end_and_run(). Nothing overlaps, so no semaphores are needed. */
static void begin_cmd(void) {
    vkResetCommandBuffer(cmd, 0);
    VkCommandBufferBeginInfo bi;
    memset(&bi, 0, sizeof bi);
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &bi);
}

static void end_and_run(void) {
    vkEndCommandBuffer(cmd);
    VkSubmitInfo si;
    memset(&si, 0, sizeof si);
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE);
    vkQueueWaitIdle(queue);
}

static void image_barrier(VkImage image, VkImageAspectFlags aspect, VkImageLayout from,
                          VkImageLayout to, VkAccessFlags src_access, VkAccessFlags dst_access,
                          VkPipelineStageFlags src_stage, VkPipelineStageFlags dst_stage) {
    VkImageMemoryBarrier b;
    memset(&b, 0, sizeof b);
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.srcAccessMask = src_access;
    b.dstAccessMask = dst_access;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange.aspectMask = aspect;
    b.subresourceRange.levelCount = 1;
    b.subresourceRange.layerCount = 1;
    vkCmdPipelineBarrier(cmd, src_stage, dst_stage, 0, 0, NULL, 0, NULL, 1, &b);
}

/* ---- memory, images and buffers ---- */

static uint32_t find_memory_type(uint32_t bits, VkMemoryPropertyFlags want) {
    VkPhysicalDeviceMemoryProperties props;
    vkGetPhysicalDeviceMemoryProperties(phys, &props);
    for (uint32_t i = 0; i < props.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (props.memoryTypes[i].propertyFlags & want) == want) return i;
    die("no suitable Vulkan memory type", "");
    return 0;
}

static void make_image(uint32_t w, uint32_t h, VkFormat format, VkImageUsageFlags usage,
                       VkImage* out_image, VkDeviceMemory* out_memory) {
    VkImageCreateInfo ci;
    memset(&ci, 0, sizeof ci);
    ci.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = format;
    ci.extent.width = w;
    ci.extent.height = h;
    ci.extent.depth = 1;
    ci.mipLevels = 1;
    ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = usage;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(device, &ci, NULL, out_image) != VK_SUCCESS) die("cannot create an image", "");
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(device, *out_image, &req);
    VkMemoryAllocateInfo ai;
    memset(&ai, 0, sizeof ai);
    ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (vkAllocateMemory(device, &ai, NULL, out_memory) != VK_SUCCESS) die("out of GPU memory", "");
    vkBindImageMemory(device, *out_image, *out_memory, 0);
}

static VkImageView make_view(VkImage image, VkFormat format, VkImageAspectFlags aspect) {
    VkImageViewCreateInfo vi;
    memset(&vi, 0, sizeof vi);
    vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vi.image = image;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = format;
    vi.subresourceRange.aspectMask = aspect;
    vi.subresourceRange.levelCount = 1;
    vi.subresourceRange.layerCount = 1;
    VkImageView view = VK_NULL_HANDLE;
    vkCreateImageView(device, &vi, NULL, &view);
    return view;
}

static void make_buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags props,
                        VkBuffer* out_buffer, VkDeviceMemory* out_memory) {
    VkBufferCreateInfo ci;
    memset(&ci, 0, sizeof ci);
    ci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    ci.size = size;
    ci.usage = usage;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(device, &ci, NULL, out_buffer) != VK_SUCCESS) die("cannot create a buffer", "");
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(device, *out_buffer, &req);
    VkMemoryAllocateInfo ai;
    memset(&ai, 0, sizeof ai);
    ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = find_memory_type(req.memoryTypeBits, props);
    if (vkAllocateMemory(device, &ai, NULL, out_memory) != VK_SUCCESS) die("out of GPU memory", "");
    vkBindBufferMemory(device, *out_buffer, *out_memory, 0);
}

/* ---- textures: an id is one more than its index below ---- */

typedef struct {
    VkImage image;
    VkDeviceMemory memory;
    VkImageView view;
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
    VkBuffer buffer;
    VkDeviceMemory memory;
    uint32_t count;
} mesh;
static mesh meshes[MESHES];
static uint32_t mesh_count;

static uint32_t make_texture(const unsigned char* rgba, int width, int height) {
    const VkDeviceSize size = (VkDeviceSize)width * height * 4;
    VkBuffer stage_buf;
    VkDeviceMemory stage_mem;
    make_buffer(size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
               VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &stage_buf,
               &stage_mem);
    void* mapped = NULL;
    vkMapMemory(device, stage_mem, 0, size, 0, &mapped);
    memcpy(mapped, rgba, (size_t)size);
    vkUnmapMemory(device, stage_mem);

    VkImage image;
    VkDeviceMemory memory;
    make_image((uint32_t)width, (uint32_t)height, VK_FORMAT_R8G8B8A8_UNORM,
              VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, &image, &memory);

    begin_cmd();
    image_barrier(image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                 VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy region;
    memset(&region, 0, sizeof region);
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.layerCount = 1;
    region.imageExtent.width = (uint32_t)width;
    region.imageExtent.height = (uint32_t)height;
    region.imageExtent.depth = 1;
    vkCmdCopyBufferToImage(cmd, stage_buf, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    image_barrier(image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                 VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                 VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    end_and_run();

    vkDestroyBuffer(device, stage_buf, NULL);
    vkFreeMemory(device, stage_mem, NULL);

    const VkImageView view = make_view(image, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT);
    if (texture_count == texture_cap) {
        texture_cap = texture_cap ? texture_cap * 2 : 64;
        textures = (texture_slot*)realloc(textures, texture_cap * sizeof(texture_slot));
        if (!textures) die("out of memory", "");
    }
    textures[texture_count].image = image;
    textures[texture_count].memory = memory;
    textures[texture_count].view = view;
    textures[texture_count].width = width;
    textures[texture_count].height = height;
    return ++texture_count;
}

static void release_texture(uint32_t id) {
    if (!id || id > texture_count) return;
    texture_slot* t = &textures[id - 1];
    if (t->view) vkDestroyImageView(device, t->view, NULL);
    if (t->image) vkDestroyImage(device, t->image, NULL);
    if (t->memory) vkFreeMemory(device, t->memory, NULL);
    t->view = VK_NULL_HANDLE;
    t->image = VK_NULL_HANDLE;
    t->memory = VK_NULL_HANDLE;
}

static void bind_texture(uint32_t id) {
    const uint32_t use = id && id <= texture_count ? id : white;
    if (!use) return;
    VkDescriptorImageInfo ii;
    ii.sampler = sampler;
    ii.imageView = textures[use - 1].view;
    ii.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkWriteDescriptorSet w;
    memset(&w, 0, sizeof w);
    w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w.dstSet = desc_set;
    w.dstBinding = 0;
    w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo = &ii;
    vkUpdateDescriptorSets(device, 1, &w, 0, NULL);
}

/* ---- shaders: a "program" is one pipeline, with the uniforms gfx_uniform()
   can reach by name, pushed as push constants right before each draw ---- */

typedef struct {
    char name[32];
    uint32_t offset;
} uniform_slot;

typedef struct {
    VkPipeline pipeline;
    unsigned char push_shadow[144];
    uint32_t push_size;
    uniform_slot uniforms[16];
    int uniform_count;
} program_t;

#define PROGRAMS 256
static program_t programs[PROGRAMS];
static uint32_t program_count;
static uint32_t basic, current, solid;

static void set_uniform_raw(program_t* p, const char* name, const void* data, uint32_t size) {
    for (int i = 0; i < p->uniform_count; ++i)
        if (!strcmp(p->uniforms[i].name, name)) {
            memcpy(p->push_shadow + p->uniforms[i].offset, data, size);
            return;
        }
}

/* Runs glslc, feeding GLSL on stdin and reading SPIR-V from stdout. The
   returned buffer is malloc'd; the caller frees it. */
static void* run_glslc(const char* stage, const char* glsl, size_t glsl_len, size_t* out_size) {
    static wchar_t glslc_path[1024];
    static bool checked, found;
    if (!checked) {
        checked = true;
        char path[1024] = "";
        const char* env = getenv("DUSTINC_GLSLC");
        if (env && *env) {
            strncpy(path, env, sizeof path - 1);
        } else {
            const char* sdk = getenv("VULKAN_SDK");
            if (sdk) snprintf(path, sizeof path, "%s\\Bin\\glslc.exe", sdk);
        }
        if (*path) {
            wchar_t wide[1024];
            if (MultiByteToWideChar(CP_UTF8, 0, path, -1, wide, 1024)) {
                wcsncpy(glslc_path, wide, 1023);
                found = GetFileAttributesW(glslc_path) != INVALID_FILE_ATTRIBUTES;
            }
        }
    }
    if (!found) die("cannot find glslc.exe; set VULKAN_SDK or DUSTINC_GLSLC", "");

    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
    HANDLE child_in_r, child_in_w, child_out_r, child_out_w;
    if (!CreatePipe(&child_in_r, &child_in_w, &sa, 1 << 20) ||
        !CreatePipe(&child_out_r, &child_out_w, &sa, 1 << 20))
        die("cannot create a pipe for glslc", "");
    SetHandleInformation(child_in_w, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(child_out_r, HANDLE_FLAG_INHERIT, 0);

    wchar_t command[1200];
    _snwprintf(command, 1200, L"\"%ls\" -fshader-stage=%hs -o - -", glslc_path, stage);
    command[1199] = 0;

    STARTUPINFOW si;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = child_in_r;
    si.hStdOutput = child_out_w;
    si.hStdError = child_out_w;
    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof pi);
    const BOOL started = CreateProcessW(NULL, command, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi);
    CloseHandle(child_in_r);
    CloseHandle(child_out_w);
    if (!started) {
        CloseHandle(child_in_w);
        CloseHandle(child_out_r);
        die("cannot start glslc.exe", "");
    }

    DWORD written = 0;
    WriteFile(child_in_w, glsl, (DWORD)glsl_len, &written, NULL);
    CloseHandle(child_in_w);

    size_t cap = 65536, len = 0;
    unsigned char* buf = (unsigned char*)malloc(cap);
    if (!buf) die("out of memory", "");
    for (;;) {
        if (len + 65536 > cap) {
            cap *= 2;
            buf = (unsigned char*)realloc(buf, cap);
            if (!buf) die("out of memory", "");
        }
        DWORD got = 0;
        if (!ReadFile(child_out_r, buf + len, (DWORD)(cap - len), &got, NULL) || got == 0) break;
        len += got;
    }
    CloseHandle(child_out_r);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    if (code != 0) {
        buf[len < cap ? len : cap - 1] = 0;
        char msg[2048] = "";
        strncpy(msg, (char*)buf, sizeof msg - 1);
        free(buf);
        die("a shader does not compile:\n", msg);
    }
    *out_size = len;
    return buf;
}

/* ---- pipelines: Vulkan bakes vertex layout and depth state into these, so
   every 2D program (built-in or custom) gets the flat layout with depth
   testing off, and the one 3D program gets its own layout with it on ---- */

static VkPipeline make_pipeline(const void* vs_code, size_t vs_size, const void* fs_code,
                                size_t fs_size, bool is_3d) {
    VkShaderModuleCreateInfo smi;
    memset(&smi, 0, sizeof smi);
    smi.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    smi.codeSize = vs_size;
    smi.pCode = (const uint32_t*)vs_code;
    VkShaderModule vs_module = VK_NULL_HANDLE, fs_module = VK_NULL_HANDLE;
    if (vkCreateShaderModule(device, &smi, NULL, &vs_module) != VK_SUCCESS)
        die("the vertex shader's SPIR-V is invalid", "");
    smi.codeSize = fs_size;
    smi.pCode = (const uint32_t*)fs_code;
    if (vkCreateShaderModule(device, &smi, NULL, &fs_module) != VK_SUCCESS)
        die("the fragment shader's SPIR-V is invalid", "");

    VkPipelineShaderStageCreateInfo stages[2];
    memset(stages, 0, sizeof stages);
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vs_module;
    stages[0].pName = "main";
    stages[1] = stages[0];
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fs_module;

    const VkVertexInputBindingDescription binding = {
        0, (uint32_t)((is_3d ? 9 : 7) * sizeof(float)), VK_VERTEX_INPUT_RATE_VERTEX};
    const VkVertexInputAttributeDescription attrs2d[3] = {
        {0, 0, VK_FORMAT_R32G32_SFLOAT, 0},
        {1, 0, VK_FORMAT_R32G32B32_SFLOAT, 8},
        {2, 0, VK_FORMAT_R32G32_SFLOAT, 20},
    };
    const VkVertexInputAttributeDescription attrs3d[3] = {
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0},
        {1, 0, VK_FORMAT_R32G32B32_SFLOAT, 12},
        {2, 0, VK_FORMAT_R32G32B32_SFLOAT, 24},
    };
    VkPipelineVertexInputStateCreateInfo vi;
    memset(&vi, 0, sizeof vi);
    vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vi.vertexBindingDescriptionCount = 1;
    vi.pVertexBindingDescriptions = &binding;
    vi.vertexAttributeDescriptionCount = 3;
    vi.pVertexAttributeDescriptions = is_3d ? attrs3d : attrs2d;

    VkPipelineInputAssemblyStateCreateInfo ia;
    memset(&ia, 0, sizeof ia);
    ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    /* A negative-height viewport flips Vulkan's y-down clip space back to
       y-up, so the same shader source works unchanged on every backend. */
    const VkViewport viewport = {0.0f, (float)size_y, (float)size_x, -(float)size_y, 0.0f, 1.0f};
    const VkRect2D scissor = {{0, 0}, {(uint32_t)size_x, (uint32_t)size_y}};
    VkPipelineViewportStateCreateInfo vp;
    memset(&vp, 0, sizeof vp);
    vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vp.viewportCount = 1;
    vp.pViewports = &viewport;
    vp.scissorCount = 1;
    vp.pScissors = &scissor;

    VkPipelineRasterizationStateCreateInfo rs;
    memset(&rs, 0, sizeof rs);
    rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms;
    memset(&ms, 0, sizeof ms);
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineDepthStencilStateCreateInfo ds;
    memset(&ds, 0, sizeof ds);
    ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    ds.depthTestEnable = is_3d;
    ds.depthWriteEnable = is_3d;
    ds.depthCompareOp = VK_COMPARE_OP_LESS;

    VkPipelineColorBlendAttachmentState cba;
    memset(&cba, 0, sizeof cba);
    cba.blendEnable = VK_TRUE;
    cba.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    cba.colorBlendOp = VK_BLEND_OP_ADD;
    cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    cba.alphaBlendOp = VK_BLEND_OP_ADD;
    cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                         VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo cb;
    memset(&cb, 0, sizeof cb);
    cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb.attachmentCount = 1;
    cb.pAttachments = &cba;

    VkGraphicsPipelineCreateInfo pci;
    memset(&pci, 0, sizeof pci);
    pci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pci.stageCount = 2;
    pci.pStages = stages;
    pci.pVertexInputState = &vi;
    pci.pInputAssemblyState = &ia;
    pci.pViewportState = &vp;
    pci.pRasterizationState = &rs;
    pci.pMultisampleState = &ms;
    pci.pDepthStencilState = &ds;
    pci.pColorBlendState = &cb;
    pci.layout = pipeline_layout;
    pci.renderPass = render_pass;
    pci.subpass = 0;

    VkPipeline pipeline = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &pci, NULL, &pipeline) != VK_SUCCESS)
        die("cannot create a graphics pipeline", "");
    vkDestroyShaderModule(device, vs_module, NULL);
    vkDestroyShaderModule(device, fs_module, NULL);
    return pipeline;
}

static uint32_t make_program(const char* vs_glsl, const char* fs_glsl, const uniform_slot* uniforms,
                             int uniform_count, uint32_t push_size, bool is_3d) {
    size_t vs_len = 0, fs_len = 0;
    void* vs_spv = run_glslc("vertex", vs_glsl, strlen(vs_glsl), &vs_len);
    void* fs_spv = run_glslc("fragment", fs_glsl, strlen(fs_glsl), &fs_len);
    if (program_count == PROGRAMS) die("too many shaders", "");
    program_t* p = &programs[program_count];
    memset(p, 0, sizeof *p);
    p->pipeline = make_pipeline(vs_spv, vs_len, fs_spv, fs_len, is_3d);
    for (int i = 0; i < uniform_count; ++i) p->uniforms[i] = uniforms[i];
    p->uniform_count = uniform_count;
    p->push_size = push_size;
    free(vs_spv);
    free(fs_spv);
    return ++program_count;
}

/* ---- the default 2D shader: a textured, tinted triangle ---- */

static void make_basic_shader(void) {
    static const char* vs =
        "#version 450\n"
        "layout(location=0) in vec2 position;\n"
        "layout(location=1) in vec3 color;\n"
        "layout(location=2) in vec2 uv;\n"
        "layout(location=0) out vec3 tone;\n"
        "layout(location=1) out vec2 at;\n"
        "void main() {\n"
        "    gl_Position = vec4(position, 0.0, 1.0);\n"
        "    tone = color;\n"
        "    at = uv;\n"
        "}\n";
    static const char* fs =
        "#version 450\n"
        "layout(location=0) in vec3 tone;\n"
        "layout(location=1) in vec2 at;\n"
        "layout(set=0, binding=0) uniform sampler2D image;\n"
        "layout(location=0) out vec4 pixel;\n"
        "void main() {\n"
        "    pixel = texture(image, at) * vec4(tone, 1.0);\n"
        "}\n";
    basic = current = make_program(vs, fs, NULL, 0, 0, false);
}

/* ---- the GLSL layout rewriter behind the public gfx_shader(): plain GLSL
   is compiled by glslc as given, except that Vulkan needs explicit
   attribute, varying and uniform locations, which desktop GL assigns by
   name on its own ---- */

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

/* The vertex attributes the flat 2D vertex buffer offers, by name. */
static bool attribute_of(const char* name, int* location) {
    if (!strcmp(name, "position")) { *location = 0; return true; }
    if (!strcmp(name, "color")) { *location = 1; return true; }
    if (!strcmp(name, "uv")) { *location = 2; return true; }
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

    /* Varyings: the vertex shader's "out" variables, in a shared table. */
    typedef struct { char name[32], type[16]; } varying;
    varying varyings[16];
    int varying_n = 0;
    for (int i = 0; i < vs_n; ++i)
        if (!strcmp(vs_decls[i].qual, "out") && varying_n < 16) {
            strcpy(varyings[varying_n].name, vs_decls[i].name);
            strcpy(varyings[varying_n].type, vs_decls[i].type);
            ++varying_n;
        }

    /* Float uniforms share one push-constant block; offsets are assigned
       once, so the same name lines up in both stages' own declarations. */
    char uniform_names[16][32];
    uint32_t uniform_offsets[16];
    int uniform_n = 0;
    for (int pass = 0; pass < 2; ++pass) {
        const int n = pass ? fs_n : vs_n;
        const glsl_decl* decls = pass ? fs_decls : vs_decls;
        for (int i = 0; i < n; ++i) {
            if (strcmp(decls[i].qual, "uniform") || !strcmp(decls[i].type, "sampler2D")) continue;
            bool known = false;
            for (int j = 0; j < uniform_n; ++j) known = known || !strcmp(uniform_names[j], decls[i].name);
            if (known) continue;
            if (strcmp(decls[i].type, "float")) die("a custom uniform must be a float: ", decls[i].name);
            if (uniform_n >= 16) die("a shader declares too many uniforms", "");
            strcpy(uniform_names[uniform_n], decls[i].name);
            uniform_offsets[uniform_n] = (uint32_t)uniform_n * 4;
            ++uniform_n;
        }
    }
    const uint32_t push_size = (uint32_t)uniform_n * 4;

    sb vs, fs;
    memset(&vs, 0, sizeof vs);
    memset(&fs, 0, sizeof fs);

    /* ---- vertex shader ---- */
    sb_add(&vs, "#version 450\n");
    for (int i = 0; i < vs_n; ++i)
        if (!strcmp(vs_decls[i].qual, "in")) {
            int location;
            if (!attribute_of(vs_decls[i].name, &location))
                die("a vertex shader input must be named position, color or uv: ", vs_decls[i].name);
            sb_fmt(&vs, "layout(location=%d) in %s %s;\n", location, vs_decls[i].type,
                   vs_decls[i].name);
        }
    for (int i = 0; i < varying_n; ++i)
        sb_fmt(&vs, "layout(location=%d) out %s %s;\n", i, varyings[i].type, varyings[i].name);
    bool vs_floats = false;
    for (int i = 0; i < vs_n; ++i)
        if (!strcmp(vs_decls[i].qual, "uniform")) {
            if (!strcmp(vs_decls[i].type, "sampler2D"))
                sb_fmt(&vs, "layout(set=0, binding=0) uniform sampler2D %s;\n", vs_decls[i].name);
            else
                vs_floats = true;
        }
    if (vs_floats) {
        sb_add(&vs, "layout(push_constant) uniform Push {\n");
        for (int i = 0; i < vs_n; ++i)
            if (!strcmp(vs_decls[i].qual, "uniform") && strcmp(vs_decls[i].type, "sampler2D")) {
                uint32_t offset = 0;
                for (int j = 0; j < uniform_n; ++j)
                    if (!strcmp(uniform_names[j], vs_decls[i].name)) offset = uniform_offsets[j];
                sb_fmt(&vs, "    layout(offset=%u) float %s;\n", offset, vs_decls[i].name);
            }
        sb_add(&vs, "};\n");
    }
    sb_add(&vs, "void main() {\n");
    sb_add(&vs, vs_body);
    sb_add(&vs, "\n}\n");

    /* ---- fragment shader ---- */
    sb_add(&fs, "#version 450\n");
    for (int i = 0; i < varying_n; ++i)
        sb_fmt(&fs, "layout(location=%d) in %s %s;\n", i, varyings[i].type, varyings[i].name);
    for (int i = 0; i < fs_n; ++i)
        if (!strcmp(fs_decls[i].qual, "in")) {
            bool found = false;
            for (int j = 0; j < varying_n; ++j) found = found || !strcmp(varyings[j].name, fs_decls[i].name);
            if (!found)
                die("a fragment shader input has no matching vertex output: ", fs_decls[i].name);
        }
    int out_count = 0;
    for (int i = 0; i < fs_n; ++i)
        if (!strcmp(fs_decls[i].qual, "out")) {
            sb_fmt(&fs, "layout(location=0) out %s %s;\n", fs_decls[i].type, fs_decls[i].name);
            ++out_count;
        }
    if (out_count != 1) die("a fragment shader needs exactly one out vec4 for its colour", "");
    bool fs_floats = false;
    for (int i = 0; i < fs_n; ++i)
        if (!strcmp(fs_decls[i].qual, "uniform")) {
            if (!strcmp(fs_decls[i].type, "sampler2D"))
                sb_fmt(&fs, "layout(set=0, binding=0) uniform sampler2D %s;\n", fs_decls[i].name);
            else
                fs_floats = true;
        }
    if (fs_floats) {
        sb_add(&fs, "layout(push_constant) uniform Push {\n");
        for (int i = 0; i < fs_n; ++i)
            if (!strcmp(fs_decls[i].qual, "uniform") && strcmp(fs_decls[i].type, "sampler2D")) {
                uint32_t offset = 0;
                for (int j = 0; j < uniform_n; ++j)
                    if (!strcmp(uniform_names[j], fs_decls[i].name)) offset = uniform_offsets[j];
                sb_fmt(&fs, "    layout(offset=%u) float %s;\n", offset, fs_decls[i].name);
            }
        sb_add(&fs, "};\n");
    }
    sb_add(&fs, "void main() {\n");
    sb_add(&fs, fs_body);
    sb_add(&fs, "\n}\n");

    uniform_slot slots[16];
    for (int i = 0; i < uniform_n; ++i) {
        strncpy(slots[i].name, uniform_names[i], 31);
        slots[i].offset = uniform_offsets[i];
    }
    const uint32_t id = make_program(vs.data, fs.data, slots, uniform_n, push_size, false);
    sb_free(&vs);
    sb_free(&fs);
    return id;
}

/* ---- the default built-in state, and the flat 2D vertex buffer ---- */

static VkBuffer vertex_buffer;
static VkDeviceMemory vertex_buffer_memory;
static void* vertex_mapped;
static size_t vertex_buffer_cap;
static float* vertices;
static size_t count, capacity;

static VkFormat choose_depth_format(void) {
    static const VkFormat candidates[] = {VK_FORMAT_D32_SFLOAT, VK_FORMAT_D24_UNORM_S8_UINT,
                                          VK_FORMAT_D32_SFLOAT_S8_UINT};
    for (int i = 0; i < 3; ++i) {
        VkFormatProperties props;
        vkGetPhysicalDeviceFormatProperties(phys, candidates[i], &props);
        if (props.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)
            return candidates[i];
    }
    die("no usable depth format", "");
    return VK_FORMAT_UNDEFINED;
}

static void set_up(void) {
    depth_format = choose_depth_format();
    depth_aspect = depth_format == VK_FORMAT_D32_SFLOAT
                       ? VK_IMAGE_ASPECT_DEPTH_BIT
                       : VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;

    make_image((uint32_t)size_x, (uint32_t)size_y, VK_FORMAT_R8G8B8A8_UNORM,
              VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                  VK_IMAGE_USAGE_TRANSFER_DST_BIT,
              &canvas_image, &canvas_memory);
    canvas_view = make_view(canvas_image, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT);
    make_image((uint32_t)size_x, (uint32_t)size_y, depth_format,
              VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, &depth_image, &depth_memory);
    depth_view = make_view(depth_image, depth_format, depth_aspect);

    VkAttachmentDescription attachments[2];
    memset(attachments, 0, sizeof attachments);
    attachments[0].format = VK_FORMAT_R8G8B8A8_UNORM;
    attachments[0].samples = VK_SAMPLE_COUNT_1_BIT;
    attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[0].initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    attachments[0].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    attachments[1].format = depth_format;
    attachments[1].samples = VK_SAMPLE_COUNT_1_BIT;
    attachments[1].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    attachments[1].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachments[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    attachments[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachments[1].initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    attachments[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    const VkAttachmentReference color_ref = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    const VkAttachmentReference depth_ref = {1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass;
    memset(&subpass, 0, sizeof subpass);
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &color_ref;
    subpass.pDepthStencilAttachment = &depth_ref;
    VkRenderPassCreateInfo rpi;
    memset(&rpi, 0, sizeof rpi);
    rpi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    rpi.attachmentCount = 2;
    rpi.pAttachments = attachments;
    rpi.subpassCount = 1;
    rpi.pSubpasses = &subpass;
    vkCreateRenderPass(device, &rpi, NULL, &render_pass);

    const VkImageView fb_views[2] = {canvas_view, depth_view};
    VkFramebufferCreateInfo fbi;
    memset(&fbi, 0, sizeof fbi);
    fbi.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    fbi.renderPass = render_pass;
    fbi.attachmentCount = 2;
    fbi.pAttachments = fb_views;
    fbi.width = (uint32_t)size_x;
    fbi.height = (uint32_t)size_y;
    fbi.layers = 1;
    vkCreateFramebuffer(device, &fbi, NULL, &framebuffer);

    /* The canvas starts life undefined; bring it to its resting layout
       before the render pass (which never transitions it) first uses it. */
    begin_cmd();
    image_barrier(canvas_image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                 VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                 VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
    image_barrier(depth_image, depth_aspect, VK_IMAGE_LAYOUT_UNDEFINED,
                 VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, 0,
                 VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                 VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT);
    end_and_run();

    make_buffer((VkDeviceSize)size_x * size_y * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
               VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
               &staging_buffer, &staging_memory);
    vkMapMemory(device, staging_memory, 0, VK_WHOLE_SIZE, 0, &staging_mapped);

    VkSamplerCreateInfo si;
    memset(&si, 0, sizeof si);
    si.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    si.magFilter = VK_FILTER_NEAREST;
    si.minFilter = VK_FILTER_NEAREST;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.maxLod = 0.25f;
    vkCreateSampler(device, &si, NULL, &sampler);

    VkDescriptorSetLayoutBinding binding;
    memset(&binding, 0, sizeof binding);
    binding.binding = 0;
    binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    binding.descriptorCount = 1;
    binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo li;
    memset(&li, 0, sizeof li);
    li.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    li.bindingCount = 1;
    li.pBindings = &binding;
    vkCreateDescriptorSetLayout(device, &li, NULL, &desc_layout);

    const VkDescriptorPoolSize psize = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1};
    VkDescriptorPoolCreateInfo pi;
    memset(&pi, 0, sizeof pi);
    pi.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pi.maxSets = 1;
    pi.poolSizeCount = 1;
    pi.pPoolSizes = &psize;
    vkCreateDescriptorPool(device, &pi, NULL, &desc_pool);

    VkDescriptorSetAllocateInfo ai;
    memset(&ai, 0, sizeof ai);
    ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    ai.descriptorPool = desc_pool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &desc_layout;
    vkAllocateDescriptorSets(device, &ai, &desc_set);

    const VkPushConstantRange pcr = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                                     144};
    VkPipelineLayoutCreateInfo pli;
    memset(&pli, 0, sizeof pli);
    pli.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &desc_layout;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &pcr;
    vkCreatePipelineLayout(device, &pli, NULL, &pipeline_layout);

    reset_3d();
    const unsigned char one[4] = {255, 255, 255, 255};
    white = make_texture(one, 1, 1);
    make_basic_shader();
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
    kind.lpszClassName = L"dustinc-vk";
    RegisterClassW(&kind);

    wchar_t name[256];
    if (!MultiByteToWideChar(CP_UTF8, 0, title, -1, name, 256)) name[0] = 0;
    RECT area = {0, 0, width, height};
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRect(&area, style, FALSE);
    window = CreateWindowW(L"dustinc-vk", name, style, CW_USEDEFAULT, CW_USEDEFAULT,
                           area.right - area.left, area.bottom - area.top, NULL, NULL,
                           kind.hInstance, NULL);
    if (!window) return false;

    VkApplicationInfo app;
    memset(&app, 0, sizeof app);
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "dustinc";
    app.apiVersion = VK_API_VERSION_1_1;
    static const char* instance_extensions[] = {"VK_KHR_surface", "VK_KHR_win32_surface"};
    VkInstanceCreateInfo ici;
    memset(&ici, 0, sizeof ici);
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = 2;
    ici.ppEnabledExtensionNames = instance_extensions;
    if (vkCreateInstance(&ici, NULL, &instance) != VK_SUCCESS) {
        gfx_close();
        return false;
    }

    VkWin32SurfaceCreateInfoKHR sci;
    memset(&sci, 0, sizeof sci);
    sci.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR;
    sci.hinstance = kind.hInstance;
    sci.hwnd = window;
    if (vkCreateWin32SurfaceKHR(instance, &sci, NULL, &surface) != VK_SUCCESS) {
        gfx_close();
        return false;
    }

    uint32_t device_count = 0;
    vkEnumeratePhysicalDevices(instance, &device_count, NULL);
    if (!device_count) {
        gfx_close();
        return false;
    }
    VkPhysicalDevice* found = (VkPhysicalDevice*)malloc(device_count * sizeof(VkPhysicalDevice));
    if (!found) die("out of memory", "");
    vkEnumeratePhysicalDevices(instance, &device_count, found);
    bool have_queue = false;
    for (uint32_t d = 0; d < device_count && !have_queue; ++d) {
        uint32_t family_count = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(found[d], &family_count, NULL);
        VkQueueFamilyProperties* families =
            (VkQueueFamilyProperties*)malloc(family_count * sizeof(VkQueueFamilyProperties));
        if (!families) die("out of memory", "");
        vkGetPhysicalDeviceQueueFamilyProperties(found[d], &family_count, families);
        for (uint32_t f = 0; f < family_count; ++f) {
            VkBool32 present = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(found[d], f, surface, &present);
            if ((families[f].queueFlags & VK_QUEUE_GRAPHICS_BIT) && present) {
                phys = found[d];
                queue_family = f;
                have_queue = true;
                break;
            }
        }
        free(families);
    }
    free(found);
    if (!have_queue) {
        gfx_close();
        return false;
    }

    const float priority = 1.0f;
    VkDeviceQueueCreateInfo qci;
    memset(&qci, 0, sizeof qci);
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueFamilyIndex = queue_family;
    qci.queueCount = 1;
    qci.pQueuePriorities = &priority;
    static const char* device_extensions[] = {"VK_KHR_swapchain"};
    VkDeviceCreateInfo dci;
    memset(&dci, 0, sizeof dci);
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = 1;
    dci.ppEnabledExtensionNames = device_extensions;
    if (vkCreateDevice(phys, &dci, NULL, &device) != VK_SUCCESS) {
        gfx_close();
        return false;
    }
    vkGetDeviceQueue(device, queue_family, 0, &queue);

    VkSurfaceCapabilitiesKHR caps;
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(phys, surface, &caps);
    uint32_t format_count = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(phys, surface, &format_count, NULL);
    VkSurfaceFormatKHR* formats = (VkSurfaceFormatKHR*)malloc(format_count * sizeof(VkSurfaceFormatKHR));
    if (!formats) die("out of memory", "");
    vkGetPhysicalDeviceSurfaceFormatsKHR(phys, surface, &format_count, formats);
    VkFormat swap_format = formats[0].format;
    VkColorSpaceKHR swap_space = formats[0].colorSpace;
    if (format_count == 1 && swap_format == VK_FORMAT_UNDEFINED) {
        swap_format = VK_FORMAT_B8G8R8A8_UNORM;
        swap_space = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    }
    free(formats);

    VkSwapchainCreateInfoKHR scci;
    memset(&scci, 0, sizeof scci);
    scci.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    scci.surface = surface;
    scci.minImageCount = caps.minImageCount < 2 ? 2 : caps.minImageCount;
    scci.imageFormat = swap_format;
    scci.imageColorSpace = swap_space;
    scci.imageExtent.width = (uint32_t)width;
    scci.imageExtent.height = (uint32_t)height;
    scci.imageArrayLayers = 1;
    scci.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    scci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    scci.preTransform = caps.currentTransform;
    scci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    scci.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    scci.clipped = VK_TRUE;
    if (vkCreateSwapchainKHR(device, &scci, NULL, &swapchain) != VK_SUCCESS) {
        gfx_close();
        return false;
    }
    vkGetSwapchainImagesKHR(device, swapchain, &swap_image_count, NULL);
    swap_images = (VkImage*)malloc(swap_image_count * sizeof(VkImage));
    if (!swap_images) die("out of memory", "");
    vkGetSwapchainImagesKHR(device, swapchain, &swap_image_count, swap_images);

    VkFenceCreateInfo fci;
    memset(&fci, 0, sizeof fci);
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    vkCreateFence(device, &fci, NULL, &acquire_fence);

    VkCommandPoolCreateInfo cpi;
    memset(&cpi, 0, sizeof cpi);
    cpi.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpi.queueFamilyIndex = queue_family;
    vkCreateCommandPool(device, &cpi, NULL, &cmd_pool);
    VkCommandBufferAllocateInfo cbai;
    memset(&cbai, 0, sizeof cbai);
    cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool = cmd_pool;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1;
    vkAllocateCommandBuffers(device, &cbai, &cmd);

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
    uint32_t index = 0;
    vkAcquireNextImageKHR(device, swapchain, UINT64_MAX, VK_NULL_HANDLE, acquire_fence, &index);
    vkWaitForFences(device, 1, &acquire_fence, VK_TRUE, UINT64_MAX);
    vkResetFences(device, 1, &acquire_fence);

    begin_cmd();
    image_barrier(swap_images[index], VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                 VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    image_barrier(canvas_image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                 VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                 VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                 VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkImageBlit region;
    memset(&region, 0, sizeof region);
    region.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.srcSubresource.layerCount = 1;
    region.srcOffsets[1].x = size_x;
    region.srcOffsets[1].y = size_y;
    region.srcOffsets[1].z = 1;
    region.dstSubresource = region.srcSubresource;
    region.dstOffsets[1] = region.srcOffsets[1];
    vkCmdBlitImage(cmd, canvas_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, swap_images[index],
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region, VK_FILTER_NEAREST);
    image_barrier(canvas_image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                 VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT,
                 VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                 VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
    image_barrier(swap_images[index], VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                 VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_ACCESS_TRANSFER_WRITE_BIT, 0,
                 VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    end_and_run();

    VkPresentInfoKHR pi;
    memset(&pi, 0, sizeof pi);
    pi.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    pi.swapchainCount = 1;
    pi.pSwapchains = &swapchain;
    pi.pImageIndices = &index;
    vkQueuePresentKHR(queue, &pi);
}

void gfx_close(void) {
    if (device) vkDeviceWaitIdle(device);
    for (uint32_t i = 0; i < texture_count; ++i) release_texture(i + 1);
    free(textures);
    textures = NULL;
    texture_count = texture_cap = 0;
    for (int i = 0; i < CACHED; ++i) free(cache[i].text);
    memset(cache, 0, sizeof cache);
    clock_of_use = 0;
    for (uint32_t i = 0; i < mesh_count; ++i) {
        if (meshes[i].buffer) vkDestroyBuffer(device, meshes[i].buffer, NULL);
        if (meshes[i].memory) vkFreeMemory(device, meshes[i].memory, NULL);
    }
    memset(meshes, 0, sizeof meshes);
    mesh_count = 0;
    for (uint32_t i = 0; i < program_count; ++i)
        if (programs[i].pipeline) vkDestroyPipeline(device, programs[i].pipeline, NULL);
    memset(programs, 0, sizeof programs);
    program_count = basic = current = solid = 0;
    if (vertex_buffer) vkDestroyBuffer(device, vertex_buffer, NULL);
    if (vertex_buffer_memory) vkFreeMemory(device, vertex_buffer_memory, NULL);
    vertex_buffer = VK_NULL_HANDLE;
    vertex_buffer_memory = VK_NULL_HANDLE;
    vertex_buffer_cap = 0;
    free(vertices);
    vertices = NULL;
    count = capacity = 0;
    if (sampler) vkDestroySampler(device, sampler, NULL);
    if (pipeline_layout) vkDestroyPipelineLayout(device, pipeline_layout, NULL);
    if (desc_pool) vkDestroyDescriptorPool(device, desc_pool, NULL);
    if (desc_layout) vkDestroyDescriptorSetLayout(device, desc_layout, NULL);
    if (staging_buffer) vkDestroyBuffer(device, staging_buffer, NULL);
    if (staging_memory) vkFreeMemory(device, staging_memory, NULL);
    if (framebuffer) vkDestroyFramebuffer(device, framebuffer, NULL);
    if (render_pass) vkDestroyRenderPass(device, render_pass, NULL);
    if (depth_view) vkDestroyImageView(device, depth_view, NULL);
    if (depth_image) vkDestroyImage(device, depth_image, NULL);
    if (depth_memory) vkFreeMemory(device, depth_memory, NULL);
    if (canvas_view) vkDestroyImageView(device, canvas_view, NULL);
    if (canvas_image) vkDestroyImage(device, canvas_image, NULL);
    if (canvas_memory) vkFreeMemory(device, canvas_memory, NULL);
    if (acquire_fence) vkDestroyFence(device, acquire_fence, NULL);
    if (cmd_pool) vkDestroyCommandPool(device, cmd_pool, NULL);
    free(swap_images);
    swap_images = NULL;
    swap_image_count = 0;
    if (swapchain) vkDestroySwapchainKHR(device, swapchain, NULL);
    if (device) vkDestroyDevice(device, NULL);
    if (surface) vkDestroySurfaceKHR(instance, surface, NULL);
    if (instance) vkDestroyInstance(instance, NULL);
    sampler = VK_NULL_HANDLE;
    pipeline_layout = VK_NULL_HANDLE;
    desc_pool = VK_NULL_HANDLE;
    desc_layout = VK_NULL_HANDLE;
    desc_set = VK_NULL_HANDLE;
    staging_buffer = VK_NULL_HANDLE;
    staging_memory = VK_NULL_HANDLE;
    staging_mapped = NULL;
    framebuffer = VK_NULL_HANDLE;
    render_pass = VK_NULL_HANDLE;
    depth_view = canvas_view = VK_NULL_HANDLE;
    depth_image = canvas_image = VK_NULL_HANDLE;
    depth_memory = canvas_memory = VK_NULL_HANDLE;
    acquire_fence = VK_NULL_HANDLE;
    cmd_pool = VK_NULL_HANDLE;
    cmd = VK_NULL_HANDLE;
    swapchain = VK_NULL_HANDLE;
    device = VK_NULL_HANDLE;
    surface = VK_NULL_HANDLE;
    instance = VK_NULL_HANDLE;
    phys = VK_NULL_HANDLE;
    queue = VK_NULL_HANDLE;
    if (window) DestroyWindow(window);
    window = NULL;
}

void gfx_clear(double r, double g, double b) {
    if (!device) return;
    begin_cmd();
    image_barrier(canvas_image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                 VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                 VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkClearColorValue cc;
    cc.float32[0] = (float)r;
    cc.float32[1] = (float)g;
    cc.float32[2] = (float)b;
    cc.float32[3] = 1.0f;
    VkImageSubresourceRange color_range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(cmd, canvas_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &cc, 1, &color_range);
    image_barrier(canvas_image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                 VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                 VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                 VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);

    image_barrier(depth_image, depth_aspect, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                 VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
                 VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkClearDepthStencilValue dc = {1.0f, 0};
    VkImageSubresourceRange depth_range = {depth_aspect, 0, 1, 0, 1};
    vkCmdClearDepthStencilImage(cmd, depth_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &dc, 1,
                               &depth_range);
    image_barrier(depth_image, depth_aspect, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                 VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                 VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                 VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT);
    end_and_run();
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
    if (!device || !count) {
        count = 0;
        return;
    }
    if (capacity > vertex_buffer_cap) {
        if (vertex_buffer) vkDestroyBuffer(device, vertex_buffer, NULL);
        if (vertex_buffer_memory) vkFreeMemory(device, vertex_buffer_memory, NULL);
        make_buffer(capacity * sizeof(float), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                   VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                   &vertex_buffer, &vertex_buffer_memory);
        vkMapMemory(device, vertex_buffer_memory, 0, VK_WHOLE_SIZE, 0, &vertex_mapped);
        vertex_buffer_cap = capacity;
    }
    memcpy(vertex_mapped, vertices, count * sizeof(float));

    program_t* p = &programs[current - 1];
    begin_cmd();
    VkRenderPassBeginInfo rbi;
    memset(&rbi, 0, sizeof rbi);
    rbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rbi.renderPass = render_pass;
    rbi.framebuffer = framebuffer;
    rbi.renderArea.extent.width = (uint32_t)size_x;
    rbi.renderArea.extent.height = (uint32_t)size_y;
    vkCmdBeginRenderPass(cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p->pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout, 0, 1, &desc_set, 0,
                           NULL);
    const VkDeviceSize offset = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &vertex_buffer, &offset);
    if (p->push_size)
        vkCmdPushConstants(cmd, pipeline_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, p->push_size, p->push_shadow);
    vkCmdDraw(cmd, (uint32_t)(count / 7), 1, 0, 0);
    vkCmdEndRenderPass(cmd);
    end_and_run();
    need_resolve = true;
    count = 0;
}

/* 0 selects the built-in shader that only passes the colour on. */
void gfx_use(uint32_t program) {
    if (!device) return;
    current = program ? program : basic;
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

/* Copies canvas_image into the staging buffer, unless already done since
   the last draw. (0, 0) in the result is the top left corner. */
static void resolve_pixels(void) {
    if (!need_resolve) return;
    begin_cmd();
    image_barrier(canvas_image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                 VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                 VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                 VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy region;
    memset(&region, 0, sizeof region);
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.layerCount = 1;
    region.imageExtent.width = (uint32_t)size_x;
    region.imageExtent.height = (uint32_t)size_y;
    region.imageExtent.depth = 1;
    vkCmdCopyImageToBuffer(cmd, canvas_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, staging_buffer, 1,
                          &region);
    image_barrier(canvas_image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                 VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT,
                 VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                 VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
    end_and_run();
    need_resolve = false;
}

/* 0xRRGGBB of the frame being drawn; (0, 0) is the top left corner. */
uint32_t gfx_pixel(int32_t x, int32_t y) {
    if (!device || x < 0 || y < 0 || x >= size_x || y >= size_y) return 0;
    resolve_pixels();
    const unsigned char* row = (const unsigned char*)staging_mapped + (size_t)y * size_x * 4;
    const unsigned char* p = row + (size_t)x * 4;
    return (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
}

bool gfx_save_bmp(const char* path) {
    if (!device) return false;
    resolve_pixels();
    const uint32_t row_bytes = ((uint32_t)size_x * 3 + 3) & ~3u, bytes = row_bytes * (uint32_t)size_y;
    unsigned char* data = (unsigned char*)calloc(bytes, 1);
    wchar_t name[1024];
    if (!data || !MultiByteToWideChar(CP_UTF8, 0, path, -1, name, 1024)) {
        free(data);
        return false;
    }
    /* BMP rows go bottom-up; the canvas is top-down. */
    for (int y = 0; y < size_y; ++y) {
        const unsigned char* src = (const unsigned char*)staging_mapped + (size_t)y * size_x * 4;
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
    mesh* m = &meshes[mesh_count];
    make_buffer(used * sizeof(float), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
               VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &m->buffer,
               &m->memory);
    void* mapped = NULL;
    vkMapMemory(device, m->memory, 0, VK_WHOLE_SIZE, 0, &mapped);
    memcpy(mapped, corners, used * sizeof(float));
    vkUnmapMemory(device, m->memory);
    m->count = (uint32_t)(used / 9);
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
   column0*x + column1*y + column2*z + column3*w. This is exactly GLSL's own
   column-major convention, so no transposing is needed before uploading. */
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

static void make_solid_shader(void) {
    static const char* vs =
        "#version 450\n"
        "layout(location=0) in vec3 position;\n"
        "layout(location=1) in vec3 normal;\n"
        "layout(location=2) in vec3 color;\n"
        "layout(location=0) out vec3 v_normal;\n"
        "layout(location=1) out vec3 v_tone;\n"
        "layout(push_constant) uniform Push {\n"
        "    layout(offset=0) mat4 whole;\n"
        "    layout(offset=64) mat4 model;\n"
        "};\n"
        "void main() {\n"
        "    vec4 world = model * vec4(position, 1.0);\n"
        "    gl_Position = whole * world;\n"
        "    v_normal = mat3(model) * normal;\n"
        "    v_tone = color;\n"
        "}\n";
    static const char* fs =
        "#version 450\n"
        "layout(location=0) in vec3 v_normal;\n"
        "layout(location=1) in vec3 v_tone;\n"
        "layout(location=0) out vec4 pixel;\n"
        "layout(push_constant) uniform Push {\n"
        "    layout(offset=128) vec4 light_amb;\n"
        "};\n"
        "void main() {\n"
        "    float lit = max(dot(normalize(v_normal), light_amb.xyz), 0.0);\n"
        "    pixel = vec4(v_tone * (light_amb.w + (1.0 - light_amb.w) * lit), 1.0);\n"
        "}\n";
    static const uniform_slot slots[4] = {
        {"whole", 0},
        {"model", 64},
        {"light", 128},
        {"ambient", 140},
    };
    solid = make_program(vs, fs, slots, 4, 144, true);
}

/* Turns are in radians: around z first, then x, then y (heading). */
void gfx3d_draw(uint32_t which, double x, double y, double z, double turn_x, double turn_y,
                double turn_z, double scale_) {
    double whole[16], model[16], around[3][16], part[16], twice[16];
    if (!device || which < 1 || which > mesh_count) return;
    gfx_draw(); /* 2D triangles already given stay underneath */
    if (!solid) make_solid_shader();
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

    begin_cmd();
    VkRenderPassBeginInfo rbi;
    memset(&rbi, 0, sizeof rbi);
    rbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rbi.renderPass = render_pass;
    rbi.framebuffer = framebuffer;
    rbi.renderArea.extent.width = (uint32_t)size_x;
    rbi.renderArea.extent.height = (uint32_t)size_y;
    vkCmdBeginRenderPass(cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p->pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout, 0, 1, &desc_set, 0,
                           NULL);
    const VkDeviceSize offset = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &meshes[which - 1].buffer, &offset);
    vkCmdPushConstants(cmd, pipeline_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                       0, p->push_size, p->push_shadow);
    vkCmdDraw(cmd, meshes[which - 1].count, 1, 0, 0);
    vkCmdEndRenderPass(cmd);
    end_and_run();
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
