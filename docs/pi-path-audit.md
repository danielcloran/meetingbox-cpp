# Pi path audit

`--config=pi` is `build:pi` in `.bazelrc`: platform `//platforms:raspberry_pi_platform` (linux aarch64) plus `--//media:matrix_driver=hub75`. On an x86_64 machine that cross-compiles. On a Pi the same flag uses the Pi's own gcc, because the cross toolchain only matches an x86_64 exec platform.

This page is blunt. A symbol that exists and is not linked is not "the Pi path."

## Summary

| Stage | On `--config=pi` | Verdict |
| --- | --- | --- |
| Mic driver | `--mic=file:PATH` on `//src:voice_path`. Live ALSA is `arecord`, then that file. SDL capture is the old `//src:meetingbox` path, not this one. | File driver is real. There is no `alsa` capture inside the binary. |
| Wake word | openWakeWord `hey_jarvis_v0.1` (Apache-2.0 ONNX), in process. | Real, exercised. Porcupine was never called. The `.ppn` files were unused and are removed. |
| Speech to text | whisper.cpp tiny `q8_0`, in process, on the audio after the hit. | Real, exercised. Amazon Lex is not in this repo. |
| Command | Transcript to `start_timer` / `show_red` / `show_green` / `stop`, then `paint_timebox_timer`. | Real, exercised on the host SDL renderer. |
| HUB75 | `//media:graphics` selects `renderer.cpp` and links `@rpi_rgb_led_matrix`. | Selected. Not SDL. Not ws281x. Hardware open is not run in CI. |

## Mic

| What | Where | State |
| --- | --- | --- |
| File driver | `voice::read_wav_s16` in `media/src/audio/wav_file.cpp`, flag `--mic=file:` in `src/voice_path_main.cpp` | Real. 16 kHz mono s16 WAV only. |
| SDL capture | `audio::initialize` in `media/src/audio/audio.cpp` lines 81-112, `SDL_OpenAudioDevice(NULL, ...)` | Real for `//src:meetingbox`. Not selected by `--mic=file`. |
| ALSA | not in the binary | Missing. The checklist uses `arecord` and then `--mic=file`. |
| Bazel `mic=` select | none | There is no `config_setting` for the microphone. The flag is runtime. |

## Wake word

What was actually wired before this change: PocketSphinx keyphrase `"box"` in `media/src/audio/audio.cpp` (the `ps_config_set_str(..., "keyphrase", "box")` call). That is not Porcupine. `//src:meetingbox` still calls `audio::initialize()`, so that keyphrase path is still in the old binary. It is not the voice path under test.

Porcupine was three unused files: `Meeting-Box_en_mac_v2_2_0.ppn`, `Meeting-Box_en_raspberry-pi_v2_2_0.ppn`, and `porcupine_params.pv`. No C++ called them. They are deleted. Porcupine was not measured: it needs a Picovoice AccessKey, and none was used.

The voice path loads the openWakeWord graphs in `HeyJarvisDetector` (`media/src/audio/openwakeword.cpp`). The wake phrase is the pretrained **hey jarvis**, not "meeting box". A custom "hey meetingbox" model was not trained. Hit times on the fixture match the reference Python library (clean Guy clip at 1.04 s, 10 dB noise clip at 0.96 s).

microWakeWord `hey_jarvis.tflite` (Apache-2.0, 52 KB) scored the same accepts on this fixture and used less CPU. It is not the linked engine. Its audio frontend is a separate TFLite Micro port; this binary runs the ONNX graphs instead. See `docs/audio-stack-benchmark.md`.

## Speech to text

PocketSphinx in `audio.cpp` does not transcribe a command. It only searches for the keyphrase.

`voice::whisper_transcribe` in `media/src/audio/stt_whisper.cpp` runs whisper.cpp greedy, language `en`, model `ggml-tiny-q8_0.bin`, on the samples after the wake hit. That is the STT stage the test exercises.

Amazon Lex is not in this tree. No AWS client, no bot id, no audio call. It was not measured.

## Command

`voice::parse_command` in `media/src/audio/command.cpp` maps the transcript:

| Transcript contains | Command |
| --- | --- |
| `start` and `timer` | `start_timer` |
| `red` | `show_red` |
| `green` | `show_green` |
| `stop` | `stop` |

`start_timer` calls `graphics::paint_timebox_timer` (the blue wall fade and lid spiral). The host test asserts that paint, and `//src:voice_path --frames` writes the SDL readback of it.

The old `HotwordDetectedProcess` (`src/processes/hotword_detected.cpp`) only flips a state enum and draws the words "Listening..." / "Processing...". `ProcessManager::handleEditProcessEvent` is empty. That path does not dispatch a spoken command. The voice path does not use it.

## HUB75

| Question | Answer |
| --- | --- |
| Is `renderer.cpp` compiled for `--config=pi`? | Yes. `media/BUILD.bazel` puts `src/graphics/rpi/renderer.cpp` in `//media:graphics` when `:hub75` matches. |
| Which defaults? | The assignments in `media/src/graphics/rpi/renderer.cpp` are unchanged: `regular`, `FM6126A`, 64x64, chain 2, parallel 3, `BGR`, `pwm_lsb_nanoseconds` 50, `show_refresh_rate` true, `gpio_slowdown` 4. A log line after those assignments prints them. `pixel_mapper.hpp` line 31 is unchanged. |
| SDL? | The `--config=pi` binary `//src:pi_meetingbox` does not link `SDL_Init`. `Renderer::draw(SDL_Surface*)` is compiled against an inline stub so the old function still type-checks, and it is not called. |
| ws281x? | Still fetched in `MODULE.bazel`, and `RpiRenderer::init` in `media/src/graphics/graphics.cpp` still calls `ws2811_init` behind `#ifdef RASPBERRY_PI`. `--config=pi` does not compile `graphics.cpp`, does not pass `-DRASPBERRY_PI` for that library, and `nm` of `pi_meetingbox` has no `ws2811_init`. A bare aarch64 build without `--//media:matrix_driver=hub75` is the SDL host, not ws281x. |
| `//src:timebox_mcp`? | Still constructs `graphics::SDL2Renderer` in `src/timebox/host.cpp`. That type is not declared when `TIMEBOX_HUB75` is set, so `timebox_mcp` is not the Pi present binary. |
| Does CI open the panel? | No. `pi_meetingbox --present=check` anchors `Renderer::initialize` and exits without `CreateMatrixFromOptions`. `--present=pattern` calls it and needs `/dev/mem`. |

PR #7 (`cursor/hub75-present-select-a2fd`) is a different, unmerged select. This branch does not change that branch.

## What the host test actually ran

`//src:voice_path_test` feeds `media/testdata/audio/hey_jarvis_start_timer_guy.wav` and `hey_jarvis_show_red_jenny.wav` through `HeyJarvisDetector` and whisper.cpp. It expects `start_timer` and `show_red`, and it expects `no_wake_hey_google_jenny.wav` not to wake. The wake stage is not injected.
