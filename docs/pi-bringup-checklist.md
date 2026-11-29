# Seattle checklist

Run this on the Raspberry Pi, from a checkout of this branch. Each stage prints a line. If that line is missing, stop. The earlier stage is the one that broke.

Build once:

```bash
bazel build --config=pi //src:pi_meetingbox //src:voice_path
```

`--config=pi` on the Pi uses the Pi's gcc and selects the HUB75 driver (`--//media:matrix_driver=hub75`). Binaries land in `bazel-bin/src/`.

The wake phrase is **hey jarvis** (openWakeWord `hey_jarvis_v0.1`). Porcupine is not in the tree. Lex is not in the tree.

## 1. See the microphone

```bash
arecord -l
```

Expected: a card list. Note `card N` and `device D`. A USB mic is often card 1. There is no device number in this repo.

If this prints `no soundcards found`, stop. Nothing later can hear you.

## 2. Record and play three seconds

```bash
arecord -D plughw:N,D -f S16_LE -r 16000 -c 1 -d 3 /tmp/mic.wav
aplay /tmp/mic.wav
```

Expected: `arecord` ends after about three seconds, the file is non-empty (`ls -l /tmp/mic.wav`), and `aplay` plays your voice. The format must stay `S16_LE`, 16000 Hz, 1 channel. `voice_path` rejects anything else.

If the recording is silent, fix the card number before touching the binary.

## 3. File driver

```bash
bazel-bin/src/voice_path --mic=file:/tmp/mic.wav
```

Expected, on stderr:

```text
mic=file path=/tmp/mic.wav samples=<non-zero>
```

Then either `wake=hit` or `wake=miss`. A miss on a random three seconds is normal if you did not say "hey jarvis". The `mic=file` line means this stage worked.

`--mic=alsa` is not implemented. Capture with `arecord`, then pass the file.

## 4. Wake word alone

Say only the wake phrase into a new file, or use the fixture:

```bash
arecord -D plughw:N,D -f S16_LE -r 16000 -c 1 -d 3 /tmp/wake.wav
# say: hey jarvis
bazel-bin/src/voice_path --mic=file:/tmp/wake.wav
```

Expected:

```text
wake=hit engine=openwakeword-hey_jarvis_v0.1 phrase="hey jarvis" t_s=<seconds>
```

`t_s` is the 80 ms frame where the score crossed 0.5. A clip with no "hey jarvis" must print `wake=miss` and must not print a command.

The committed clip `media/testdata/audio/hey_jarvis_start_timer_guy.wav` hits at `t_s=1.04` on the host. The Pi should hit the same file; the timestamp can differ by one frame.

## 5. Speech to text alone

Use a clip that is the command after the wake, or the same fixture. The binary always runs whisper.cpp tiny `q8_0` on the audio after the hit. Expected for the fixture:

```text
stt=whisper.cpp model=tiny-q8_0 transcript="Start timer." command=start_timer
```

If you see `wake=hit` and no `stt=` line, whisper failed to load the model from the runfiles. Rebuild `//src:voice_path` so `ggml-tiny-q8_0.bin` is in the runfiles. Do not point this at Amazon Lex.

## 6. Command

The same `command=` field is the dispatch. `start_timer` paints the meeting timer (blue walls, spiral lid). `show_red` paints the front panel red. `stop` leaves the strip dim.

On the Pi the binary also opens the matrix (`present=hub75`) and, if the device opened, blits that frame. If you only wanted the text, the `command=` line is the stage. A wrong word (`show read` instead of `show red`) means STT, not the painter.

## 7. HUB75 pattern

This is the only stage that drives the panels. It does not use the microphone.

```bash
sudo bazel-bin/src/pi_meetingbox --present=pattern
```

Expected, before any pixel data:

```text
present=hub75 driver=rpi-rgb-led-matrix mode=pattern
present=hub75 driver=rpi-rgb-led-matrix hardware_mapping=regular panel_type=FM6126A rows=64 cols=64 chain_length=2 parallel=3 led_rgb_sequence=BGR pwm_lsb_nanoseconds=50 show_refresh_rate=true gpio_slowdown=4
hub75_device=open
hub75_pattern=FM6126A chain=2 parallel=3
```

The five panels show the test colours for about eight seconds: left red, front green, top blue, right yellow, back magenta.

`hub75_device=closed` or `Failed to create RGBMatrix canvas` means the driver ran and the device did not open. Check `sudo`, `/dev/mem` or `/dev/gpiomem`, and that no other process owns the GPIO. Do not fall back to ws281x.

`--present=check` prints `mode=check` and `hub75_device=closed` and does not touch the panel. That is the CI command, not the hardware test.

## 8. Full path

```bash
arecord -D plughw:N,D -f S16_LE -r 16000 -c 1 -d 4 /tmp/cmd.wav
# say: hey jarvis. start timer.
sudo bazel-bin/src/voice_path --mic=file:/tmp/cmd.wav
```

Expected, in order: `mic=file`, `present=hub75` with `panel_type=FM6126A` and `chain_length=2` and `parallel=3`, `wake=hit`, `transcript="Start timer."` (or a close whisper line that still contains start and timer), `command=start_timer`, `hub75_device=open`, `hub75_blit=command`. The panels show the meeting timer.

| Missing line | Stage that broke |
| --- | --- |
| no `arecord -l` card | mic hardware |
| silent wav | card number or the mic |
| no `mic=file` | voice_path binary or the wav format |
| `wake=miss` on a clear "hey jarvis" | wake model or the recording level |
| `wake=hit` and an empty transcript | whisper model runfiles |
| transcript without start/timer | speech to text, not the painter |
| `command=start_timer` and `hub75_device=closed` | panel device, not audio |
| colours wrong, chain wrong | cabling or a binary that is not this `--config=pi` build |
