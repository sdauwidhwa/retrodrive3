#pragma once

#include "graphics/cpu/image.hpp"

namespace graphics {

// Derives a tangent-space normal map from an albedo photo that never shipped with one — see
// procedural_normal_map.cpp for the actual method (perceptual luminance as a stand-in height
// field, Sobel gradient, tileable at the image's own wrap boundary). Content/approximation, not a
// substitute for a real captured normal map — the source photo's own light/shadow baked into its
// pixels is being reinterpreted as relief, which is why this is best suited to materials with
// visible surface grain (stone, wood, rust) rather than something like painted metal.
// strength scales the luminance gradient before it's folded into the normal — real photo albedo
// luminance varies gently pixel-to-pixel, so the raw gradient alone reads as almost flat; this is
// a content/tuning knob, freely adjustable per material, not a physically-derived constant.
auto generate_normal_map_from_albedo(const cpu_image& albedo, float strength = 6.0f) -> cpu_image;
} // namespace graphics
