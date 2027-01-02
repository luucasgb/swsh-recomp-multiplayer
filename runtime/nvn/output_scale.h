// Output resolution (runtime/nvn/output_scale.c), shared by the Metal and Vulkan backends.
#pragma once
#include <stdbool.h>

typedef struct {
    double sx, sy;             // render-target scale (relative to the game's 1920x1080 sizes)
    double shape;              // window aspect / 16:9 when the camera is widened, else 1
    double vx, vy, vw, vh;     // where the image is drawn in the window (pixels)
} OutScale;

// dw x dh: the window's drawable size in pixels; now: seconds; gpu_ms: GPU time of the last frame (< 0: unknown)
void output_scale(double dw, double dh, bool reshape_allowed, double now, double gpu_ms, OutScale *o);
double output_scale_dynamic_factor(void);
// The window's shape over 16:9 that the Graphics tab's "Aspect ratio" asks for (g_settings.aspect): 1 is the game's own
// 16:9 - a wider window then shows the image pillarboxed in its middle. Above 1 the scene is widened: the render
// targets get that much wider and the camera's projection follows (runtime/nvn/vulkan/exec.c, wide_clip_x), so the
// world keeps its proportions and its vertical field of view and only shows more at the sides (Hor+). "Match the
// window" (the default) is the window's own shape, so the image fills it exactly; a fixed shape the window doesn't
// have (32:9 in a 21:9 window) is drawn letterboxed instead of stretched.
double output_scale_shape(double dw, double dh);
