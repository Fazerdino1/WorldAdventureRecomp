#pragma once

#include "gfx_config.hpp"

namespace swa::post {

/// EFB depth and the scene's perspective projection, for SSAO. The depth texture holds the GX 24-bit z
/// (z = (zr * clip.z / clip.w + zf) / 2^24-1); the projection terms are XF 0x1020 / 0x1022 / 0x1024 / 0x1025.
struct SceneDepth {
    unsigned tex = 0;
    float p0 = 1, p2 = 1, p4 = 0, p5 = 0, zr = 0, zf = 0;
    bool valid = false;
};

/// True when the presented image goes through the post-processing chain (else it is a plain blit).
bool wanted(const gfx::GfxConfig& cfg);

/// True when the depth buffer is needed by any enabled post-processing effect (SSAO, DoF, God Rays, SSR).
bool needs_depth(const gfx::GfxConfig& cfg);

/// Presents the rectangle (sx, sy, sw, sh) of `src_tex` (size efb_w x efb_h, GL pixels, bottom-up)
/// into the viewport (vx, vy, vw, vh) of the window: DoF, SSR, SSAO, bloom, God Rays, radial blur,
/// auto-exposure / ACES / gamma / saturation, FSR 1.0, TAA/SMAA/FXAA, Motion Blur, CAS, and Frame Gen.
/// Runs on the thread that owns the GL context.
void present(unsigned src_tex, int efb_w, int efb_h, const SceneDepth& depth, int sx, int sy, int sw, int sh, int vx, int vy, int vw, int vh,
             const gfx::GfxConfig& cfg, float time_sec = 0.0f, bool is_night = false);

/// Sharp Lanczos2 downsample + CAS + optional Frame Gen capture for 2D-only frames (menus, title, caution).
void present_2d(unsigned src_tex, int efb_w, int efb_h, int sx, int sy, int sw, int sh, int vx, int vy, int vw, int vh,
                const gfx::GfxConfig& cfg);

/// Resets Frame Gen & TAA temporal history (call on scene cuts, 2D<->3D transitions, or viewport resizes).
void reset_fg_history();

/// Alpha-blends the separated 2D HUD/UI layer on top of FBO 0 after all 3D post-effects (with optional CAS).
void composite_hud(unsigned hud_tex, int efb_w, int efb_h, int sx, int sy, int sw, int sh, int vx, int vy, int vw, int vh,
                   int sharpness = 0);

/// When Frame Generation is active and a previous frame is available, draws the Optical Flow
/// interpolated intermediate frame (t = 0.5) to FBO 0 in (vx, vy, vw, vh) and returns true.
bool present_interpolated(int vx, int vy, int vw, int vh, const gfx::GfxConfig& cfg);

/// Draws the current real frame (t = 1.0) to FBO 0 after the interpolated frame was swapped,
/// and rotates the Frame Gen history buffer.
void present_final(int vx, int vy, int vw, int vh);

}  // namespace swa::post
