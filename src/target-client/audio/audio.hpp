#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace audio {

struct clip {
    unsigned           sample_rate = 0;
    std::vector<float> samples; // Interleaved stereo, normalized floating point.
};

auto load(const std::string& path) -> clip;
// Hann-windowed, single-sided magnitudes of the first FFT window, averaged to mono.
auto spectrum(const clip& source, unsigned fft_size = 2048) -> std::vector<float>;

enum class preset { original,
                    distant,
                    enclosed };

class effects {
public:
    explicit effects(unsigned sample_rate);
    auto reset() -> void;
    auto process(std::span<float> stereo, preset mode) -> void;

private:
    unsigned           m_rate;
    float              m_low[2]{};
    float              m_gain  = 1;
    float              m_alpha = 1;
    float              m_wet   = 0;
    std::vector<float> m_delay[2];
    std::size_t        m_position[2]{};
};

struct device {
    unsigned    id;
    std::string name;
    unsigned    channels;
    bool        wz_default;
};

// Serialize control calls on the owning thread. Playback runs on RtAudio's thread.
class player {
public:
    player();
    ~player();
    player(const player&)                    = delete;
    auto operator=(const player&) -> player& = delete;
    auto devices() -> std::vector<device>;
    // Selection applies to subsequent play calls. nullopt selects the system default.
    auto select_device(std::optional<unsigned> id) -> void;
    auto play(clip source, bool loop = false) -> void;
    auto stop() -> void;
    auto set_preset(preset mode) -> void;
    auto wz_playing() const -> bool;

private:
    struct implementation;
    std::unique_ptr<implementation> m_impl;
};

} // namespace audio
