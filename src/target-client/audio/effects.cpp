#include "audio/audio.hpp"

#include <algorithm>
#include <cmath>
#include <kiss_fft.h>
#include <stdexcept>

namespace audio {

effects::effects(unsigned sample_rate)
    : m_rate(sample_rate) {
    if (sample_rate == 0)
        throw std::invalid_argument("Sample rate must be positive");
    m_delay[0].resize(std::max(1u, sample_rate * 37 / 1000) * 2);
    m_delay[1].resize(std::max(1u, sample_rate * 53 / 1000) * 2);
}

auto effects::reset() -> void {
    std::fill(std::begin(m_low), std::end(m_low), 0);
    for (auto& delay : m_delay)
        std::fill(delay.begin(), delay.end(), 0);
    m_position[0] = m_position[1] = 0;
    m_gain = m_alpha = 1;
    m_wet            = 0;
}

auto effects::process(std::span<float> stereo, preset mode) -> void {
    if (stereo.size() % 2)
        throw std::invalid_argument("Expected stereo frames");
    const float gain      = mode == preset::distant ? 0.3f : 1.f;
    const float cutoff    = mode == preset::distant ? 1800.f : 12000.f;
    const float alpha     = mode == preset::original ? 1.f : 1.f - std::exp(-6.2831853f * cutoff / m_rate);
    const float wet       = mode == preset::enclosed ? 0.35f : 0.f;
    const float smoothing = 1.f - std::exp(-1.f / (0.01f * m_rate));
    for (std::size_t frame = 0; frame < stereo.size(); frame += 2) {
        m_gain  += smoothing * (gain - m_gain);
        m_alpha += smoothing * (alpha - m_alpha);
        m_wet   += smoothing * (wet - m_wet);
        for (unsigned channel = 0; channel < 2; ++channel) {
            const float input = stereo[frame + channel];
            m_low[channel]    = std::lerp(m_low[channel], input, m_alpha);
            float echo        = 0;
            for (unsigned tap = 0; tap < 2; ++tap) {
                auto&      delay  = m_delay[tap];
                const auto index  = m_position[tap] + channel;
                echo             += delay[index] * 0.5f;
                delay[index]      = m_low[channel] + delay[index] * 0.65f;
            }
            stereo[frame + channel] = std::clamp(
                m_gain * ((1.f - m_wet) * m_low[channel] + m_wet * echo),
                -1.f,
                1.f);
        }
        for (unsigned tap = 0; tap < 2; ++tap)
            m_position[tap] = (m_position[tap] + 2) % m_delay[tap].size();
    }
}

auto spectrum(const clip& source, unsigned fft_size) -> std::vector<float> {
    if (fft_size < 2 || fft_size > 65536 || (fft_size & (fft_size - 1)))
        throw std::invalid_argument("FFT size must be a power of two in [2, 65536]");
    if (source.samples.size() % 2)
        throw std::invalid_argument("Expected stereo frames");
    std::unique_ptr<kiss_fft_state, decltype(&kiss_fft_free)> config(
        kiss_fft_alloc(static_cast<int>(fft_size), 0, nullptr, nullptr),
        &kiss_fft_free);
    if (!config)
        throw std::bad_alloc();
    std::vector<kiss_fft_cpx> input(fft_size), output(fft_size);
    for (std::size_t i = 0; i < std::min<std::size_t>(fft_size, source.samples.size() / 2); ++i) {
        const float window = 0.5f - 0.5f * std::cos(6.2831853f * i / fft_size);
        input[i].r         = 0.5f * (source.samples[i * 2] + source.samples[i * 2 + 1]) * window;
    }
    kiss_fft(config.get(), input.data(), output.data());
    std::vector<float> result(fft_size / 2 + 1);
    for (unsigned i = 0; i < result.size(); ++i) {
        const float scale = (i == 0 || i == fft_size / 2) ? 2.f : 4.f;
        result[i]         = std::hypot(output[i].r, output[i].i) * scale / fft_size;
    }
    return result;
}

} // namespace audio
