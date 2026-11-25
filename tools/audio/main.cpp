#include "audio/audio.hpp"

#include <algorithm>
#include <iostream>
#include <sstream>
#include <stdexcept>

auto main(int argc, char** argv) -> int {
    try {
        if (argc < 2) {
            std::cout << "audio_demo --devices | <file.wav|file.mp3> [device-id]\n"
                         "Commands while playing: original, distant, enclosed, stop, play <path>, quit\n";
            return 0;
        }
        audio::player player;
        if (std::string(argv[1]) == "--devices") {
            for (const auto& device : player.devices())
                std::cout << device.id << "  " << device.name << (device.wz_default ? " [default]" : "") << '\n';
            return 0;
        }
        if (argc > 2) player.select_device(static_cast<unsigned>(std::stoul(argv[2])));
        auto source = audio::load(argv[1]);
        const auto bins = audio::spectrum(source);
        const auto peak = std::distance(bins.begin(), std::max_element(bins.begin(), bins.end()));
        std::cout << "First-window spectrum peak: " << peak * source.sample_rate / 2048.0 << " Hz\n";
        player.play(std::move(source), true);
        std::cout << "Looping. Commands: original, distant, enclosed, stop, play <path>, quit\n";
        std::string command;
        while (std::getline(std::cin, command)) {
            try {
                if (command == "quit") break;
                if (command == "stop") player.stop();
                else if (command == "original") player.set_preset(audio::preset::original);
                else if (command == "distant") player.set_preset(audio::preset::distant);
                else if (command == "enclosed") player.set_preset(audio::preset::enclosed);
                else if (command.starts_with("play ")) player.play(audio::load(command.substr(5)), true);
                else std::cout << "Unknown command\n";
            } catch (const std::exception& error) {
                std::cerr << error.what() << '\n';
            }
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
