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

/// Presents the rectangle (sx, sy, sw, sh) of `src_tex` (size efb_w x efb_h, GL pixels, bottom-up)
/// into the viewport (vx, vy, vw, vh) of the window: SSAO, bloom, radial blur, exposure / ACES / gamma /
/// saturation, then FXAA at window resolution. Runs on the thread that owns the GL context.
void present(unsigned src_tex, int efb_w, int efb_h, const SceneDepth& depth, int sx, int sy, int sw, int sh, int vx, int vy, int vw, int vh,
             const gfx::GfxConfig& cfg);

}  // namespace swa::post
