#include "audio/audio.hpp"

#include <algorithm>
#include <cmath>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {
auto check(bool condition, const char* message) -> void {
    if (!condition) throw std::runtime_error(message);
}
auto tone(unsigned frequency) -> audio::clip {
    audio::clip result{48000, std::vector<float>(96000)};
    for (unsigned frame = 0; frame < 48000; ++frame)
        result.samples[2 * frame] = result.samples[2 * frame + 1] =
            0.5f * std::sin(6.28318530718 * frequency * frame / 48000);
    return result;
}
auto energy(const std::vector<float>& samples, std::size_t start = 0) -> double {
    double sum = 0;
    for (auto i = start; i < samples.size(); ++i) sum += samples[i] * samples[i];
    return sum;
}
auto distant_energy(unsigned frequency) -> double {
    auto source = tone(frequency);
    audio::effects processor(source.sample_rate);
    processor.process(source.samples, audio::preset::distant);
    return energy(source.samples, 48000);
}
}

auto main(int argc, char**) -> int {
    try {
        auto source = tone(1500); // Exactly FFT bin 64 at 48 kHz / 2048.
        const auto bins = audio::spectrum(source);
        check(std::distance(bins.begin(), std::max_element(bins.begin(), bins.end())) == 64, "FFT peak");
        check(std::abs(bins[64] - 0.5f) < 0.001f, "FFT amplitude");
        check(distant_energy(8000) < distant_energy(300) * 0.12, "Distant high-frequency attenuation");
        audio::effects processor(48000);
        auto original = source.samples;
        processor.process(source.samples, audio::preset::original);
        check(source.samples == original, "Original preset transparency");
        std::vector<float> impulse(48000 * 2);
        impulse[0] = impulse[1] = 1;
        processor.process(impulse, audio::preset::enclosed);
        check(energy(impulse, 2000) > 0.00001, "Reverb tail");
        processor.reset();
        std::fill(impulse.begin(), impulse.end(), 0);
        processor.process(impulse, audio::preset::enclosed);
        check(energy(impulse) == 0, "Reset removes old reverb");
        bool rejected = false;
        try { audio::load("missing-audio-test-file.wav"); } catch (const std::runtime_error&) { rejected = true; }
        check(rejected, "Missing file rejected");
        rejected = false;
        try { audio::spectrum(source, 3); } catch (const std::invalid_argument&) { rejected = true; }
        check(rejected, "Invalid FFT rejected");
        // Optional generated fixtures supplied by the integration runner.
        if (std::filesystem::exists("fixtures/mono.wav")) {
            const auto wav = audio::load("fixtures/mono.wav");
            const auto mp3 = audio::load("fixtures/stereo.mp3");
            check(wav.sample_rate == 44100 && wav.samples.size() == 88200, "WAV decoding");
            check(mp3.sample_rate == 48000 && mp3.samples.size() >= 96000, "MP3 decoding");
            for (std::size_t i = 0; i < wav.samples.size(); i += 2)
                check(wav.samples[i] == wav.samples[i + 1], "Mono expansion");
        }
        if (argc > 1) {
            audio::player player;
            const auto devices = player.devices();
            check(!devices.empty(), "Output device available");
            player.select_device(devices.front().id);
            player.play(tone(300), true);
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            check(player.wz_playing(), "Loop is playing");
            player.set_preset(audio::preset::distant);
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            player.set_preset(audio::preset::enclosed);
            player.play(tone(600)); // Interrupt a live stream and clear its effect history.
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            check(player.wz_playing(), "Replacement is playing");
            player.stop();
            check(!player.wz_playing(), "Stopped");
            player.stop();
            player.set_preset(audio::preset::original);
            auto short_clip = tone(900);
            short_clip.samples.resize(4800);
            player.play(std::move(short_clip));
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (player.wz_playing() && std::chrono::steady_clock::now() < deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            check(!player.wz_playing(), "One-shot completes");
            player.play(audio::load("fixtures/mono.wav"));
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            player.play(audio::load("fixtures/stereo.mp3"));
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            player.stop();
            bool invalid = false;
            try { player.select_device(0xffffffffu); } catch (const std::invalid_argument&) { invalid = true; }
            check(invalid, "Invalid device rejected");
        }
        std::cout << "Audio processing checks passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
