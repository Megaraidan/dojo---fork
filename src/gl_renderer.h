/* The OpenGL renderer: the console GPU's primitives drawn by the graphics card at a multiple of the
 * console's resolution (gpu_renderer.h), and the shown picture presented to the window. A sibling of the
 * Vulkan renderer (vk_renderer.h) behind the same interface; the window must be created with
 * SDL_WINDOW_OPENGL (and the 4.5 core attributes set) before GlRendererInit is called. */

#ifndef PORT_GL_RENDERER_H
#define PORT_GL_RENDERER_H

#include <stdint.h>
#include <SDL3/SDL.h>

/* Creates the renderer for the window at `scale` times the console's resolution, the display buffers
 * `margin` console pixels wider each side (widescreen); returns 0 if OpenGL is unavailable, and the port
 * then draws in software or tries Vulkan. */
int GlRendererInit(SDL_Window *window, int scale, int margin);
/* Shows the GPU's display area in the window, `aspect` its width over its height at the console's width
 * (a display buffer's margins widen it). */
void GlRendererPresent(float aspect);
/* The shown picture at the renderer's resolution, as 0x00RRGGBB pixels; the buffer stays valid until the
 * next call. */
const uint32_t *GlRendererCapture(int *width, int *height);
void GlRendererShutdown(void);
/* The options overlay's picture (overlay.h) to lay over the next presents, or NULL; `changed` when its
 * pixels are new. */
void GlRendererSetOverlay(const uint32_t *rgba, int changed);
/* Live settings: the resolution as a multiple of the console's (the surfaces are made again, from video
 * memory), and whether presents wait for the display. */
void GlRendererSetScale(int scale);
void GlRendererSetVsync(int on);
/* How the picture is shown (settings.h): `downsample` 0 as drawn, 1 smoothed to the window, 2 brought down
 * to the console's resolution as sharp pixels; `crt` 0 none, or 1 scanlines, 2 aperture grille, 3 shadow
 * mask (from the console's resolution too), `curvature` the tube's curved glass with them. */
void GlRendererSetDisplay(int downsample, int crt, int curvature);
/* For tests: the picture as the window shows it, at width x height (letterboxed at `aspect`, as
 * GlRendererPresent's), as 0x00RRGGBB pixels; NULL if too big. */
const uint32_t *GlRendererCaptureShown(float aspect, int width, int height);

#endif
