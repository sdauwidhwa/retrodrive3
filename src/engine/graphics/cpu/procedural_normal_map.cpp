#include "engine/graphics/cpu/procedural_normal_map.hpp"

#include <algorithm>
#include <cstdint>
#include <span>
#include <vector>

#include <glm/ext/vector_float3.hpp>
#include <glm/geometric.hpp>

namespace {

auto wrap_index(int coordinate, int size) noexcept -> int {
    const int wrapped = coordinate % size;
    return wrapped < 0 ? wrapped + size : wrapped;
}

// Perceptual luminance, [0,1] — the stand-in "height" this whole technique is built on: a real
// captured normal map encodes actual surface relief, this only has the photo's own light/shadow
// and color-value variation to work with. Wrapped at the image boundary (not clamped) so the 3x3
// Sobel taps below stay correct right up to the edge of a tileable, REPEAT-addressed texture.
auto luminance_at(std::span<const std::uint8_t> pixels, int width, int height, int depth, int x, int y) noexcept -> float {
    const int          wrapped_x = wrap_index(x, width);
    const int          wrapped_y = wrap_index(y, height);
    const std::size_t index     = (static_cast<std::size_t>(wrapped_y) * static_cast<std::size_t>(width) + static_cast<std::size_t>(wrapped_x)) *
                               static_cast<std::size_t>(depth);
    const float r = static_cast<float>(pixels[index + 0]) / 255.0f;
    const float g = static_cast<float>(pixels[index + 1]) / 255.0f;
    const float b = static_cast<float>(pixels[index + 2]) / 255.0f;
    return 0.2126f * r + 0.7152f * g + 0.0722f * b;
}

auto encode_signed_unit(float component) noexcept -> std::uint8_t {
    return static_cast<std::uint8_t>(std::clamp((component * 0.5f + 0.5f) * 255.0f, 0.0f, 255.0f));
}

} // namespace

auto generate_normal_map_from_albedo(const cpu_image& albedo, float strength) -> cpu_image {
    const int                           width  = albedo.width();
    const int                           height = albedo.height();
    const int                           depth  = albedo.depth();
    const std::span<const std::uint8_t> pixels = albedo.pixels();

    std::vector<std::uint8_t> normal_pixels(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4);

    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const float top_left     = luminance_at(pixels, width, height, depth, x - 1, y - 1);
            const float top          = luminance_at(pixels, width, height, depth, x, y - 1);
            const float top_right    = luminance_at(pixels, width, height, depth, x + 1, y - 1);
            const float left         = luminance_at(pixels, width, height, depth, x - 1, y);
            const float right        = luminance_at(pixels, width, height, depth, x + 1, y);
            const float bottom_left  = luminance_at(pixels, width, height, depth, x - 1, y + 1);
            const float bottom       = luminance_at(pixels, width, height, depth, x, y + 1);
            const float bottom_right = luminance_at(pixels, width, height, depth, x + 1, y + 1);

            // Standard 3x3 Sobel operator over the luminance field above.
            const float gradient_x = (top_right + 2.0f * right + bottom_right) - (top_left + 2.0f * left + bottom_left);
            const float gradient_y = (bottom_left + 2.0f * bottom + bottom_right) - (top_left + 2.0f * top + top_right);

            const glm::vec3 normal = glm::normalize(glm::vec3{-gradient_x * strength, -gradient_y * strength, 1.0f});

            const std::size_t out_index      = (static_cast<std::size_t>(y) * static_cast<std::size_t>(width) + static_cast<std::size_t>(x)) * 4;
            normal_pixels[out_index + 0] = encode_signed_unit(normal.x);
            normal_pixels[out_index + 1] = encode_signed_unit(normal.y);
            normal_pixels[out_index + 2] = encode_signed_unit(normal.z);
            normal_pixels[out_index + 3] = 255;
        }
    }

    return cpu_image(width, height, 4, std::move(normal_pixels));
}
