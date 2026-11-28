#include "audio/audio.hpp"

#include <RtAudio.h>
#define DR_MP3_IMPLEMENTATION
#include <dr_mp3.h>
#define DR_WAV_IMPLEMENTATION
#include <dr_wav.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <thread>

namespace audio {

auto load(const std::string& path) -> clip {
    unsigned     channels = 0, rate = 0;
    drwav_uint64 frames = 0;
    float*       data   = drwav_open_file_and_read_pcm_frames_f32(path.c_str(), &channels, &rate, &frames, nullptr);
    bool         wz_mp3 = false;
    if (!data) {
        drmp3_config config{};
        drmp3_uint64 mp3_frames = 0;
        data                    = drmp3_open_file_and_read_pcm_frames_f32(path.c_str(), &config, &mp3_frames, nullptr);
        channels                = config.channels;
        rate                    = config.sampleRate;
        frames                  = mp3_frames;
        wz_mp3                  = true;
    }
    if (!data)
        throw std::runtime_error("Cannot decode WAV or MP3: " + path);
    const auto release = [wz_mp3](float* samples) {
        if (wz_mp3)
            drmp3_free(samples, nullptr);
        else
            drwav_free(samples, nullptr);
    };
    std::unique_ptr<float, decltype(release)> storage(data, release);
    if (rate == 0 || channels == 0 || channels > 2 || frames == 0 ||
        frames > std::numeric_limits<std::size_t>::max() / 2)
        throw std::runtime_error("Expected nonempty mono or stereo audio: " + path);
    clip result{rate, std::vector<float>(static_cast<std::size_t>(frames) * 2)};
    for (std::size_t i = 0; i < frames; ++i) {
        result.samples[2 * i]     = data[i * channels];
        result.samples[2 * i + 1] = data[i * channels + channels - 1];
    }
    return result;
}

struct player::implementation {
    RtAudio                  output;
    std::optional<unsigned>  selected;
    clip                     source;
    std::unique_ptr<effects> processor;
    std::size_t              position = 0;
    std::size_t              tail     = 0;
    bool                     loop     = false;
    std::atomic<bool>        playing{false};
    std::atomic<bool>        stopping{false};
    unsigned                 fade_remaining = 0;
    std::atomic<preset>      mode{preset::original};

    static auto callback(void* buffer, void*, unsigned frames, double, RtAudioStreamStatus, void* user) -> int {
        auto& self   = *static_cast<implementation*>(user);
        auto* output = static_cast<float*>(buffer);
        std::fill_n(output, frames * 2, 0.f);
        const auto mode = self.mode.load(std::memory_order_relaxed);
        for (unsigned frame = 0; frame < frames; ++frame) {
            if (self.position == self.source.samples.size() && self.loop)
                self.position = 0;
            if (self.position < self.source.samples.size()) {
                // Five-millisecond fades at clip boundaries suppress start/stop discontinuities.
                const auto  fade      = std::max(1u, self.source.sample_rate / 200);
                const auto  remaining = (self.source.samples.size() - self.position) / 2;
                const float gain      = std::min(1.f, static_cast<float>(std::min(self.position / 2, remaining)) / fade);
                output[frame * 2]     = self.source.samples[self.position++] * gain;
                output[frame * 2 + 1] = self.source.samples[self.position++] * gain;
            } else {
                ++self.tail;
            }
        }
        self.processor->process({output, static_cast<std::size_t>(frames) * 2}, mode);
        if (self.stopping.load(std::memory_order_acquire)) {
            const auto fade = std::max(1u, self.source.sample_rate / 200);
            for (unsigned frame = 0; frame < frames; ++frame) {
                const float gain       = static_cast<float>(self.fade_remaining) / fade;
                output[frame * 2]     *= gain;
                output[frame * 2 + 1] *= gain;
                if (self.fade_remaining)
                    --self.fade_remaining;
            }
            if (!self.fade_remaining) {
                self.playing.store(false, std::memory_order_release);
                return 1;
            }
        }
        if (!self.loop && self.position == self.source.samples.size() &&
            (mode != preset::enclosed || self.tail >= self.source.sample_rate * 2)) {
            self.playing.store(false, std::memory_order_release);
            return 1; // Drain the final buffer.
        }
        return 0;
    }
};

player::player()
    : m_impl(std::make_unique<implementation>()) {}
player::~player() { stop(); }

auto player::devices() -> std::vector<device> {
    std::vector<device> result;
    for (const auto id : m_impl->output.getDeviceIds()) {
        const auto info = m_impl->output.getDeviceInfo(id);
        if (info.outputChannels)
            result.push_back({id, info.name, info.outputChannels, info.isDefaultOutput});
    }
    return result;
}

auto player::select_device(std::optional<unsigned> id) -> void {
    if (id) {
        const auto available = devices();
        if (std::none_of(available.begin(), available.end(), [id](const device& entry) { return entry.id == *id; }))
            throw std::invalid_argument("Unknown output device");
    }
    m_impl->selected = id;
}

auto player::stop() -> void {
    auto& state = *m_impl;
    if (state.output.isStreamOpen()) {
        state.stopping.store(true, std::memory_order_release);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
        while (state.output.isStreamRunning() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        // Closing synchronizes with the callback before source/effect storage changes.
        if (state.output.isStreamRunning())
            state.output.abortStream();
        state.output.closeStream();
    }
    state.playing.store(false, std::memory_order_release);
    state.source = {};
    state.processor.reset();
}

auto player::play(clip source, bool loop) -> void {
    if (source.sample_rate == 0 || source.samples.empty() || source.samples.size() % 2 ||
        std::any_of(source.samples.begin(), source.samples.end(), [](float value) { return !std::isfinite(value); }))
        throw std::invalid_argument("Expected finite, nonempty stereo audio");
    auto&          state = *m_impl;
    const unsigned id    = state.selected.value_or(state.output.getDefaultOutputDevice());
    const auto     info  = state.output.getDeviceInfo(id);
    if (info.outputChannels < 2)
        throw std::runtime_error("A stereo output device is required");
    if (std::find(info.sampleRates.begin(), info.sampleRates.end(), source.sample_rate) == info.sampleRates.end()) {
        const auto rate = info.preferredSampleRate;
        if (!rate)
            throw std::runtime_error("Device has no usable sample rate");
        const auto         count  = source.samples.size() / 2;
        const double       ratio  = static_cast<double>(source.sample_rate) / rate;
        const auto         frames = static_cast<std::size_t>(std::ceil(count / ratio));
        std::vector<float> converted(frames * 2);
        for (std::size_t frame = 0; frame < frames; ++frame) {
            const double position = frame * ratio;
            const auto   first    = std::min(static_cast<std::size_t>(position), count - 1);
            const auto   second   = std::min(first + 1, count - 1);
            const float  fraction = static_cast<float>(position - first);
            for (unsigned channel = 0; channel < 2; ++channel)
                converted[frame * 2 + channel] = std::lerp(source.samples[first * 2 + channel], source.samples[second * 2 + channel], fraction);
        }
        source = {rate, std::move(converted)};
    }
    stop();
    state.source    = std::move(source);
    state.processor = std::make_unique<effects>(state.source.sample_rate);
    state.position = state.tail = 0;
    state.loop                  = loop;
    state.fade_remaining        = std::max(1u, state.source.sample_rate / 200);
    state.stopping.store(false, std::memory_order_release);
    RtAudio::StreamParameters parameters;
    parameters.deviceId  = id;
    parameters.nChannels = 2;
    unsigned frames      = 256;
    if (state.output.openStream(&parameters, nullptr, RTAUDIO_FLOAT32, state.source.sample_rate, &frames, &implementation::callback, &state) != RTAUDIO_NO_ERROR) {
        stop();
        throw std::runtime_error("Cannot open output stream");
    }
    state.playing.store(true, std::memory_order_release);
    if (state.output.startStream() != RTAUDIO_NO_ERROR) {
        stop();
        throw std::runtime_error("Cannot start output stream");
    }
}

auto player::set_preset(preset mode) -> void { m_impl->mode.store(mode, std::memory_order_relaxed); }
auto player::wz_playing() const -> bool { return m_impl->playing.load(std::memory_order_acquire); }

} // namespace audio
