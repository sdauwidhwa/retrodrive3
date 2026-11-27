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
Bin frequency is `bin * sample_rate / fft_size`.
