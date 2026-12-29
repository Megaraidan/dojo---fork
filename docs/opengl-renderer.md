# OpenGL renderer for Dojo 0.1.4 — implementation handoff

This is the detailed, file-by-file plan for adding OpenGL as a third renderer beside Vulkan and the
software rasterizer, selectable in the launcher and in the in-game options menu, with v-sync, full
screen, resolution (`scale`), upscaling/downsampling and the CRT look.

It is written so another agent can implement it without re-deriving the design. Read sections 3 and 4
before writing code: they contain the two things that are easy to get wrong (the renderer seam's
invariants, and the vertical-orientation rule).

---

## 1. Scope and constraints

- Only `Dojo-0.1.4` is touched.
- No changes to `decomp/`, `render.s`, `renderType`, the disc, `saves/`, vanilla `Dojo`,
  `Dojo-0.1.15 Unbuilt` or `.mod_backups`.
- No `PC_EXTRAS` work is needed: the renderer is host code, not game code. `PC_EXTRAS` gating still
  applies to any gameplay change made alongside this work, but this feature has none.
- Functional changes live in `src/` (port code) and the launcher; nothing is added to mods.
- The game must still build and run with no OpenGL at all: software remains the last fallback.
- Rebuild both `build/dojo.exe` and the root `Dojo.exe` launcher when done, keep
  `launcher.json`'s `enabled_mods == applied_mods` and `built_version = 0.1.15`.

Non-goals: OpenGL ES, WebGL, macOS (4.1 cap), GL 2.x/3.3 compatibility, geometry/tessellation
shaders, MSAA, depth/stencil, sRGB framebuffers.

---

## 2. The seam that already exists

`src/gpu_renderer.h` is the whole contract:

```c
typedef struct GpuRenderer {
    void (*triangle)(const GpuVertex v[3], const GpuDrawState *state);
    void (*fill)(int x, int y, int w, int h, uint32_t rgb);
    void (*vramWritten)(int x, int y, int w, int h);
    void (*vramRead)(int x, int y, int w, int h);
} GpuRenderer;
```

`gpu.c` calls those four callbacks; without a renderer it rasterizes into `g_vram` itself. The
hardware renderer is also the only owner of the presented picture, through the nine functions in
`src/vk_renderer.h`:

```c
int  VkRendererInit(SDL_Window *window, int scale, int margin);
void VkRendererPresent(float aspect);
const uint32_t *VkRendererCapture(int *width, int *height);
void VkRendererShutdown(void);
void VkRendererSetOverlay(const uint32_t *rgba, int changed);
void VkRendererSetScale(int scale);
void VkRendererSetVsync(int on);
void VkRendererSetDisplay(int downsample, int crt, int curvature);
const uint32_t *VkRendererCaptureShown(float aspect, int width, int height);
```

The GL backend mirrors that header exactly, with `GlRenderer` names, and registers itself with
`GpuSetRenderer(&sRenderer)` only after everything is initialized.

### Invariants every hardware renderer must keep

1. **Three surfaces**, in this order:

   | index | region in VRAM | console size | margin |
   |---|---|---|---|
   | `SURFACE_VRAM = 0` | `(0,0)` | `1024 x 512` | 0 |
   | `SURFACE_FB0 = 1` | `(0,0)` | `640 x 240` | `margin` |
   | `SURFACE_FB1 = 2` | `(0,240)` | `640 x 240` | `margin` |

   Each is drawn at `scale x scale` device pixels: `(s->w + 2*s->margin) * scale` wide,
   `s->h * scale` high.

2. **A 1x mirror of video memory** (`GL_R16UI`, 1024x512) that `UploadVram` keeps in step with
   `g_vram`, so `paint.frag` can draw uploaded content into surfaces and `draw.frag` can sample
   texture pages and CLUTs.

3. **Readback before the CPU reads VRAM.** `vramRead` (and any texture/CLUT that was drawn into)
   must bring the drawn pixels of the dirty box back into `g_vram` first, sampling the centre of
   each `scale x scale` block. This is `SyncSurface` in Vulkan.

4. **Clipping and widescreen margins.** A primitive whose clip rectangle lies wholly inside a
   display buffer draws into that buffer; otherwise into the VRAM surface. A full-width untextured
   fill or full-width edge stretches into the margins.

5. **The picture is the display area** `g_gpuDisplay`, not the whole surface: uv, origin and aspect
   come from `DisplaySource`.

6. **`vramWritten` = upload + repaint; `fill` = upload + scissored clear.** Do not conflate them:
   fills are solid and must not be read from `g_vram` through `paint.frag` (the CPU has already
   written the same colour, but a clear is cheaper and avoids a full-surface pass).

7. **Presentation is optional** when the window is hidden; readback for tests still works.

---

## 3. Coordinate systems — the corrected rule

The earlier feasibility note suggested `glClipControl(GL_UPPER_LEFT, GL_ZERO_TO_ONE)` so NDC would
match Vulkan. **Do not do that.** It breaks the `gl_FragCoord`-indexed shaders.

Derivation, with `H` the render target height:

| | NDC y = -1 | NDC y = +1 | `gl_FragCoord.y` at NDC -1 |
|---|---|---|---|
| Vulkan | framebuffer y = 0 (top) | y = H (bottom) | 0 |
| GL, default `LOWER_LEFT` | window y = 0 (bottom of drawable) | y = H | 0 |
| GL, `UPPER_LEFT` | window y = H (top) | y = 0 | H |

`shaders/paint.frag` and `shaders/downsample.frag` compute the source pixel from
`gl_FragCoord.xy`, and `shaders/draw.vert` computes NDC from the VRAM coordinate
(`position * 2 - 1`). Both rely on the invariant:

> NDC y = -1 ↔ `gl_FragCoord.y = 0` ↔ the first row of the surface / VRAM rectangle.

Default GL keeps that invariant; `GL_UPPER_LEFT` inverts only the vertex path, so painted
backgrounds (uploaded through `paint.frag`) would be upside down relative to textured polygons.

**Rule for `gl_renderer.c`:**

- Never call `glClipControl`; leave the default `GL_LOWER_LEFT` / `GL_NEGATIVE_ONE_TO_ONE`.
- Render every **framebuffer object** with `rect = {-1, -1, 1, 1}`.
- Render **only the default framebuffer** (the window) with `rect = {-1, 1, 1, -1}`, i.e. swap the
  y ends of `quad.vert`'s rect. This flips geometry and its `vCorner` interpolation together, so the
  picture lands right way up.
- `glReadPixels` from FBOs then reads rows top-down, exactly like the Vulkan readback loops.
- `glScissor` stays lower-left, but because FBO row 0 is the surface's top row, the **Vulkan
  scissor arithmetic transfers unchanged**:
  `glScissor((x0-left)*scale, (y0-s->y)*scale, (x1-x0)*scale, (y1-y0)*scale)`.
- Use full-window scissor for the window pass, so no y flip is needed there.

`present.frag` uses `gl_FragCoord` only for the shadow-mask triad phase; in the window pass that
phase is measured from the window bottom instead of the top (the aperture/scanline maths use
`corner`, not `gl_FragCoord`). This is a cosmetic phase shift, identical every frame. If exact parity
is wanted, pass the target height in `params.w` and use `params.w - 1.0 - gl_FragCoord.y` in
`Mask()`; not required.

Because of this, the backend does **not** need GL 4.5's `ARB_clip_control`. It still targets a 4.5
core context (see §5.1) for `layout(binding=)` on samplers and uniform blocks, but a 4.3 context
would do.

---

## 4. Design decisions

| Topic | Decision |
|---|---|
| Context | OpenGL 4.5 core, double buffered, no depth/stencil/MSAA, no sRGB framebuffer |
| Loading | `SDL_GL_LoadLibrary(NULL)` + `SDL_GL_GetProcAddress` for every entry point; no new DLL and no link dependency |
| Surfaces | one `GL_RGBA8` texture + FBO per surface, recreated on scale change |
| VRAM mirror | `GL_R16UI` texture, `GL_RED_INTEGER`/`GL_UNSIGNED_SHORT` uploads straight from `g_vram` |
| Push constants | one 48-byte `std140` UBO at binding 0, updated with `glBufferSubData` |
| Shaders | reuse `shaders/*.glsl`; generate GL variants at build time (4 substitutions) and embed them as C strings |
| Blending | `glBlendEquation`/`glBlendFuncSeparate` + `glBlendColor`, one branch per pipe |
| Readback | `glReadPixels(GL_RGBA, GL_UNSIGNED_BYTE)`; little-endian gives `0xAABBGGRR`, R in the low byte, the same layout the Vulkan code already unpacks |
| V-sync | `SDL_GL_SetSwapInterval`; no swapchain rebuild |
| Full screen | host's `SDL_SetWindowFullscreen`; GL drawable resizes automatically |
| Scale | recreate surfaces from `g_vram`, like `VkRendererSetScale` |
| Fallback | `auto`: Vulkan, then OpenGL, then software |

---

## 5. New files

```
src/gl_renderer.h        public API, mirrors vk_renderer.h
src/gl_renderer.c        the backend
src/gl_api.h             entry-point typedefs, table, loader macro
tools/embed_gl_shader.py shader substitution + C string embedding
```

`src/*.c` is globbed with `CONFIGURE_DEPENDS`, so `gl_renderer.c` joins the build with no source-list
edit. `gl_renderer.h` and `gl_api.h` need nothing in `CMakeLists.txt` either (the source directory is
already an include root).

### 5.1 `src/gl_renderer.h`

```c
/* The OpenGL renderer: the console GPU's primitives drawn by the graphics card at a multiple of the
 * console's resolution (gpu_renderer.h), and the shown picture presented to the window. */

#ifndef PORT_GL_RENDERER_H
#define PORT_GL_RENDERER_H

#include <stdint.h>
#include <SDL3/SDL.h>

/* Creates the renderer for the window at `scale` times the console's resolution, the display buffers
 * `margin` console pixels wider each side (widescreen); returns 0 if OpenGL is unavailable, and the
 * port then draws in software or tries Vulkan. */
int GlRendererInit(SDL_Window *window, int scale, int margin);
void GlRendererPresent(float aspect);
const uint32_t *GlRendererCapture(int *width, int *height);
void GlRendererShutdown(void);
void GlRendererSetOverlay(const uint32_t *rgba, int changed);
void GlRendererSetScale(int scale);
void GlRendererSetVsync(int on);
void GlRendererSetDisplay(int downsample, int crt, int curvature);
const uint32_t *GlRendererCaptureShown(float aspect, int width, int height);

#endif
```

### 5.2 `src/gl_api.h`

SDL3's `SDL_opengl.h` bundles Mesa's `gl.h` and a Khronos `glext.h` (`GL_GLEXT_VERSION 20220530`),
so **every** entry point used here already has a `PFNGL...PROC` typedef, including the GL 1.0/1.1
ones (`PFNGLCLEARPROC`, `PFNGLDRAWARRAYSPROC`, `PFNGLTEXSUBIMAGE2DPROC`, ...). Those typedefs use
`APIENTRYP`, which SDL defines as `__stdcall *` on Windows (`SDL_opengl.h:85`). **Do not write your
own typedefs**: hand-written ones are where the calling-convention bug comes from.

Note that `SDL_opengl.h` also declares the functions themselves (`GLAPI void GLAPIENTRY glClear(...)`).
Nothing links `opengl32`, and nothing here calls them, so that is harmless; just never take the
address of `glClear` the identifier — always go through `SDL_GL_GetProcAddress`.

```c
#ifndef PORT_GL_API_H
#define PORT_GL_API_H

#include <SDL3/SDL.h>
#include <SDL3/SDL_opengl.h>

/* One table, filled by SDL_GL_GetProcAddress once the context is current. The field names drop the
 * "gl" prefix; `gl.Clear(...)` reads the same as the API. */
typedef struct GlApi {
    PFNGLCLEARPROC Clear;
    PFNGLCLEARCOLORPROC ClearColor;
    PFNGLCOLORMASKPROC ColorMask;
    PFNGLENABLEPROC Enable;
    PFNGLDISABLEPROC Disable;
    PFNGLVIEWPORTPROC Viewport;
    PFNGLSCISSORPROC Scissor;
    PFNGLPIXELSTOREIPROC PixelStorei;
    PFNGLGENTEXTURESPROC GenTextures;
    PFNGLDELETETEXTURESPROC DeleteTextures;
    PFNGLBINDTEXTUREPROC BindTexture;
    PFNGLTEXPARAMETERIPROC TexParameteri;
    PFNGLTEXSTORAGE2DPROC TexStorage2D;
    PFNGLTEXSUBIMAGE2DPROC TexSubImage2D;
    PFNGLDRAWARRAYSPROC DrawArrays;
    PFNGLREADPIXELSPROC ReadPixels;
    PFNGLREADBUFFERPROC ReadBuffer;
    PFNGLFINISHPROC Finish;
    PFNGLGETERRORPROC GetError;
    PFNGLGETSTRINGPROC GetString;
    PFNGLGETINTEGERVPROC GetIntegerv;
    PFNGLACTIVETEXTUREPROC ActiveTexture;
    PFNGLBLENDCOLORPROC BlendColor;
    PFNGLBLENDEQUATIONPROC BlendEquation;
    PFNGLBLENDFUNCSEPARATEPROC BlendFuncSeparate;
    PFNGLGENBUFFERSPROC GenBuffers;
    PFNGLBINDBUFFERPROC BindBuffer;
    PFNGLBUFFERDATAPROC BufferData;
    PFNGLBUFFERSUBDATAPROC BufferSubData;
    PFNGLDELETEBUFFERSPROC DeleteBuffers;
    PFNGLBINDBUFFERBASEPROC BindBufferBase;
    PFNGLGENVERTEXARRAYSPROC GenVertexArrays;
    PFNGLBINDVERTEXARRAYPROC BindVertexArray;
    PFNGLDELETEVERTEXARRAYSPROC DeleteVertexArrays;
    PFNGLENABLEVERTEXATTRIBARRAYPROC EnableVertexAttribArray;
    PFNGLVERTEXATTRIBPOINTERPROC VertexAttribPointer;
    PFNGLVERTEXATTRIBIPOINTERPROC VertexAttribIPointer;
    PFNGLGENFRAMEBUFFERSPROC GenFramebuffers;
    PFNGLBINDFRAMEBUFFERPROC BindFramebuffer;
    PFNGLFRAMEBUFFERTEXTURE2DPROC FramebufferTexture2D;
    PFNGLCHECKFRAMEBUFFERSTATUSPROC CheckFramebufferStatus;
    PFNGLDELETEFRAMEBUFFERSPROC DeleteFramebuffers;
    PFNGLCREATESHADERPROC CreateShader;
    PFNGLSHADERSOURCEPROC ShaderSource;
    PFNGLCOMPILESHADERPROC CompileShader;
    PFNGLGETSHADERIVPROC GetShaderiv;
    PFNGLGETSHADERINFOLOGPROC GetShaderInfoLog;
    PFNGLDELETESHADERPROC DeleteShader;
    PFNGLCREATEPROGRAMPROC CreateProgram;
    PFNGLATTACHSHADERPROC AttachShader;
    PFNGLLINKPROGRAMPROC LinkProgram;
    PFNGLGETPROGRAMIVPROC GetProgramiv;
    PFNGLGETPROGRAMINFOLOGPROC GetProgramInfoLog;
    PFNGLDELETEPROGRAMPROC DeleteProgram;
    PFNGLUSEPROGRAMPROC UseProgram;
} GlApi;

extern GlApi gl;

/* Returns 0 on the first missing entry point, printing its name. */
int GlLoadApi(void);

#endif
```

Loader (`gl_api.h` has the fields, `gl_renderer.c` owns the instance):

```c
GlApi gl;

int GlLoadApi(void)
{
    /* SDL_GL_GetProcAddress returns SDL_FunctionPointer (a function pointer); copying rather than
     * casting keeps the C type system and -Wcast-function-type quiet. Both are the same size. */
    SDL_FunctionPointer fp;
#define LOAD(name) do { \
    fp = SDL_GL_GetProcAddress("gl" #name); \
    if (!fp) { fprintf(stderr, "OpenGL: gl%s is missing\n", #name); return 0; } \
    memcpy(&gl.name, &fp, sizeof(fp)); \
} while (0)
    LOAD(Clear) LOAD(ClearColor) LOAD(ColorMask) LOAD(Enable) LOAD(Disable) LOAD(Viewport) LOAD(Scissor)
    LOAD(PixelStorei) LOAD(GenTextures) LOAD(DeleteTextures) LOAD(BindTexture) LOAD(TexParameteri)
    LOAD(TexStorage2D) LOAD(TexSubImage2D) LOAD(DrawArrays) LOAD(ReadPixels) LOAD(ReadBuffer)
    LOAD(Finish) LOAD(GetError) LOAD(GetString) LOAD(GetIntegerv) LOAD(ActiveTexture)
    LOAD(BlendColor) LOAD(BlendEquation) LOAD(BlendFuncSeparate)
    LOAD(GenBuffers) LOAD(BindBuffer) LOAD(BufferData) LOAD(BufferSubData) LOAD(DeleteBuffers)
    LOAD(BindBufferBase) LOAD(GenVertexArrays) LOAD(BindVertexArray) LOAD(DeleteVertexArrays)
    LOAD(EnableVertexAttribArray) LOAD(VertexAttribPointer) LOAD(VertexAttribIPointer)
    LOAD(GenFramebuffers) LOAD(BindFramebuffer) LOAD(FramebufferTexture2D)
    LOAD(CheckFramebufferStatus) LOAD(DeleteFramebuffers)
    LOAD(CreateShader) LOAD(ShaderSource) LOAD(CompileShader) LOAD(GetShaderiv)
    LOAD(GetShaderInfoLog) LOAD(DeleteShader) LOAD(CreateProgram) LOAD(AttachShader)
    LOAD(LinkProgram) LOAD(GetProgramiv) LOAD(GetProgramInfoLog) LOAD(DeleteProgram) LOAD(UseProgram)
#undef LOAD
    return 1;
}
```

`glGetString` is only for the log line; the rest are all used.

**Check the context version once**, before creating anything: `glGetString(GL_VERSION)` should report
4.5 (or at least 4.3); if a driver hands back something older, fail initialization so the fallback
chain runs.

### 5.3 State

```c
#define SURFACE_VRAM 0
#define SURFACE_FB0  1
#define SURFACE_FB1  2
#define SURFACE_COUNT 3
#define NATIVE_WIDTH  (VRAM_WIDTH + 2 * 640)
#define NATIVE_HEIGHT 480
#define GL_BATCH_VERTICES 65536
#define MAX_GL_VIEW 4

typedef struct GlVertex {
    float x, y;
    uint8_t r, g, b, a;
    float u, v;
    uint32_t texture[4];
} GlVertex;                       /* sizeof == 36 */

typedef struct GlPush {
    float rect[4];
    float extra[4];
    float params[4];
} GlPush;                         /* 48 bytes, std140-compatible */

typedef struct GlSurface {
    int x, y, w, h, margin;       /* console pixels, as in Vulkan */
    GLuint texture, fbo;
    int dirty;
    int dirtyX0, dirtyY0, dirtyX1, dirtyY1;
} GlSurface;

typedef struct GlState {
    SDL_Window *window;
    SDL_GLContext context;
    int scale, margin;
    int init;                     /* everything below is valid */

    GLuint vram;                  /* 1024x512 R16UI */
    GlSurface surfaces[SURFACE_COUNT];
    GLuint display24;             /* 1024x512 RGBA8, CPU-converted RGB24 */
    uint32_t *display24Pixels;    /* the CPU conversion scratch, 1024*512 RGBA */
    GLuint native;                /* NATIVE_WIDTH x NATIVE_HEIGHT RGBA8 */
    GLuint nativeFbo;
    GLuint shown;                 /* capture target, resized on demand */
    GLuint shownFbo;
    GLuint overlay;               /* 640x360 RGBA8 */
    const uint32_t *overlayPixels;
    int overlayDirty;

    GLuint ubo;
    GLuint vao, vbo;
    GLuint programs[5];           /* draw, paint, downsample, present, overlay */

    GlVertex batch[GL_BATCH_VERTICES];
    int batchCount;
    int pipe, pass;               /* cached blend/pipe state */
    int renderingSurface;         /* -1, or the surface whose FBO is bound */

    int downsample, crt, curvature;
    int vsync;
    int winW, winH;

    uint32_t *readback;           /* one-band scratch for SyncSurface, RGBA bytes */
    uint32_t readbackPixels;      /* its size in pixels */
    uint32_t *capture;            /* returned by the Capture functions */
} GlState;

static GlState G;
```

`sizeof(GlVertex)` must be 36: `8 + 4 + 8 + 16`. Add `_Static_assert(sizeof(GlVertex) == 36, ...)` if
the compiler allows (the port is C11).

---

## 6. Initialization

```c
/* The host has already called SDL_GL_LoadLibrary and created the window with SDL_WINDOW_OPENGL.
 * GlRendererInit owns the context from here: on failure it destroys the context, and on shutdown it
 * destroys the context and unloads the library. */
int GlRendererInit(SDL_Window *window, int scale, int margin)
{
    int i;
    memset(&G, 0, sizeof(G));
    G.window = window;
    G.scale = scale < 1 ? 1 : (scale > 8 ? 8 : scale);
    G.margin = margin;
    G.renderingSurface = -1;
    G.pipe = -1;
    G.pass = -1;

    G.context = SDL_GL_CreateContext(window);
    if (!G.context) return 0;
    if (!SDL_GL_MakeCurrent(window, G.context)) goto fail;
    if (!GlLoadApi()) goto fail;
    if (!CheckVersion()) goto fail;      /* glGetString(GL_VERSION) >= 4.3 */

    /* Fixed state: no depth, no culling, no dither, no sRGB, blending per pipe. */
    gl.Disable(GL_DEPTH_TEST);
    gl.Disable(GL_CULL_FACE);
    gl.Disable(GL_DITHER);
    gl.Disable(GL_FRAMEBUFFER_SRGB);
    gl.Disable(GL_SCISSOR_TEST);
    gl.Disable(GL_BLEND);
    gl.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
    gl.PixelStorei(GL_PACK_ALIGNMENT, 4);
    gl.PixelStorei(GL_UNPACK_ROW_LENGTH, 0);

    if (!CreatePrograms()) goto fail;
    if (!CreateVram()) goto fail;
    if (!CreateSurfaces()) goto fail;
    if (!CreateTargets()) goto fail;       /* display24, native, overlay */
    if (!CreateBuffers()) goto fail;       /* ubo, vao, vbo */
    G.readback = NULL;
    G.readbackPixels = 0;
    G.display24Pixels = malloc((size_t)VRAM_WIDTH * VRAM_HEIGHT * 4);
    if (!G.display24Pixels) goto fail;

    ClearSurfaces();
    UploadVram(0, 0, VRAM_WIDTH, VRAM_HEIGHT);
    G.init = 1;
    GpuSetRenderer(&sRenderer);
    return 1;

fail:
    DestroyAll();
    SDL_GL_MakeCurrent(window, NULL);
    SDL_GL_DestroyContext(G.context);
    G.context = NULL;
    return 0;
}
```

`DestroyAll` frees `G.display24Pixels` too; `GlRendererShutdown` is the only place that calls
`SDL_GL_UnloadLibrary`.

The window must have been created with `SDL_WINDOW_OPENGL` (see §11), and `SDL_GL_LoadLibrary(NULL)`
must be called before `SDL_CreateWindow`, so SDL can create the drawable. Do not call
`SDL_GL_SetAttribute` here; attributes are set before window creation.

### 6.1 Textures and framebuffers

```c
static GLuint MakeTexture(GLenum internal, int w, int h, GLenum format, GLenum type,
                          GLenum filter, const void *pixels)
{
    GLuint t;
    gl.GenTextures(1, &t);
    gl.BindTexture(GL_TEXTURE_2D, t);
    gl.TexStorage2D(GL_TEXTURE_2D, 1, internal, w, h);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    if (pixels) gl.TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, format, type, pixels);
    return t;
}

static int MakeTarget(GLuint texture, int w, int h, GLuint *fbo)
{
    gl.GenFramebuffers(1, fbo);
    gl.BindFramebuffer(GL_FRAMEBUFFER, *fbo);
    gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    if (gl.CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) return 0;
    return 1;
}
```

- `vram`: `GL_R16UI`, 1024x512, `GL_NEAREST`, no FBO.
- `display24`: `GL_RGBA8`, 1024x512, `GL_LINEAR` (Vulkan samples source images, binding 1, through
  `V.linear`).
- surfaces: `GL_RGBA8`, `SurfaceWidth*scale x h*scale`, `GL_LINEAR`, each with an FBO.
- `native`, `shown`: `GL_RGBA8`, `GL_LINEAR`.
- `overlay`: `GL_RGBA8`, 640x360, `GL_NEAREST`.

`GL_UNPACK_ROW_LENGTH` must be 0 for the RGBA uploads and 1024 for VRAM uploads; reset it after.

### 6.2 Vertex buffer and attributes

```c
gl.GenVertexArrays(1, &G.vao);
gl.BindVertexArray(G.vao);
gl.GenBuffers(1, &G.vbo);
gl.BindBuffer(GL_ARRAY_BUFFER, G.vbo);
gl.BufferData(GL_ARRAY_BUFFER, sizeof(G.batch), NULL, GL_STREAM_DRAW);

gl.EnableVertexAttribArray(0);
gl.VertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(GlVertex), (void *)offsetof(GlVertex, x));
gl.EnableVertexAttribArray(1);
gl.VertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(GlVertex), (void *)offsetof(GlVertex, r));
gl.EnableVertexAttribArray(2);
gl.VertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(GlVertex), (void *)offsetof(GlVertex, u));
gl.EnableVertexAttribArray(3);
gl.VertexAttribIPointer(3, 4, GL_UNSIGNED_INT, sizeof(GlVertex), (void *)offsetof(GlVertex, texture));

gl.GenBuffers(1, &G.ubo);
gl.BindBuffer(GL_UNIFORM_BUFFER, G.ubo);
gl.BufferData(GL_UNIFORM_BUFFER, sizeof(GlPush), NULL, GL_DYNAMIC_DRAW);
gl.BindBufferBase(GL_UNIFORM_BUFFER, 0, G.ubo);
```

Attribute 3 **must** use `VertexAttribIPointer`: the shader declares `uvec4`, and the float variant
would convert the bit fields.

---

## 7. Video memory, surfaces and drawing

### 7.0 The small pieces everything else uses

`PIPE_*` and `DISPLAY_*` are `enum`s private to `vk_renderer.c` (`vk_renderer.c:87-92`). Repeat them
verbatim in `gl_renderer.c`; do not move them to a shared header (that would edit the Vulkan backend).

```c
enum { PIPE_OPAQUE, PIPE_SEMI0, PIPE_SEMI1, PIPE_SEMI2, PIPE_SEMI3, PIPE_PAINT, PIPE_DOWNSAMPLE,
       PIPE_PRESENT, PIPE_SHOWN, PIPE_OVERLAY, PIPE_COUNT };
enum { DISPLAY_BILINEAR, DISPLAY_SMOOTH, DISPLAY_SHARP, DISPLAY_SCANLINES, DISPLAY_APERTURE,
       DISPLAY_MASK };
enum { PROG_DRAW, PROG_PAINT, PROG_DOWNSAMPLE, PROG_PRESENT, PROG_OVERLAY, PROG_COUNT };

static int SurfaceLeft(const GlSurface *s)  { return s->x - s->margin; }
static int SurfaceWidth(const GlSurface *s) { return s->w + 2 * s->margin; }

static int Intersects(int ax0, int ay0, int ax1, int ay1, int bx0, int by0, int bx1, int by1)
{
    return ax0 < bx1 && bx0 < ax1 && ay0 < by1 && by0 < ay1;
}
```

`BeginRendering` is the GL shape of `vk_renderer.c:360-392`: no render pass, but the same cache, the
same viewport and the same "start a fresh pipe" reset.

```c
static void BeginRendering(int index)
{
    GlSurface *s = &G.surfaces[index];
    if (G.renderingSurface == index) return;
    FlushBatch();
    gl.BindFramebuffer(GL_FRAMEBUFFER, s->fbo);
    gl.Viewport(0, 0, SurfaceWidth(s) * G.scale, s->h * G.scale);
    gl.Disable(GL_SCISSOR_TEST);
    gl.UseProgram(G.programs[PROG_DRAW]);
    gl.BindVertexArray(G.vao);
    /* the surface's textures: binding 0 is g_vram, binding 1 this surface (or a picture) */
    gl.ActiveTexture(GL_TEXTURE0);
    gl.BindTexture(GL_TEXTURE_2D, G.vram);
    gl.ActiveTexture(GL_TEXTURE1);
    gl.BindTexture(GL_TEXTURE_2D, s->texture);
    gl.ActiveTexture(GL_TEXTURE0);
    G.renderingSurface = index;
    G.pipe = -1;
}

static void EndRendering(void) { FlushBatch(); G.renderingSurface = -1; }
```

`FlushBatch` draws the pending vertices if there are any, then clears the count. It is idempotent.

`SyncRect` and `SurfaceFor` are ports of `vk_renderer.c:451-460` and `vk_renderer.c:600-637`; keep the
logic identical, including the `s->dirty`/`Intersects` test and the "clip rectangle wholly inside a
display buffer" test.

`DisplaySource` in Vulkan returns an `Image *`. In GL it returns the texture name instead; define a
local result struct so the three callers (`Present`, `Capture`, `CaptureShown`) stay readable:

```c
typedef struct GlSource {
    GLuint texture;
    float uv[4];
    int pixelW, pixelH, offX, offY;
    float widthRatio;
    int surface;              /* -1 for display24 (no FBO of its own) */
} GlSource;
```

### 7.1 `UploadVram`

```c
static void UploadVram(int x, int y, int w, int h)
{
    if (x < 0) w += x, x = 0;
    if (y < 0) h += y, y = 0;
    if (x + w > VRAM_WIDTH)  w = VRAM_WIDTH - x;
    if (y + h > VRAM_HEIGHT) h = VRAM_HEIGHT - y;
    if (w <= 0 || h <= 0) return;

    gl.BindTexture(GL_TEXTURE_2D, G.vram);
    gl.PixelStorei(GL_UNPACK_ROW_LENGTH, VRAM_WIDTH);
    gl.PixelStorei(GL_UNPACK_ALIGNMENT, 2);          /* odd x offsets are 2-byte aligned */
    gl.TexSubImage2D(GL_TEXTURE_2D, 0, x, y, w, h, GL_RED_INTEGER, GL_UNSIGNED_SHORT, &g_vram[y][x]);
    gl.PixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
}
```

`g_vram` is `uint16_t[512][1024]`, contiguous; row length 1024 and the `&g_vram[y][x]` pointer copy
each row exactly once. No intermediate buffer.

### 7.2 `SyncSurface` / `SyncRect`

Mirror `vk_renderer.c:413-460`:

```c
static void SyncSurface(int index)
{
    GlSurface *s = &G.surfaces[index];
    int x0 = s->dirtyX0 > s->x ? s->dirtyX0 : s->x;
    int y0 = s->dirtyY0;
    int x1 = s->dirtyX1 < s->x + s->w ? s->dirtyX1 : s->x + s->w;
    int y1 = s->dirtyY1;
    int scale = G.scale, w = x1 - x0, h = y1 - y0, i, j;

    if (!s->dirty || w <= 0 || h <= 0) { s->dirty = 0; return; }
    FlushBatch();

    gl.BindFramebuffer(GL_FRAMEBUFFER, s->fbo);
    G.renderingSurface = -1;         /* nothing is being drawn: force BeginRendering to redo its state */
    gl.ReadBuffer(GL_COLOR_ATTACHMENT0);
    gl.PixelStorei(GL_PACK_ALIGNMENT, 4);
    gl.ReadPixels((x0 - SurfaceLeft(s)) * scale, (y0 - s->y) * scale,
                  w * scale, h * scale, GL_RGBA, GL_UNSIGNED_BYTE, G.readback);

    for (j = 0; j < h; j++) {
        for (i = 0; i < w; i++) {
            uint32_t p = G.readback[(j * scale + scale / 2) * (w * scale) + i * scale + scale / 2];
            uint16_t c = (uint16_t)(((p >> 3) & 31) | ((p >> 11) & 31) << 5 | ((p >> 19) & 31) << 10);
            g_vram[(y0 + j) & 511][(x0 + i) & 1023] = c;
        }
    }
    s->dirty = 0;
    UploadVram(x0, y0, w, h);
}
```

`GL_RGBA`/`GL_UNSIGNED_BYTE` on little-endian fills the `uint32_t` as `A<<24 | B<<16 | G<<8 | R`
(R in the low byte), which is exactly what the Vulkan code expects from its RGBA8 copy. Keep the same
shift expression.

**Memory:** do not allocate the whole Vulkan readback size
(`(VRAM_WIDTH + 2*margin) * scale * VRAM_HEIGHT * scale * 4`, which is 233 MB at scale 8 with a 32:9
margin). The port is 32-bit and the console RAM already occupies the upper address space. Read the
dirty box in bands instead, with one scratch buffer of at most a few MB:

```c
enum { BAND_ROWS = 64 };
int bandPixels = w * scale * BAND_ROWS * scale;          /* at most 8192*512 = 4.2M px */
G.readback = realloc(G.readback, bandPixels * 4);        /* once, on first use */

for (j0 = 0; j0 < h; j0 += BAND_ROWS) {
    int rows = h - j0 < BAND_ROWS ? h - j0 : BAND_ROWS;
    gl.ReadPixels((x0 - SurfaceLeft(s)) * scale, (y0 + j0 - s->y) * scale,
                  w * scale, rows * scale, GL_RGBA, GL_UNSIGNED_BYTE, G.readback);
    for (j = 0; j < rows; j++)
        for (i = 0; i < w; i++) { /* sample centre of block j0+j, i */ }
}
```

At scale 8 and `w = 1024` that is 8192 x 512 x 4 = 16 MB per band, still well under a full-surface
buffer. A single full-box buffer is acceptable if memory allows, but the banded version is the safer
default for this 32-bit port.

### 7.3 `PaintSurfaces`

For each surface, intersect the rectangle; if non-empty, flush the batch, bind the surface FBO, set
the viewport to the texture size, enable scissor to the same box as Vulkan (`PaintSurfaces` uses the
same formula), use the paint program with `push.rect = {-1,-1,1,1}`,
`push.extra = {SurfaceLeft(s), s->y, G.scale, 0}`, and draw a 4-vertex strip. Then apply the same
"replaced the whole dirty box" test.

### 7.4 `HwFill`

Port `vk_renderer.c:546-583` exactly, including the margin widening and the dirty-box test:

```c
static void HwFill(int x, int y, int w, int h, uint32_t rgb)
{
    int i;
    UploadVram(x, y, w, h);
    for (i = 0; i < SURFACE_COUNT; i++) {
        GlSurface *s = &G.surfaces[i];
        int x0 = x > s->x ? x : s->x, y0 = y > s->y ? y : s->y;
        int x1 = x + w < s->x + s->w ? x + w : s->x + s->w;
        int y1 = y + h < s->y + s->h ? y + h : s->y + s->h;
        if (x0 >= x1 || y0 >= y1) continue;
        if (s->margin && x0 == s->x && x1 == s->x + s->w) {
            x0 = SurfaceLeft(s);                  /* the whole width: the margins too */
            x1 = s->x + s->w + s->margin;
        }
        BeginRendering(i);
        FlushBatch();
        gl.Enable(GL_SCISSOR_TEST);
        gl.Scissor((x0 - SurfaceLeft(s)) * G.scale, (y0 - s->y) * G.scale,
                   (x1 - x0) * G.scale, (y1 - y0) * G.scale);
        gl.ClearColor(((rgb >> 3) & 31) / 31.0f, ((rgb >> 11) & 31) / 31.0f,
                      ((rgb >> 19) & 31) / 31.0f, 1.0f);
        gl.Clear(GL_COLOR_BUFFER_BIT);
        gl.Disable(GL_SCISSOR_TEST);
        if (s->dirty && x0 <= s->dirtyX0 && y0 <= s->dirtyY0 && x1 >= s->dirtyX1 && y1 >= s->dirtyY1) {
            s->dirty = 0;
        }
    }
}
```

`glClear` respects the scissor and the colour mask; leave the mask all-on. `ClearColor`'s alpha must be
1, as Vulkan's `clearValue` is.

### 7.5 `HwTriangle`

Port `vk_renderer.c:637-729` line for line; only the `Draw` call and the vertex colours change. The
order matters:

1. `index = SurfaceFor(st)` (`vk_renderer.c:590-600`): a display buffer only if
   `clipX1 >= s->x && clipY1 >= s->y && clipX2 < s->x + s->w && clipY2 < s->y + s->h`, else VRAM.
2. If textured, `SyncRect` the texture page (`pageWidths = {64,128,256}`, height 256) and, when
   `texDepth < 2`, the CLUT row (16 or 256 wide, 1 high) — these are read back *before* the primitive
   is drawn, because `draw.frag` samples them from the VRAM mirror.
3. Clip:
   `x0 = max(clipX1, s->x)`, `y0 = max(clipY1, s->y)`, `x1 = min(clipX2+1, s->x+s->w)`,
   `y1 = min(clipY2+1, s->y+s->h)`; return if empty.
4. Full-width margin stretch: if `s->margin` and the box spans the buffer's width, widen `x0`/`x1` to
   `SurfaceLeft(s)`/`s->x+s->w+s->margin`.
5. Scissor from the (possibly widened) box, exactly as in §3.
6. Texture words:
   `t[0] = texX | texY<<16`, `t[1] = clutX | clutY<<16`,
   `t[2] = texDepth | (textured | raw<<1 | semi<<2)<<8`,
   `t[3] = twMaskX | twMaskY<<8 | twOffX<<16 | twOffY<<24`.
7. Full-screen-fill stretch for untextured primitives: if the triangle's `x` range is exactly
   `s->x .. s->x+s->w` (or `-1`), move those vertices to the margins.
8. Copy `x, y, r, g, b, u, v` and set `a = 255`.
9. `if (!st->semi) Draw(index, PIPE_OPAQUE, 2, ...)`; else
   `if (st->textured) Draw(index, PIPE_OPAQUE, 0, ...)` (its opaque texels), then
   `Draw(index, PIPE_SEMI0 + st->semiMode, 1, ...)`.
10. Dirty box: clamp `x0/x1` back to the buffer's part (`x0 = max(x0, s->x)`,
    `x1 = min(x1, s->x+s->w)`), return if empty, then expand `s->dirtyX0..dirtyY1` (this union, not a
    replacement, is what `SyncSurface` relies on).

### 7.6 Binding targets (do not let the cache go stale)

`BeginRendering` skips work when `G.renderingSurface` already equals the requested index, so every
place that binds an FBO must update the cache. Use one helper:

```c
static void BindTarget(GLuint fbo, int surfaceIndex)
{
    gl.BindFramebuffer(GL_FRAMEBUFFER, fbo);
    G.renderingSurface = surfaceIndex;   /* -1 for native, shown and the window */
}
```

Call it from `PaintSurfaces`, `HwFill`, `BeginRendering`, `PrepareDisplay` (native, `-1`),
`CaptureShown` (shown, `-1`), `Capture` (the surface's FBO, `-1`), and `Present` (window, `-1`). A
stale cache draws the next primitive into the previous target, which looks like a random corrupt
frame and is hard to trace.

### 7.7 `Draw` / batching / blend state

```c
static void SetPipe(int pipe)
{
    static const float constant[PIPE_COUNT] = {0, 0.5f, 0, 0, 0.25f}; /* indexed by pipe, as in Vulkan */
    if (G.pipe == pipe) return;
    FlushBatch();
    G.pipe = pipe;
    if (pipe == PIPE_OPAQUE || pipe == PIPE_PAINT || pipe == PIPE_DOWNSAMPLE ||
        pipe == PIPE_PRESENT || pipe == PIPE_SHOWN) {
        gl.Disable(GL_BLEND);
        return;
    }
    gl.Enable(GL_BLEND);
    gl.BlendColor(constant[pipe], constant[pipe], constant[pipe], constant[pipe]);
    switch (pipe) {
    case PIPE_SEMI0: /* B/2 + F/2 */
        gl.BlendEquation(GL_FUNC_ADD);
        gl.BlendFuncSeparate(GL_CONSTANT_COLOR, GL_CONSTANT_COLOR, GL_ONE, GL_ZERO);
        break;
    case PIPE_SEMI1: /* B + F */
        gl.BlendEquation(GL_FUNC_ADD);
        gl.BlendFuncSeparate(GL_ONE, GL_ONE, GL_ONE, GL_ZERO);
        break;
    case PIPE_SEMI2: /* B - F */
        gl.BlendEquation(GL_FUNC_REVERSE_SUBTRACT);
        gl.BlendFuncSeparate(GL_ONE, GL_ONE, GL_ONE, GL_ZERO);
        break;
    case PIPE_SEMI3: /* B + F/4 */
        gl.BlendEquation(GL_FUNC_ADD);
        gl.BlendFuncSeparate(GL_CONSTANT_COLOR, GL_ONE, GL_ONE, GL_ZERO);
        break;
    case PIPE_OVERLAY:
        gl.BlendEquation(GL_FUNC_ADD);
        gl.BlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ZERO);
        break;
    }
}
```

`Draw`:

- Append the three vertices (convert `uint8_t` colour to bytes, `a = 255`).
- If this is the first triangle of a batch, or the pipe/pass/scissor changed, flush and update the
  UBO:
  `rect = {SurfaceLeft(s), s->y, SurfaceWidth(s), s->h}`, `extra = {pass,0,0,0}`.
- Scissor in surface-local coordinates as in §3.
- When `batchCount` would overflow, flush first.
- On flush: `gl.BufferSubData(GL_ARRAY_BUFFER, 0, count*36, G.batch); gl.DrawArrays(GL_TRIANGLES, 0, count);`

`Push` for quads writes `rect`, `extra`, `params`; upload 48 bytes with `gl.BufferSubData` before the
draw. Do not forget to reset `G.pipe = -1` whenever a different program or target is bound, because
the cached blend state is per draw sequence (same role as Vulkan's `V.boundPipe = -1`).

**The batching invariant:** `G.batchCount > 0` implies `PROG_DRAW` is the program currently bound.
Vulkan buffers its draw calls, so a pipeline switch later in the command stream does not affect the
earlier draws; GL state does not work that way. Therefore *every* path that binds another program
(`PrepareDisplay`, `DrawPicture`, `PaintSurfaces`), binds another FBO (`BeginRendering`, `SyncSurface`,
capture) or reads pixels must call `FlushBatch()` first, while `PROG_DRAW` is still current. Keep that
invariant and the batch can never be replayed with the wrong program.

---

## 8. The shown picture

### 8.1 `DisplaySource`

Port `vk_renderer.c:1249-1318`, returning a `GlSource` instead of a descriptor set:

```c
static void DisplaySource(GlSource *out)
{
    const GpuDisplay *d = &g_gpuDisplay;
    int w = d->width > 0 ? d->width : 640, h = d->height > 0 ? d->height : 240;
    int i;

    if (w > VRAM_WIDTH) w = VRAM_WIDTH;
    if (h > VRAM_HEIGHT) h = VRAM_HEIGHT;
    if (d->rgb24) {
        uint32_t *dst = G.display24Pixels;      /* 1024*512*4, allocated once */
        int x, y;
        SyncRect(d->x, d->y, (w * 3 + 1) / 2, h);
        for (y = 0; y < h; y++) {
            const uint8_t *row = (const uint8_t *)g_vram[(d->y + y) & 511];
            for (x = 0; x < w; x++) {
                int b = (d->x * 2 + x * 3) & 2047;
                dst[y * w + x] = row[b] | (uint32_t)row[(b + 1) & 2047] << 8 |
                                 (uint32_t)row[(b + 2) & 2047] << 16 | 0xFF000000u;
            }
        }
        gl.BindTexture(GL_TEXTURE_2D, G.display24);
        gl.PixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        gl.PixelStorei(GL_UNPACK_ALIGNMENT, 4);
        gl.TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h > 480 ? 480 : h, GL_RGBA, GL_UNSIGNED_BYTE, dst);
        out->texture = G.display24;
        out->uv[0] = out->uv[1] = 0;
        out->uv[2] = (float)w / VRAM_WIDTH;
        out->uv[3] = (float)h / VRAM_HEIGHT;
        out->pixelW = w, out->pixelH = h, out->offX = out->offY = 0;
        out->widthRatio = 1.0f;
        out->surface = -1;
        return;
    }
    for (i = SURFACE_FB0; i <= SURFACE_FB1; i++) {
        GlSurface *s = &G.surfaces[i];
        if (d->x == s->x && d->y == s->y && w == s->w && h == s->h) break;
    }
    if (i > SURFACE_FB1) i = SURFACE_VRAM;
    {
        GlSurface *s = &G.surfaces[i];
        int left = d->x - s->margin, width = w + 2 * s->margin;
        out->uv[0] = (float)(left - SurfaceLeft(s)) / SurfaceWidth(s);
        out->uv[1] = (float)(d->y - s->y) / s->h;
        out->uv[2] = (float)(left - SurfaceLeft(s) + width) / SurfaceWidth(s);
        out->uv[3] = (float)(d->y - s->y + h) / s->h;
        out->texture = s->texture;
        out->pixelW = width * G.scale, out->pixelH = h * G.scale;
        out->offX = (left - SurfaceLeft(s)) * G.scale, out->offY = (d->y - s->y) * G.scale;
        out->widthRatio = (float)width / w;
        out->surface = i;
    }
}
```

Two Vulkan details to keep exactly: the upload height is clamped to 480 while `uv[3]` uses the full
`h`, and the RGB24 bytes are read from the *byte view* of the VRAM row (`(uint8_t *)g_vram[...]`,
`d->x * 2 + x * 3`), not from the 16-bit words.

The display24 upload uses `GL_UNPACK_ALIGNMENT = 4` (rows of `w*4` bytes are already aligned; the
store is tight, `GL_UNPACK_ROW_LENGTH = 0`), so it is independent of the VRAM upload's alignment.

### 8.2 `PrepareDisplay`

Port `vk_renderer.c:1322-1378`:

```c
static GLuint PrepareDisplay(const GlSource *src, float uv[4], float *widthRatio, int *mode)
{
    int scale, w, h;

    *mode = G.crt ? DISPLAY_SCANLINES + G.crt - 1 : G.downsample;
    if (*mode < DISPLAY_SHARP) {
        memcpy(uv, src->uv, sizeof(src->uv));
        *widthRatio = src->widthRatio;
        return src->texture;
    }
    scale = src->surface < 0 ? 1 : G.scale;
    w = src->pixelW / scale;
    h = src->pixelH / scale;
    if (w > NATIVE_WIDTH) w = NATIVE_WIDTH;
    if (h > NATIVE_HEIGHT) h = NATIVE_HEIGHT;
    FlushBatch();                      /* the draw batch must not be replayed with this program */
    BindTarget(G.nativeFbo, -1);
    gl.Viewport(0, 0, w, h);
    gl.Disable(GL_SCISSOR_TEST);
    gl.UseProgram(G.programs[PROG_DOWNSAMPLE]);
    gl.BindVertexArray(G.vao);
    gl.ActiveTexture(GL_TEXTURE1);
    gl.BindTexture(GL_TEXTURE_2D, src->texture);
    gl.ActiveTexture(GL_TEXTURE0);
    gl.BindTexture(GL_TEXTURE_2D, G.vram);
    G.pipe = -1;
    SetPipe(PIPE_DOWNSAMPLE);
    push.rect[0] = -1.0f; push.rect[1] = -1.0f; push.rect[2] = 1.0f; push.rect[3] = 1.0f;
    push.extra[0] = (float)src->offX;
    push.extra[1] = (float)src->offY;
    push.extra[2] = (float)scale;
    push.extra[3] = 0.0f;
    push.params[0] = (float)*mode;
    push.params[1] = (float)G.curvature;
    push.params[2] = (float)w;
    push.params[3] = (float)h;
    gl.BindBuffer(GL_UNIFORM_BUFFER, G.ubo);
    gl.BufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(push), &push);
    gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    uv[0] = uv[1] = 0;
    uv[2] = (float)w / NATIVE_WIDTH;
    uv[3] = (float)h / NATIVE_HEIGHT;
    *widthRatio = 1.0f;
    return G.native;
}
```

**No y flip** (FBO pass). `downsample.frag` indexes `gl_FragCoord`, covered by §3.

If `w` or `h` is 0 (a hidden window with no display), return the source unchanged; do not create a
0-sized viewport.

### 8.3 `DrawPicture`

```c
static void DrawPicture(int program, int pipe, GLuint source, const float uv[4], int mode, float aspect,
                        int width, int height, int flipY)
{
    GlPush push;
    float w = (float)width, h = w / aspect;
    int vx = 0, vy = 0;

    FlushBatch();          /* the previous program's triangles must be drawn before the program changes */
    if (h > height) { h = (float)height; w = h * aspect; }
    vx = (int)((width - w) / 2);
    vy = (int)((height - h) / 2);
    gl.Viewport(vx, vy, (int)w, (int)h);
    gl.Disable(GL_SCISSOR_TEST);
    gl.UseProgram(G.programs[program]);
    gl.BindVertexArray(G.vao);        /* core profile needs a VAO even for attribute-less draws */
    gl.ActiveTexture(GL_TEXTURE1);
    gl.BindTexture(GL_TEXTURE_2D, source);
    gl.ActiveTexture(GL_TEXTURE0);
    gl.BindTexture(GL_TEXTURE_2D, G.vram);
    G.pipe = -1;
    SetPipe(pipe);         /* PIPE_PRESENT, PIPE_SHOWN or PIPE_OVERLAY */
    push.rect[0] = -1.0f;
    push.rect[1] = flipY ? 1.0f : -1.0f;
    push.rect[2] = 1.0f;
    push.rect[3] = flipY ? -1.0f : 1.0f;
    memcpy(push.extra, uv, sizeof(push.extra));
    push.params[0] = (float)mode;
    push.params[1] = (float)G.curvature;
    push.params[2] = w;
    push.params[3] = h;
    gl.BindBuffer(GL_UNIFORM_BUFFER, G.ubo);
    gl.BufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(push), &push);
    gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}
```

Viewport `vy` is symmetric for letterboxing, so no top/bottom conversion is needed. For overlay the
program's `extra` is `{0,0,1,1}` and `mode` is irrelevant. Note the `FlushBatch()` at the top: the
pending batch belongs to `PROG_DRAW`, and after `glUseProgram` it would be drawn with the quad program
(and its 36-byte vertices read as garbage). The same rule applies in `PrepareDisplay` before it binds
`nativeFbo` and `PROG_DOWNSAMPLE`.

`DrawPicture16x9` is the overlay's version, matching what Vulkan does at `vk_renderer.c:1570-1594`:

```c
static void DrawPicture16x9(int program, int pipe, GLuint source, int width, int height, int flipY)
{
    static const float uv[4] = {0, 0, 1, 1};
    DrawPicture(program, pipe, source, uv, 0, (float)OVERLAY_WIDTH / OVERLAY_HEIGHT, width, height, flipY);
}
```

(`OVERLAY_WIDTH`/`OVERLAY_HEIGHT` come from `overlay.h`; the 16:9 aspect inside `DrawPicture` computes
the same fitted `w`/`h`/`vx`/`vy` as Vulkan's inline block.)

### 8.4 `GlRendererPresent`

```c
void GlRendererPresent(float aspect)
{
    float widthRatio;
    float uv[4];
    int mode, winW, winH;
    GLuint source;

    if (SDL_GetWindowFlags(G.window) & SDL_WINDOW_HIDDEN) { gl.Finish(); return; }
    SDL_GetWindowSizeInPixels(G.window, &winW, &winH);
    if (winW <= 0 || winH <= 0) { gl.Finish(); return; }
    source = PrepareDisplay(uv, &widthRatio, &mode);
    aspect *= widthRatio;

    gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    G.renderingSurface = -1;
    gl.Viewport(0, 0, winW, winH);
    gl.Disable(GL_SCISSOR_TEST);
    gl.ClearColor(0, 0, 0, 1);
    gl.Clear(GL_COLOR_BUFFER_BIT);
    if (g_gpuDisplay.enabled) {
        DrawPicture(PROG_PRESENT, PIPE_PRESENT, source, uv, mode, aspect, winW, winH, 1 /* flip */);
    }
    if (G.overlayPixels) {
        UploadOverlay();
        DrawPicture16x9(PROG_OVERLAY, G.overlay, winW, winH, 1 /* flip */);
    }
    SDL_GL_SwapWindow(G.window);
}
```

`DrawPicture16x9` fits 640x360 into the window (same maths as Vulkan `Present`), uses
`push.extra = {0,0,1,1}`, and the overlay's alpha blend.

### 8.5 Captures

```c
const uint32_t *GlRendererCaptureShown(float aspect, int width, int height)
{
    /* resize shownFbo/shown to width x height if needed; clear it; PrepareDisplay; draw with flip=0;
       bind shownFbo; G.capture = realloc(G.capture, width*height*4);
       glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, G.capture);
       convert each uint32_t in place with the same expression Vulkan uses; return G.capture. */
}

const uint32_t *GlRendererCapture(int *width, int *height)
{
    /* DisplaySource; clamp pixelW/pixelH to the source image (as Vulkan does);
       bind the surface FBO; G.capture = realloc(G.capture, pixelW*pixelH*4);
       glReadPixels(offX, offY, pixelW, pixelH, GL_RGBA, GL_UNSIGNED_BYTE, G.capture);
       convert in place; *width = pixelW; *height = pixelH; return G.capture. */
}
```

`GlRendererCaptureShown` renders into an FBO, so **flip=0**; reading row 0 upward yields the picture
top-down, matching `SaveShot`.

`GlRendererCapture` reads the surface FBO at `offY` (top-down), also matching Vulkan.

Conversion (both):

```c
capture[i] = (p & 0xFF) << 16 | (p & 0xFF00) | ((p >> 16) & 0xFF);
```

---

## 9. Live settings and lifecycle

### 9.1 `GlRendererSetScale`

Port `VkRendererSetScale`:

1. Clamp 1..8; return if unchanged or not initialized.
2. `SyncSurface` all three (brings drawn pixels back to `g_vram`).
3. `glFinish()`.
4. `G.scale = scale`.
5. Delete and recreate the three surface textures/FBOs at the new size; the readback scratch is
   reallocated on the next `SyncSurface` (or kept, if large enough).
6. Clear all surfaces to black.
7. `UploadVram(0,0,VRAM_WIDTH,VRAM_HEIGHT)`.
8. `PaintSurfaces(0,0,VRAM_WIDTH,VRAM_HEIGHT)` (paints the whole VRAM into every surface).

The order matters: `G.scale` changes only after the sync, so the readback uses the old size.

### 9.2 `GlRendererSetDisplay`

Store clamped values exactly like Vulkan:

```c
G.downsample = downsample < 0 ? 0 : (downsample > DISPLAY_SHARP ? DISPLAY_SHARP : downsample);
G.crt = crt < 0 ? 0 : (crt > DISPLAY_MASK - DISPLAY_SCANLINES + 1 ? DISPLAY_MASK - DISPLAY_SCANLINES + 1 : crt);
G.curvature = curvature ? 1 : 0;
```

### 9.3 `GlRendererSetVsync`

```c
void GlRendererSetVsync(int on)
{
    if (!G.context) return;
    SDL_GL_SetSwapInterval(on ? 1 : 0);
    G.vsync = !!on;
}
```

Call it after `SDL_GL_MakeCurrent`. No context recreation, unlike Vulkan's swapchain.

### 9.4 `GlRendererSetOverlay`

Store the pointer and dirty flag; upload lazily in `Present`:

```c
void GlRendererSetOverlay(const uint32_t *rgba, int changed)
{
    G.overlayPixels = rgba;
    if (changed) G.overlayDirty = 1;
}
```

`UploadOverlay`: if dirty, `gl.BindTexture(overlay)`, `GL_UNPACK_ROW_LENGTH 0`,
`gl.TexSubImage2D(..., OVERLAY_WIDTH, OVERLAY_HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, rgba)`.

`overlay.c` pixels are `SDL_PIXELFORMAT_ABGR8888`, which in memory is R,G,B,A on little-endian, so
`GL_RGBA8`/`GL_RGBA`/`GL_UNSIGNED_BYTE` matches without a swizzle.

### 9.5 Shutdown

```c
void GlRendererShutdown(void)
{
    if (!G.context) return;
    DestroyAll();                     /* textures, FBOs, buffers, VAO, programs */
    SDL_GL_MakeCurrent(G.window, NULL);
    SDL_GL_DestroyContext(G.context);
    G.context = NULL;
    SDL_GL_UnloadLibrary();
    free(G.readback); G.readback = NULL;
    free(G.capture);  G.capture = NULL;
    free(G.display24Pixels); G.display24Pixels = NULL;
}
```

`DestroyAll` must tolerate a partially initialized state (init failure path).

---

## 10. Shaders and the build

### 10.1 The four substitutions

`shaders/*.glsl` stay the single source. For GL, each file is transformed deterministically:

1. `#version 450` → `#version 450 core`
2. `layout(push_constant) uniform Push {` → `layout(std140, binding = 0) uniform Push {`
3. `layout(set = 0, binding = N)` → `layout(binding = N)`
4. `gl_VertexIndex` → `gl_VertexID`

Nothing else changes. `layout(location = ...)` on attributes and varyings is core in 4.1+; `flat
uvec4` and `usampler2D` are fine.

**std140 note:** every `Push` member is a `vec4`, so offsets are 0, 16, 32 and the block is 48 bytes,
identical to the C `GlPush`. Do not add a `vec2`/`float` member without re-checking offsets.

#### The blocks must already be identical

Vulkan tolerates push-constant blocks that declare different members in different stages. **OpenGL
does not**: a uniform block declared in more than one stage of a program must be declared
*identically* (same member names, types, order and layout), or the program fails to link (GL 4.5
spec §4.3.9).

Today `draw.vert`/`draw.frag` declare `{area, extra}`, `quad.vert` declares `{rect, extra}`, and
`present.frag` declares `{rect, extra, params}`. That is a link error in GL. Before writing the GL
backend, canonicalise the shared sources (this changes no behaviour; the Vulkan push-constant range
is already `sizeof(Push)` = 48 bytes for every pipeline):

| file | change |
|---|---|
| `shaders/draw.vert` | `area` → `rect` (block and `main`), add `vec4 params;` |
| `shaders/draw.frag` | `area` → `rect`, add `vec4 params;` |
| `shaders/quad.vert` | add `vec4 params;` |
| `shaders/paint.frag` | add `vec4 params;` |
| `shaders/downsample.frag` | add `vec4 params;` |
| `shaders/overlay.frag` | add `vec4 params;` |
| `shaders/present.frag` | unchanged (already canonical) |

Canonical block, in every file:

```glsl
layout(push_constant) uniform Push {
    vec4 rect;   // the surface area / clip-space rectangle
    vec4 extra;  // the pass, the source region, the surface origin...
    vec4 params; // present.frag's display mode, curvature and size (ignored elsewhere)
};
```

Then the four substitutions above are the whole GL port, and the GL variants link. Rebuild the
Vulkan target after this edit and confirm the same pictures (SPIR-V only changes in unused members).


### 10.2 `tools/embed_gl_shader.py`

```python
#!/usr/bin/env python3
"""Turns a Vulkan GLSL shader into an OpenGL 4.5 core GLSL C string.

    embed_gl_shader.py in.glsl out.h symbol

The four substitutions are the whole port: the shaders use only features both APIs share.
"""
import re
import sys


def convert(text):
    text = text.replace("#version 450", "#version 450 core", 1)
    text = text.replace("layout(push_constant) uniform Push {", "layout(std140, binding = 0) uniform Push {")
    text = re.sub(r"layout\(set = 0, binding = (\d+)\)", r"layout(binding = \1)", text)
    text = text.replace("gl_VertexIndex", "gl_VertexID")
    return text


def c_string(text):
    out = []
    for line in text.splitlines(keepends=True):
        escaped = line.replace("\\", "\\\\").replace('"', '\\"')
        escaped = escaped.replace("\t", "\\t")
        out.append('"' + escaped.replace("\n", "\\n") + '"')
    return "\n".join(out)


def main():
    source, header, symbol = sys.argv[1], sys.argv[2], sys.argv[3]
    with open(source, encoding="utf-8") as f:
        text = convert(f.read())
    with open(header, "w", encoding="utf-8", newline="\n") as f:
        f.write("/* Generated from %s for the OpenGL renderer. */\n" % source.replace("\\", "/"))
        f.write("static const char %s[] =\n%s;\n" % (symbol, c_string(text)))


if __name__ == "__main__":
    main()
```

### 10.3 `CMakeLists.txt`

After the existing SPIR-V loop (around line 219), add:

```cmake
# OpenGL: the same shaders with the Vulkan-only declarations written the GL way, embedded as source.
set(GL_SHADER_HEADERS)
foreach(shader draw.vert draw.frag quad.vert paint.frag downsample.frag present.frag overlay.frag)
    string(REPLACE "." "_" shader_name ${shader})
    set(gl_header ${GENERATED_DIR}/shaders_gl/${shader_name}_gl.h)
    add_custom_command(OUTPUT ${gl_header}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${GENERATED_DIR}/shaders_gl
        COMMAND Python3::Interpreter -I ${CMAKE_CURRENT_SOURCE_DIR}/tools/embed_gl_shader.py
                ${CMAKE_CURRENT_SOURCE_DIR}/shaders/${shader} ${gl_header} glsl_${shader_name}
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/shaders/${shader}
                ${CMAKE_CURRENT_SOURCE_DIR}/tools/embed_gl_shader.py
        COMMENT "Embedding the ${shader} shader for OpenGL")
    list(APPEND GL_SHADER_HEADERS ${gl_header})
endforeach()
add_custom_target(gl_shaders DEPENDS ${GL_SHADER_HEADERS})
add_dependencies(dojo gl_shaders)
```

`GENERATED_DIR` is already on `target_include_directories(dojo ...)`, so `gl_renderer.c` includes:

```c
#include "shaders_gl/draw_vert_gl.h"
...
```

No new library, no glslang for GL, no extra DLL. `Python3::Interpreter` is already required.

**Do not** compile the GL variants with glslang: it validates Vulkan semantics (`--target-env`) and
will reject or mistranslate them.

### 10.4 Program creation

```c
static GLuint Program(const char *vs, const char *fs)
{
    GLuint v = Compile(GL_VERTEX_SHADER, vs), f = Compile(GL_FRAGMENT_SHADER, fs), p;
    if (!v || !f) return 0;
    p = gl.CreateProgram();
    gl.AttachShader(p, v);
    gl.AttachShader(p, f);
    gl.LinkProgram(p);
    gl.DeleteShader(v);
    gl.DeleteShader(f);
    return p;
}
```

On a compile/link error, print `glGetShaderInfoLog`/`glGetProgramInfoLog` through `fprintf(stderr,
...)` and return 0; `GlRendererInit` then falls back.

---

## 11. Host integration (`src/host.c`)

### 11.1 Backend selection before the window

`SDL_WINDOW_VULKAN` and `SDL_WINDOW_OPENGL` are mutually exclusive and must be passed at
`SDL_CreateWindow`. Replace the current "try Vulkan, else make an SDL renderer window" block
(`host.c:1103-1129`) with a `CreateRenderer` function:

```c
enum { HOST_SOFTWARE, HOST_VULKAN, HOST_OPENGL };
static int sBackend = HOST_SOFTWARE;

static int TryVulkan(int hidden)
{
    sWindow = SDL_CreateWindow("Dojo", 1600, 900,
                               SDL_WINDOW_RESIZABLE | SDL_WINDOW_VULKAN | (hidden ? SDL_WINDOW_HIDDEN : 0));
    if (!sWindow) return 0;
    if (!VkRendererInit(sWindow, g_settings.scale, g_pcScreenMargin)) {
        SDL_DestroyWindow(sWindow);
        sWindow = NULL;
        return 0;
    }
    sBackend = HOST_VULKAN;
    return 1;
}

static int TryOpenGL(int hidden)
{
    if (!SDL_GL_LoadLibrary(NULL)) return 0;      /* before the window: SDL3 needs it to make a drawable */
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 4);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 5);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 0);
    SDL_GL_SetAttribute(SDL_GL_MULTISAMPLEBUFFERS, 0);
    SDL_GL_SetAttribute(SDL_GL_FRAMEBUFFER_SRGB_CAPABLE, 0);
    sWindow = SDL_CreateWindow("Dojo", 1600, 900,
                               SDL_WINDOW_RESIZABLE | SDL_WINDOW_OPENGL | (hidden ? SDL_WINDOW_HIDDEN : 0));
    if (!sWindow) { SDL_GL_UnloadLibrary(); return 0; }
    if (!GlRendererInit(sWindow, g_settings.scale, g_pcScreenMargin)) {
        SDL_DestroyWindow(sWindow);
        sWindow = NULL;
        SDL_GL_UnloadLibrary();      /* GlRendererInit failed before it owned the library */
        return 0;
    }
    sBackend = HOST_OPENGL;
    return 1;
}

static void TrySoftware(void)
{
    SDL_Renderer *r;
    sWindow = SDL_CreateWindow("Dojo", 1280, 960,
                               SDL_WINDOW_RESIZABLE | (SDL_getenv("DOJO_HIDDEN") ? SDL_WINDOW_HIDDEN : 0));
    if (!sWindow) HostFatal("SDL_CreateWindow: %s", SDL_GetError());
    r = SDL_CreateRenderer(sWindow, NULL);
    if (!r) HostFatal("SDL_CreateRenderer: %s", SDL_GetError());
    SDL_SetRenderVSync(r, g_settings.vsync ? 1 : 0);
    sRenderer = r;
    sBackend = HOST_SOFTWARE;
}

/* The one place the window is created: the API flags are fixed at creation, so the choice is made
 * here. The host's old "try Vulkan, else SDL_Renderer" block becomes this call. */
static void CreateRenderer(void)
{
    int hidden = SDL_getenv("DOJO_HIDDEN") != NULL;

    switch (g_settings.renderer) {
    case SETTINGS_RENDERER_VULKAN:
        if (TryVulkan(hidden)) return;
        break;
    case SETTINGS_RENDERER_OPENGL:
        if (TryOpenGL(hidden)) return;
        break;
    case SETTINGS_RENDERER_SOFTWARE:
        break;
    default: /* AUTO: Vulkan, then OpenGL, then software */
        if (TryVulkan(hidden)) return;
        if (TryOpenGL(hidden)) return;
        break;
    }
    TrySoftware();
}
```

Candidate order:

| `renderer` / `DOJO_RENDERER` | Hidden, no env | Order |
|---|---|---|
| `auto` | no | Vulkan → OpenGL → software |
| `auto` | yes | software (existing test behaviour) |
| `vulkan` | either | Vulkan → software |
| `opengl` | either | OpenGL → software |
| `software` | either | software |

"Hidden, no explicit hardware request" keeps today's rule from `host.c:1097` (tests run on the CPU
unless they ask otherwise). Implement it after the env override:

```c
{
    const char *which = SDL_getenv("DOJO_RENDERER");
    int explicitHardware = which && (strcmp(which, "vulkan") == 0 || strcmp(which, "opengl") == 0 ||
                                     strcmp(which, "gl") == 0);
    if (SDL_getenv("DOJO_HIDDEN") && !explicitHardware) {
        g_settings.renderer = SETTINGS_RENDERER_SOFTWARE;
    }
}
```

If `DOJO_RENDERER=vulkan|opengl` is set, the hidden window is created with that API and drawn into,
never presented.

Just before `CreateRenderer`, remember what was actually asked for (after the env override and the
hidden rule), for the menu's "not available here" text:

```c
static int sStartedRenderer;
...
sStartedRenderer = g_settings.renderer;
CreateRenderer();
```

After a successful hardware init, apply the saved picture settings once:

```c
if (sBackend == HOST_VULKAN) VkRendererSetDisplay(g_settings.downsample, g_settings.crt, g_settings.crtCurvature);
if (sBackend == HOST_OPENGL) GlRendererSetDisplay(g_settings.downsample, g_settings.crt, g_settings.crtCurvature);
```

Then replace the existing `if (sVulkan && g_settings.vsync) VkRendererSetVsync(1);` with a backend
switch, so GL sets its swap interval even when v-sync is off:

```c
if (sBackend == HOST_VULKAN && g_settings.vsync) VkRendererSetVsync(1);
if (sBackend == HOST_OPENGL) GlRendererSetVsync(g_settings.vsync);
```

Then the existing fullscreen/vsync lines.

### 11.2 Environment parsing

Replace `g_settings.software = strcmp(which, "software") == 0;` with a shared parser:

```c
static int RendererFromName(const char *name)
{
    int i;
    for (i = 0; i < SETTINGS_RENDERER_COUNT; i++) {
        if (strcmp(name, SETTINGS_RENDERERS[i]) == 0) return i;
    }
    if (strcmp(name, "gl") == 0) return SETTINGS_RENDERER_OPENGL;
    return SETTINGS_RENDERER_AUTO;
}
```

Accept `vulkan`, `opengl`, `gl`, `software`, `auto`. Unknown → `auto` (today an unknown value means
Vulkan; `auto` is the safer replacement).

### 11.3 Present

At `host.c:434`, replace the `if (sVulkan)` block with:

```c
if (sBackend == HOST_VULKAN) {
    /* unchanged */
}
if (sBackend == HOST_OPENGL) {
    if (sShotEvery && sField % sShotEvery == 0) {
        int cw = 0, ch = 0;
        const uint32_t *pixels;
        if (SDL_getenv("DOJO_SHOT_SHOWN")) {
            cw = 1280; ch = 960;
            sscanf(SDL_getenv("DOJO_SHOT_SHOWN"), "%dx%d", &cw, &ch);
            pixels = GlRendererCaptureShown(4.0f / 3.0f, cw, ch);
        } else {
            pixels = GlRendererCapture(&cw, &ch);
        }
        if (pixels) SaveShot(pixels, cw, ch);
    }
    GlRendererSetOverlay(overlay, overlayChanged);
    GlRendererPresent(4.0f / 3.0f);
    return;
}
```

Keep the software path below unchanged.

### 11.4 Overlay context

`UpdateOverlayContext` (`host.c:910-922`) becomes:

```c
context.hardware = sBackend != HOST_SOFTWARE;
context.rendererRunning = sBackend == HOST_VULKAN ? SETTINGS_RENDERER_VULKAN
                        : sBackend == HOST_OPENGL ? SETTINGS_RENDERER_OPENGL
                        : SETTINGS_RENDERER_SOFTWARE;
context.rendererStarted = sStartedRenderer;   /* captured before CreateRenderer */
context.rendererFailed = sStartedRenderer != SETTINGS_RENDERER_SOFTWARE &&
                         sStartedRenderer != SETTINGS_RENDERER_AUTO &&
                         sBackend == HOST_SOFTWARE;
context.online = NetplayActive();
...
```

Remove `vulkan` and `runningSoftware` from `OverlayContext` and update every use (see §13).

### 11.5 `ApplySetting`

```c
case OVERLAY_CHANGE_SCALE:
    if (sBackend == HOST_VULKAN) VkRendererSetScale(g_settings.scale);
    else if (sBackend == HOST_OPENGL) GlRendererSetScale(g_settings.scale);
    break;
case OVERLAY_CHANGE_VSYNC:
    sDriverPaces = sSlowPresents = 0;
    if (sBackend == HOST_VULKAN) VkRendererSetVsync(g_settings.vsync);
    else if (sBackend == HOST_OPENGL) GlRendererSetVsync(g_settings.vsync);
    else SDL_SetRenderVSync(sRenderer, g_settings.vsync ? 1 : 0);
    break;
case OVERLAY_CHANGE_PICTURE:
    if (sBackend == HOST_VULKAN) VkRendererSetDisplay(...);
    else if (sBackend == HOST_OPENGL) GlRendererSetDisplay(...);
    break;
```

Fullscreen already uses `SDL_SetWindowFullscreen`; it works for all three backends. Aspect still
requires a restart (it changes the simulation's margins), as documented.

### 11.6 Shutdown

`host.c:1385`:

```c
if (sBackend == HOST_VULKAN) VkRendererShutdown();
else if (sBackend == HOST_OPENGL) GlRendererShutdown();
SDL_Quit();
```

GL context destruction must happen before `SDL_Quit`; do not leave the context current.

---

## 12. Settings (`src/settings.h`, `src/settings.c`)

Replace the `software` boolean with a four-valued renderer. Keep the legacy key readable for
migration; stop writing it.

### 12.1 Header

```c
typedef struct Settings {
    ...
    int renderer;   /* SETTINGS_RENDERER_AUTO, _VULKAN, _OPENGL or _SOFTWARE */
    ...
} Settings;

#define SETTINGS_RENDERER_COUNT    4
#define SETTINGS_RENDERER_AUTO     0
#define SETTINGS_RENDERER_VULKAN   1
#define SETTINGS_RENDERER_OPENGL   2
#define SETTINGS_RENDERER_SOFTWARE 3
extern const char *const SETTINGS_RENDERERS[SETTINGS_RENDERER_COUNT]; /* "auto","vulkan","opengl","software" */
```

Update the comments on `scale`, `downsample`, `crt` from "the Vulkan renderer's" to "the hardware
renderers'".

### 12.2 Defaults

Current initializer (`settings.c:14-15`) has `software` as the 4th field. Replace that `0` with
`SETTINGS_RENDERER_AUTO`:

```c
const char *const SETTINGS_RENDERERS[SETTINGS_RENDERER_COUNT] = {"auto", "vulkan", "opengl", "software"};

Settings g_settings = {0, 4, SETTINGS_ASPECT_AUTO, SETTINGS_RENDERER_AUTO, 0, 0, 100, ...};
```

Add to `sChoices`:

```c
{"renderer", &g_settings.renderer, SETTINGS_RENDERERS, SETTINGS_RENDERER_COUNT},
```

Remove `software` from `sKeys`. The renderer is stored by name, not as a number, so the file reads
`renderer = opengl`.

### 12.3 Migration in `SettingsLoad`

Because `sChoices` handling only matches known values, add a legacy pass. The two lines go inside the
`while (fgets(...))` loop, after `value` is trimmed and before the `sTexts` loop. The `renderer` line
must **not** `continue`: it only records that the new key is present, then lets `sChoices` apply it.

```c
int legacySoftware = -1, sawRenderer = 0;
...
while (fgets(...)) {
    ...
    if (strcmp(key, "software") == 0) { legacySoftware = atoi(value); continue; }
    if (strcmp(key, "renderer") == 0) sawRenderer = 1;
    ...
}
fclose(f);
if (legacySoftware >= 0 && !sawRenderer) {
    g_settings.renderer = legacySoftware ? SETTINGS_RENDERER_SOFTWARE : SETTINGS_RENDERER_AUTO;
}
g_settings.renderer = Clamp(g_settings.renderer, 0, SETTINGS_RENDERER_COUNT - 1);
```

`SettingsSave` writes `renderer = ...` (through `sChoices`) and no `software`, so the file migrates on
the first save. The clamp line belongs with the other clamps at `settings.c:167-178`. Note that an
unknown `renderer =` name leaves the default (`AUTO`), which is the intended fallback.

---

## 13. In-game overlay (`src/overlay.c`, `src/overlay.h`)

### 13.1 Context

`overlay.h`:

```c
typedef struct OverlayContext {
    int hardware;          /* a GPU renderer is running: scale and picture settings apply */
    int rendererRunning;   /* a SETTINGS_RENDERER_* value */
    int rendererStarted;   /* the setting the process started with */
    int rendererFailed;    /* that setting asked for a GPU renderer and software is what runs */
    int online;
    int runningAspect;
    int displayW, displayH;
    int displayHz;
    int ticksPerFrame;
} OverlayContext;
```

Remove `vulkan` and `runningSoftware`.

### 13.2 Gates

Replace every `!sContext.vulkan` gate with `!sContext.hardware`:

- `OPT_SCALE`, `OPT_ASPECT`, `OPT_DOWNSAMPLE`, `OPT_CRT`, `OPT_CURVATURE` in the change handler
  (`overlay.c:259-295`).
- The same rows' "why is this disabled" text (`overlay.c:861-904`).
- The row-disabled expression at `overlay.c:1218-1219`.

Text changes:

```c
case OPT_SCALE:
    if (!sContext.hardware) snprintf(out, size, "1x (software renderer)");
    else snprintf(out, size, "%dx (%d lines)", s->scale, s->scale * 240);
    break;
case OPT_ASPECT:
    if (!sContext.hardware) snprintf(out, size, "4:3 (widescreen needs a GPU renderer)");
    ...
```

### 13.3 Renderer row

Cycle:

```c
case OPT_RENDERER:
    s->renderer = (s->renderer + 1) % SETTINGS_RENDERER_COUNT;
    break;
```

`dir` (left/right) can be honoured with `Step(s->renderer, dir ? dir : 1, 0, SETTINGS_RENDERER_COUNT - 1)`
if the menu distinguishes directions elsewhere; a plain cycle is acceptable.

Text:

```c
case OPT_RENDERER: {
    static const char *const names[SETTINGS_RENDERER_COUNT] = {"Auto", "Vulkan", "OpenGL", "Software"};
    if (sContext.rendererFailed && s->renderer == sContext.rendererStarted) {
        snprintf(out, size, "%s not available here: software in use", names[sContext.rendererStarted]);
    } else if (s->renderer == SETTINGS_RENDERER_AUTO) {
        snprintf(out, size, "Auto (%s)", names[sContext.rendererRunning]);
    } else if (s->renderer != sContext.rendererRunning) {
        snprintf(out, size, "%s  (on restart)", names[s->renderer]);
    } else {
        snprintf(out, size, "%s", names[s->renderer]);
    }
    break;
}
```

When `s->renderer` is `Auto`, `s->renderer == rendererRunning` is false (running is a concrete
backend), so the row would always say "(on restart)". Special-case it:

```c
if (s->renderer == SETTINGS_RENDERER_AUTO)
    snprintf(out, size, "Auto (%s)", names[sContext.rendererRunning]);
else ...
```

`OPT_RENDERER` still only writes the setting; restart applies it.

---

## 14. Launcher (`launcher.pyw`)

### 14.1 Defaults and combo

```python
DEFAULTS = {
    "aspect": "auto", "name": default_name(), "server": "dojo-matchmaker.fly.dev:7777",
    "fps": 0, "scale": 4, "renderer": "auto", "fullscreen": 0, "vsync": 0, "volume": 100, ...
}
```

```python
combo(3, 0, "Renderer", "renderer",
      ["Auto (Vulkan, then OpenGL, then software)", "Vulkan (GPU)", "OpenGL (GPU)", "Software (CPU)"],
      ["auto", "vulkan", "opengl", "software"])
```

Relabel the other hardware rows:

- `"Resolution (GPU)"`
- `"Downsampling (GPU)"`
- `"CRT look (GPU)"`

### 14.2 Migration

`load_ini` ignores unknown keys, so add an explicit legacy read:

```python
def load_ini():
    values = dict(DEFAULTS)
    seen = set()
    legacy_software = None
    try:
        with open(INI, encoding="utf-8", errors="replace") as f:
            for line in f:
                ...
                key, value = ...
                if key == "software":
                    legacy_software = value
                    continue
                if key not in values or not value:
                    continue
                seen.add(key)
                ...
    except OSError:
        pass
    if "renderer" not in seen and legacy_software is not None:
        values["renderer"] = "software" if legacy_software.strip() == "1" else "auto"
    return values
```

`save_ini` currently preserves lines whose key is not in `DEFAULTS` (game-only settings). Add
`software` to the exclusion so it disappears:

```python
and line.split("=", 1)[0].strip() not in DEFAULTS
and line.split("=", 1)[0].strip() != "software"
```

`reset_settings` already writes `DEFAULTS`, which now includes `renderer` and no `software`.

### 14.3 `recomplauncher.json`

The declared system requirement currently says `"graphics": { "vulkan": "1.3" }`. With OpenGL and
software fallbacks that is too strict for a machine that only has GL. Remove the `graphics` object
(or lower it only if the schema has a way to express "either"), and add a `renderer` setting entry:

```json
{
  "id": "renderer", "label": "Renderer", "group": "Picture",
  "help": "Vulkan or OpenGL on the GPU, or the software renderer. Applies on the next start.",
  "choices": [
    { "label": "Auto", "set": { "renderer": "auto" } },
    { "label": "Vulkan (GPU)", "set": { "renderer": "vulkan" } },
    { "label": "OpenGL (GPU)", "set": { "renderer": "opengl" } },
    { "label": "Software (CPU)", "set": { "renderer": "software" } }
  ],
  "defaults": { "renderer": "auto" }
}
```

The schema is owned by recomplauncher; removing a key is safer than inventing one. If the validator
requires `system.windows.graphics`, keep the lowest meaningful Vulkan version only if it accepts
software-only machines; otherwise drop the file's graphics requirement and say so in the README.

---

## 15. Documentation (`README.md`)

Update:

- Requirements bullet (`README.md:38-40`): "Vulkan 1.3 … **or OpenGL 4.5**; without either the
  software renderer draws 4:3 at the console's resolution." Resolution, downsampling and CRT need a
  GPU renderer, not specifically Vulkan.
- Settings table (`README.md:161-185`): replace the `software` row with
  `renderer | auto, vulkan, opengl, software | Which renderer; auto tries Vulkan, then OpenGL, then
  software. Applies on the next start.` Change "(Vulkan only)" to "(GPU renderers)" for `scale`,
  `downsample`, `crt`.
- Environment docs (`README.md:263`): `DOJO_RENDERER=auto|vulkan|opengl|software`.
- `DOJO_HIDDEN` paragraph (`README.md:302-303`): mention `DOJO_RENDERER=opengl` like the Vulkan case.
- Rendering section (`README.md:375`): name `src/gl_renderer.c` as the second hardware backend and
  describe the shared shader sources.
- The Linux 32-bit package list (`README.md:93-99`) needs `libgl1-mesa-dri:i386`/`libglx-mesa0:i386`
  (Mesa's GL) as an alternative to the Vulkan ICDs.

---

## 16. Build and test

### 16.1 Build

```powershell
toolchain\cmake\bin\cmake.exe -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
toolchain\cmake\bin\cmake.exe --build build --target dojo
```

Reconfiguration is needed once for the new files and the shader target (`CONFIGURE_DEPENDS` picks up
`src/gl_renderer.c`; the custom target is new). Then:

```powershell
python tools\make_release.py --launcher-only .
```

and restore `built_version` to `0.1.15` in `launcher.json` if the tool changes it; verify
`enabled_mods == applied_mods`.

Syntax check before the full build (as used for the port):

```powershell
toolchain\llvm-mingw\bin\clang.exe --target=i686-w64-mingw32 -fsyntax-only -std=gnu11 -DTARGET_PC `
  -Isrc -Isdk\include -Iinclude -Ibuild\generated -Itoolchain\deps\Vulkan-Headers\include src\gl_renderer.c
```

`gl_renderer.c` must not include Vulkan headers.

### 16.2 Deterministic checks

1. **Software remains the reference.**
   `DOJO_HIDDEN=1 DOJO_RENDERER=software DOJO_EXIT_FIELD=400 DOJO_SHOT_EVERY=400` produces the same
   simulation hash as before the change (`DOJO_HASH_EVERY`). The renderer must not touch simulation
   state.
2. **Same field, same picture.**
   Run the same scenario with `DOJO_RENDERER=vulkan` and `DOJO_RENDERER=opengl`, capture at the same
   field with `DOJO_SHOT_EVERY`, and compare. Expect small filtering differences, not structural
   ones (no flipped half, no missing background, no wrong blend).
3. **Pictures as shown.**
   `DOJO_SHOT_SHOWN=1280x960` exercises the display modes; repeat for `downsample` off/smooth/native
   and `crt` off/scanlines/aperture/mask, curvature 0/1.
4. **Overlay.** `DOJO_MENU_AT=<field>` writes `menu.bmp` from the overlay pixels, independent of the
   backend; additionally capture the shown picture with the menu open to verify the GL overlay path
   (orientation, alpha, letterbox).
5. **Movies.** The 24-bit display path (`DisplaySource`'s RGB24 conversion) is separate; play an
   ending or the intro with OpenGL and confirm colours and orientation.
6. **Save states.** Load a state and confirm `GpuVramRestored` repaints the whole VRAM into all
   surfaces.
7. **Scale change.** F1 → Resolution → 1x/8x and back; the picture must survive each change (it is
   synced back to `g_vram` first).
8. **V-sync and full screen.** Toggle both live; no restart, no crash, no black frame.
9. **Fallback.** Add a temporary `DOJO_GL_FAIL=1` check in `GlRendererInit` (or run on a machine
   without GL) and confirm `auto` lands on software and the menu says so; `DOJO_RENDERER=opengl`
   lands on software and says "OpenGL not available here".
10. **Hidden window.** `DOJO_HIDDEN=1 DOJO_RENDERER=opengl DOJO_SHOT_EVERY=...` must draw and
    capture without presenting.

### 16.3 Manual matrix

| Check | Expected |
|---|---|
| 4:3 window | bars at the sides, correct aspect |
| 16:9 with margins | extra stage at the sides, no stretched polygons |
| scale 1..8 | crisp increase, no memory blow-up at 8 |
| downsample off | filtered upscale |
| downsample smooth | supersampled look at high scale |
| downsample native | console-resolution pixels, smooth edges |
| CRT scanlines/aperture/mask | stable pattern, no moiré at 1:1 |
| curvature | rounded corners, no clipped picture |
| overlay | right way up, correct transparency |
| window resize | picture recentres, no stale viewport |
| alt-tab / minimise | no crash, resume presents |
| shutdown | no GL errors, no leaked context |

---

## 17. Pitfalls

1. **Calling convention.** Use SDL's `PFNGL...PROC` typedefs exactly; they carry `APIENTRYP`, which is
   `__stdcall *` on Windows. A hand-written typedef without it corrupts the stack on the first call.
   Do not "improve" them by dropping the extra indirection.
2. **`GL_UNPACK_ROW_LENGTH` leaks.** Set it to 1024 for VRAM uploads and back to 0 for RGBA uploads;
   otherwise the overlay and surface uploads read past their buffers.
3. **`glPixelStorei(GL_UNPACK_ALIGNMENT)`.** VRAM rows start at `x*2` bytes; use 2 (or 1), not the
   default 4, or odd `x` uploads shift.
4. **`VertexAttribIPointer` for `uvec4`.** The float variant silently converts the packed page/CLUT
   words to garbage.
5. **Do not enable `GL_FRAMEBUFFER_SRGB` or `GL_DITHER`.** Vulkan's UNORM targets do no sRGB
   conversion and no dithering; enabling either changes the picture.
6. **FBO completeness.** Check `glCheckFramebufferStatus` for every target; an incomplete FBO makes
   all reads return black and is easy to miss.
7. **`glClear` and scissor.** `HwFill` relies on the scissor; disable it afterwards or later clears
   (and the window clear) are clipped.
8. **Blend equation is global.** Reset to `GL_FUNC_ADD` for overlay and normal pipes; mode 2's
   `REVERSE_SUBTRACT` must not leak into the next draw.
9. **Reset `G.pipe` after every program/target change.** The cached pipe is only valid for the
   current program and FBO, like Vulkan's `V.boundPipe`. Likewise set `G.renderingSurface` whenever
   code binds an FBO for readback or for the window, or `BeginRendering`'s early-out will draw into
   the previous target.
10. **Do not flip FBO renders.** Only the window pass flips (see §3). Flipping twice makes captures
    upside down and hides the bug in the window.
11. **The hidden window may be 0x0.** Skip `SwapWindow` and use `glFinish`; captures use their own
    FBO, so they still work.
12. **Context current before every GL call.** `SDL_GL_MakeCurrent` in init; do not call GL from the
    audio or net threads.
13. **Destroy objects before the context**, and make the context not current before
    `SDL_GL_DestroyContext`.
14. **Do not call `GpuSetRenderer` until initialization is complete**, and return 0 instead of
    `HostFatal` for "no context" so the fallback chain can run.
15. **`SDL_WINDOW_OPENGL` at creation.** Adding the flag after `SDL_CreateWindow` does not work; the
    backend choice must happen before the window exists.
16. **No `renderType` changes.** This work must not touch `decomp/` or `render.s`; all rendering
    differences belong in `src/gl_renderer.c`.

---

## 18. Suggested order of work

1. `gl_api.h` + a stub `gl_renderer.c` that creates a 4.5 core context, clears the window, and
   shuts down. Wire `host.c` selection and a temporary menu entry. Verify a blue window with
   `DOJO_RENDERER=opengl`.
2. Shader embedding (`tools/embed_gl_shader.py`, CMake target), program compilation with error
   logging, one full-screen `present.frag` draw from `g_vram` at 1x.
3. VRAM texture + surfaces + `PaintSurfaces` + `UploadVram`; confirm an uploaded background appears.
4. `HwTriangle` + batching + blend modes; compare a static VS scene against Vulkan.
5. `SyncSurface`/`SyncRect` and the dirty box; verify cuts, trails and CLUT/texture-page effects.
6. `PrepareDisplay`, display modes, `CaptureShown`, `Capture`; the screenshot tests.
7. `SetScale`, `SetDisplay`, `SetVsync`, overlay.
8. Settings/launcher/overlay/README migrations; fallback chain; removal and release checks.

Keep the port building and the software path untouched after each phase; the GL backend is additive
and can be disabled by leaving `renderer = auto` (Vulkan first) or `software`.

---

## 19. Definition of done

- `DOJO_RENDERER=opengl` runs a bout, the menus, a movie and the options overlay with correct
  colours, orientation and aspect.
- `scale` 1..8, `downsample`, `crt`, `crt_curvature`, `vsync` and `fullscreen` all take effect from
  the in-game menu (except aspect, which still needs a restart).
- The launcher offers Auto/Vulkan/OpenGL/Software and round-trips `renderer` in `dojo.ini`, including
  migration from `software` on both sides.
- `auto` on a Vulkan machine uses Vulkan; on a GL-only machine uses OpenGL; on neither uses
  software, with the menu explaining why.
- Hidden-window captures work for OpenGL; the software and Vulkan paths are unchanged.
- No changes under `decomp/`, no `renderType` edits, no new DLL, and `build/dojo.exe` plus the root
  launcher are rebuilt with `built_version = 0.1.15` and matching mod lists.
