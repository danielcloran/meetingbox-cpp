# Seattle checklist

One command, from a checkout of this branch:

```bash
scripts/pi_bringup.sh
```

On a machine with no ReSpeaker and no panel, including CI:

```bash
scripts/pi_bringup.sh --dry-run
```

`--host` is the same as `--dry-run`. The script is idempotent. Each stage prints `PASS <stage>` or `FAIL <stage>` and a `hint:` line, then stops. The stage names are `deps_build`, `alsa_respeaker`, `hub75_pattern`, `wake_live`, `stt`, `wake_stt_panel`, `odas_heatmap`.

The wake phrase is **hey jarvis**. The default engine is microWakeWord. `--wake=openwakeword` selects the ONNX graphs. Porcupine is not in the tree. Lex is not in the tree.

## deps_build

Host / `--dry-run` builds `//src:voice_path`, `//src:timebox_mcp`, `//src:wake_bench`, and `@odas//:odaslive`.

On the Pi the same stage is `bazel build --config=pi` of `//src:pi_meetingbox`, `//src:voice_path`, `//src:timebox_mcp`, and `@odas//:odaslive`. That uses the Pi's gcc. ODAS needs `libfftw3-dev`, `libconfig-dev`, `libasound2-dev`, `libpulse-dev`, `cmake`, `pkg-config`, and `patchelf`.

Expected:

```text
PASS deps_build
```

## alsa_respeaker

On the Pi, `arecord -l` must list a ReSpeaker or SEEED card. The script does not use card 1 from the reference cfg. It writes a dsnoop device and records 3 seconds from `meetingbox_voice` (channel 0). The capture RMS must be at least 50.

Expected:

```text
alsa_card=<n> pcm=meetingbox_respeaker voice=meetingbox_voice
capture_rms=<above 50>
PASS alsa_respeaker
```

`--dry-run` feeds a fake `arecord -l` line (`card 2: seeed4mic`) and checks the generated ODAS config has `meetingbox_respeaker` and does not contain `card =`. It also checks the fixture WAV is 16 kHz mono and not silent.

Expected:

```text
host_fixture_rms=<above 200>
PASS alsa_respeaker
```

## hub75_pattern

The script reads `media/src/graphics/rpi/renderer.cpp` and requires the existing assignments: `regular`, `FM6126A`, chain 2, parallel 3, `BGR`, `gpio_slowdown` 4. Face order is Left, Front, Top, Right, Back. Talker calibration stays `mic_flip` true and `face_offset` 64.

Expected on every machine:

```text
face_order=Left,Front,Top,Right,Back mic_flip=true face_offset=64 colour_order=BGR gpio_slowdown=4 chain=2 parallel=3
```

On the Pi it then runs `pi_meetingbox --present=pattern`. The log must contain `panel_type=FM6126A` and `gpio_slowdown=4`. The five panels show the test colours: left red, front green, top blue, right yellow, back magenta.

`--dry-run` does not open `/dev/mem`.

Expected:

```text
PASS hub75_pattern
```

## wake_live

On the Pi, say **hey jarvis** during a 4 second capture from `meetingbox_voice`. The script runs `voice_path --mic=file:` on that WAV.

`--dry-run` uses `media/testdata/audio/hey_jarvis_start_timer_guy.wav`.

Expected:

```text
wake=hit engine=microwakeword-hey_jarvis phrase="hey jarvis" t_s=<seconds>
PASS wake_live
```

## stt

Same log. whisper.cpp tiny `q8_0` runs on the audio after the hit.

Expected:

```text
stt=whisper.cpp model=tiny-q8_0 transcript="Start timer." command=start_timer
PASS stt
```

A Pi recording can phrase the command differently. The `stt=` line is the stage. The next stage checks that it mapped to a command.

## wake_stt_panel

`--dry-run` runs the fixture with `--frames` and expects `command=start_timer` plus `command.ppm`. It also runs `--wake=openwakeword` and expects `engine=openwakeword-hey_jarvis_v0.1`.

On the Pi the `command=` from the live capture must be `start_timer`, `show_red`, `show_green`, or `stop`.

Expected:

```text
PASS wake_stt_panel
```

## odas_heatmap

`tools/odas_replay/replay_sst.py` synthesizes a 6-channel file, runs `odaslive` with that file as the raw source, and requires SST JSON on `127.0.0.1:9002` and separated audio on `127.0.0.1:9001`. Four speakers are aimed at the centres of the left, front, right, and back walls. Each track has to land within 16 columns of that centre. The talker heatmap then lights that wall. The lid stays dark.

Expected:

```text
ok column face=left expect=32 mode=<near 32>
ok column face=front expect=96 mode=<near 96>
ok column face=right expect=160 mode=<near 160>
ok column face=back expect=224 mode=<near 224>
PASS odas_sst frames=<many> sep_bytes=<nonzero>
ok heatmap face=left
ok heatmap face=front
ok heatmap face=right
ok heatmap face=back
PASS odas_heatmap
PASS pi_bringup
```

Nothing here is a live room. The directions are a synthetic array with a little sensor noise, replayed through the real `odaslive`.
