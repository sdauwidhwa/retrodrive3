# Audio component

The client links `retrodrive_audio`. Include `audio/audio.hpp` to load mono/stereo WAV or MP3,
enumerate outputs, select a device, play or interrupt a clip, and set original/distant/enclosed
effects during playback. `play` replaces the previous sound. `stop` clears playback and reverb.
Device selection applies to the next `play`. Re-enumerate before selecting after a device change.
Control calls must run on one owning thread. Destroy the player before shutting down its owner.

Audio files are decoded completely into stereo float buffers. Unsupported output sample rates
use linear conversion to the device's preferred rate. This first version requires stereo output.
The distant preset combines gain reduction with a 1.8 kHz low-pass. Enclosed adds two feedback
delays at 37/53 ms. Parameters transition over approximately 10 ms. Natural enclosed playback
has a two-second tail. Start/end and interrupted playback use approximately 5 ms fades.
These presets can later be driven by world distance and room/occlusion state.

`spectrum` computes a Hann-windowed mono FFT of the first window, outside the audio callback.
Bin frequency is `bin * sample_rate / fft_size`. The demo prints its strongest bin.

## Build and run

This path uses a standard C++20 compiler and avoids reflection Clang and graphics dependencies.
On Linux install CMake, Ninja, a C++ compiler, and ALSA or PulseAudio development headers.
Windows uses RtAudio's WASAPI backend with a configured MSVC/Clang toolchain.

```sh
cmake -S . -B build/audio -G Ninja -DRETRODRIVE_AUDIO_ONLY=ON
cmake --build build/audio
ctest --test-dir build/audio --output-on-failure
./build/audio/audio_demo --devices
./build/audio/audio_demo recording.wav
./build/audio/audio_demo recording.mp3 1
```

For WSLg add `-DRTAUDIO_API_PULSE=ON -DRTAUDIO_API_ALSA=OFF` during configuration.
During playback type `original`, `distant`, `enclosed`, `stop`, `play <path>`, or `quit`.
The demo loops each loaded recording. Library callers can choose one-shot playback.
Device IDs come from `--devices` and may change between runs.

CTest checks FFT frequency/amplitude, high-frequency attenuation, original-signal preservation,
reverb tail/reset and invalid inputs. Optional decoder fixtures go in `build/audio/fixtures` as
`mono.wav` (one second, 44.1 kHz mono) and `stereo.mp3` (one second, 48 kHz stereo).
Generate fixtures locally with FFmpeg. FFmpeg is a verification tool, not a runtime dependency.

```sh
mkdir -p build/audio/fixtures
ffmpeg -v error -y -f lavfi -i sine=frequency=440:duration=1 -ar 44100 -ac 1 build/audio/fixtures/mono.wav
ffmpeg -v error -y -f lavfi -i sine=frequency=880:duration=1 -ar 48000 -ac 2 build/audio/fixtures/stereo.mp3
cd build/audio
ctest --output-on-failure
./audio_tests --device-smoke
```

The optional device smoke check requires a connected output and both fixtures. It exercises
device selection, loop/replacement playback, effect changes, repeated stop, one-shot completion,
decoded-file playback and invalid device IDs. It emits short test tones.

## Verification on 2026-11-25

Validated the audio-only build with GCC 15, Ninja and CMake in Ubuntu under WSL.
Processing tests and generated mono WAV/stereo MP3 decoding passed. Live stream lifecycle
checks passed through WSLg PulseAudio's default RDP Sink. The existing nine source-discovery
and build-identity tests passed. Full game compilation with reflection Clang, Windows WASAPI
runtime behavior and subjective listening quality remain unverified.

## Windows internal release verification

The integrated Windows build compiles the game and audio demo with reflection Clang. The audio
processing tests passed with 44.1 kHz mono WAV and 48 kHz stereo MP3 fixtures. The packaged demo
supports `audio_demo --devices` to list WASAPI outputs and identify the default device.
