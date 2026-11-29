# TimeBox MCP

TimeBox / MeetingBox targets a Raspberry Pi with a microphone and a physical HUB75 LED matrix. The panels are FM6126A 64×64 modules, chain length 2 and parallel 3, driven by [rpi-rgb-led-matrix](https://github.com/hzeller/rpi-rgb-led-matrix) (`hardware_mapping` `regular`, `gpio_slowdown` 4, LED order `BGR`). SDL is the demo and the default host only. The strip, the chain map, and a power note are in [docs/hardware.md](docs/hardware.md).

`--config=pi` builds the HUB75 present path (`//src:pi_meetingbox`) and the voice path (`//src:voice_path`: openWakeWord "hey jarvis", then whisper.cpp tiny). The host command below stays SDL. What is real and what is not is in [docs/pi-path-audit.md](docs/pi-path-audit.md). The Pi steps are in [docs/pi-bringup-checklist.md](docs/pi-bringup-checklist.md). The engine comparison is in [docs/audio-stack-benchmark.md](docs/audio-stack-benchmark.md).

**Do not use `@rpi_ws281x` or the GPIO 18 `ws2811` path.** That driver targets a WS2811/WS2812B string. These panels are HUB75. Master still contains that code. See [docs/hardware.md](docs/hardware.md#do-not-use-ws281x).

No panel current is recorded in this repo. Measure the 5V rail, and keep a full-white frame brief. TODO: measure. See [docs/hardware.md](docs/hardware.md#power).

The box shows one process. Others keep running until they finish or `timebox_stop`.
Clients push frames. The present thread copies the focused 320×64 slot and never reads MCP input. If a new frame is late, the last one stays on the LEDs.

A frame is packed RGB888, 320×64 (61440 bytes), five 64×64 panels: `Left | Front | Top | Right | Back`. The lid is panel index 2, the center of the unfolded cross.

`timer` uses `InterruptTimer` and the existing faces (blue row-fade on the walls, spiral on the lid). `paint` only stores the latest frame a client pushed. `tape` scrolls one uploaded strip (any width, 64 rows, RGB888) at a speed in pixels per second. `sequence` plays uploaded 320×64 frames at a requested fps, capped at the 50 Hz tick. `talker` is a direction heatmap. It reads ODAS SST JSON on `127.0.0.1:9002` and runs until `timebox_stop`. All five kinds share one tick, the same 8 slots, and the same reap: a timer that hits zero, a tape that scrolls off without looping, or a sequence that finishes a once-through is removed on that tick and frees its slot. A tape started with `indefinite: true` has no expiry. It loops until `timebox_stop`, the reap path never removes it, and it still occupies one of the 8 slots. A talker is indefinite either way. It is not reaped, and it still occupies one slot. If a finished process was focused, focus clears and the last frame stays on the LEDs until the next show or start. `timebox_start` also drops finished processes before it allocates. It does not drop an indefinite tape or a talker. Eight live processes still fail.

A running tape or sequence takes a small update on the next present. `timebox_update_text` draws the host 8×16 font into the source. `timebox_patch_region` replaces a rectangle (one price, or one sequence frame via `frame_index`). `timebox_set_params` changes speed, direction, loop, fps, or a color multiply. None of these restarts the process or re-uploads the strip. The same three calls are on the loopback stream (newline JSON, no JSON-RPC envelope) for updates that cannot wait on a tool round-trip.

Audio, HTTP, and a skill registry are not part of this host. The product includes a microphone; this host does not start it, and the microphone model is not recorded in the tree.

## Run the server

```bash
bazel run //src:timebox_mcp
```

Newline-delimited JSON-RPC on stdin, responses on stdout, logs on stderr. On master the present thread is headless SDL (`SDL_VIDEODRIVER=dummy` when that variable is unset). It does not open the HUB75 driver and it does not open `ws2811`.

The present loop also listens on `127.0.0.1:7391` unless `TIMEBOX_STREAM_PORT` is set (`-1` turns it off, `0` picks a free port). One connection at a time, one JSON object per line, field `op` of `update_text`, `patch_region`, `set_params`, `upload`, `start`, `stop`, `list`, `snapshot`, `status`, or `ping`. `stop` and `snapshot` take `id` or `name`. `start` takes the same fields as `timebox_start`, including `indefinite`. The arguments match the tools below. `TIMEBOX_PRESENT_LOG` appends `count, steady_ns, system_ns, frame_seq` for each present.

## Tools

- `timebox_status` — focus, process count, frames the present thread has shown
- `timebox_list_processes`
- `timebox_start` — `kind` (`timer`, `paint`, `tape`, `sequence`, or `talker`), `name`, optional `seconds` (timer default 60), optional `focus` (default true). Tape also takes `speed_px_s` (default 60), `direction` (`left` or `right`, default `left`), `loop` (default true), and `indefinite` (default false). `indefinite` is tape only: the strip loops and is never reaped. A talker is never reaped. Sequence takes `fps` (default 10, capped at 50) and `loop`. Talker takes `view` (`cumulative` or `timeline`), `mic_flip` (default true), `face_offset` (default 64), `row_ms` (default 1000), and `sst_port` (default 9002). Focusing does not stop anyone else.
- `timebox_stop` — `id` or `name`. `timebox_stop` with name `ticker` is how the stock tape is removed.
- `timebox_show` — `id` or `name`. Switches the LEDs only.
- `timebox_paint_frame` — `process_id` and `frame_base64` (raw RGB888 bytes). Paint processes only. Unchanged: a short buffer is rejected, and a timer, tape, or sequence is rejected.
- `timebox_upload` — `process_id`, `data_base64`, `total_bytes`, optional `offset` and `width`. Tape bytes are `width*64*3` with width 1..8192. Sequence bytes are `N*61440` frames, N 1..64. Chunks may arrive out of order. The previous picture stays up until the last byte, so a quote refresh does not restart the scroll.
- `timebox_update_text` — `process_id`, `text`, optional `x`, `y`, `r`, `g`, `b`, `bg_r`, `bg_g`, `bg_b`, `frame_index`, `box_w`. Printable ASCII plus `▲`/`▼`, each glyph a full 8×16 cell (the decimal point sits in that cell). `box_w` is the glyph box to clear; set it to the old width when the new text is narrower. It must be at least the new text's width, so a wider string is not clipped.
- `timebox_patch_region` — `process_id`, `x`, `y`, `w`, `h`, `pixels_base64`, optional `frame_index`. Packed RGB888, `w*h*3` bytes, every row. For text, `w` and `h` are the full glyph box of the wider string (same origin and baseline as the text it replaces), not a tight crop of the ink. `frame_index` swaps one sequence frame; `-1` is the frame on screen.
- `timebox_set_params` — any of `speed_px_s`, `direction`, `loop`, `fps`, and `color` `{r,g,b}`. Color multiplies source channels by `channel/255`. `255,255,255` is identity. On a talker the fields are `view`, `mic_flip`, `face_offset`, and `row_ms`. `loop: false` on a talker is rejected. Calibration applies to later SST frames.
- `timebox_snapshot` — focused process, or pass `id` / `name`

`left` means the strip moves toward smaller x (the usual ticker). A non-looping tape is reaped once the strip has left the 320-wide window. A non-looping sequence is reaped after the last frame has been held for one frame period. An indefinite tape ignores a later `loop: false`; that `timebox_set_params` call is rejected and the slot stays.

## NYSE ticker feeder

`tools/ticker_feeder/ticker_feeder.py` is a long-running feeder for one indefinite tape named `ticker`. It uses the Python standard library only. It draws the strip rails once, uploads that strip once, and starts the tape with `indefinite: true`. Later quote changes are `update_text` and `set_params` on the loopback stream. It does not upload the strip again unless the host restarts or the `ticker` process is gone, in which case it creates the process and uploads once. After `timebox_stop ticker` (or `ticker_feeder.py stop`) it does not create the process again.

Quotes come from the Yahoo Finance chart endpoint, which needs no API key:

`https://query1.finance.yahoo.com/v8/finance/chart/SYMBOL?interval=1d&range=5d`

The price is `regularMarketPrice` and the move is `regularMarketChangePercent`. If that host fails, the feeder tries `query2.finance.yahoo.com` with the same path. If both fail, it keeps the last good prices (seeded from `examples/nyse_quotes.json` until the first success) and backs off. Stooq's CSV URL returned HTTP 404 from the network this feeder was written against, and Yahoo's v7 quote URL returned HTTP 401, so neither is used.

The feeder polls every 15–60 seconds (`--interval`, default 30) on weekdays from 09:30 to 16:00 America/New_York. That window is the zoneinfo database when it is installed, and the US daylight-saving rule otherwise. Outside that window the status cell reads `CLOSE` and the network is not polled. Holidays that fall on a weekday are not on a separate calendar. A replay or sim source (`--source sim`, `--source replay`) can still push a price change while the clock says `CLOSE`, which is how a closed market can show a live edit.

```bash
bazel build //src:timebox_mcp
python3 tools/ticker_feeder/ticker_feeder.py --interval 30
python3 tools/ticker_feeder/timebox_stop ticker
```

`timebox_stop ticker` writes the stop file and sends `{"op":"stop","name":"ticker"}` to `127.0.0.1:7391`. The running feeder sees the stop file and exits without starting `ticker` again. `python3 tools/ticker_feeder/ticker_feeder.py stop` does the same thing. Starting the feeder again clears the stop file and brings the tape back.

`tools/ticker_feeder/ticker-feeder.service` is a systemd unit. `ExecStart` runs the feeder. `ExecStop` runs the stop command. `Restart=on-failure` does not bring it back after that stop, because the feeder exits 0. Copy the unit, point the paths at this checkout, then:

```bash
sudo systemctl enable --now ticker-feeder.service
sudo systemctl stop ticker-feeder.service
```

The stop file defaults to `~/.local/state/meetingbox/ticker.stopped`. The unit uses `/run/timebox/ticker.stopped`. Both commands must see the same `TICKER_STOP_FILE`.

## Talker tracker

`talker` is who is talking where, from directional audio. The 2020 process (`talkerTrackerProcess.cc` in `64x64_TimeBox` at `a227de74`, and the later `TimeBox_Xcode` copy with `WIDTH` 256) listened to ODAS. This host does the same job on the 320×64 frame. It does not start `odaslive` and it does not open the microphone. Something else connects to `127.0.0.1:9002` and writes SST JSON. That port is the SST socket in `respeaker_usb_4_mic_array.cfg` (separated audio on 9001 is not read here).

ODAS writes JSON objects back to back, and one `read` can split an object. The parser keeps the tail until the braces balance. A source with `id` 0 is an empty slot and is ignored. The others use `atan2(y, x)`, the same integer-degree truncation as 2020, and land on 256 columns around the four walls. Left is strip x 0..63, Front 64..127, Right 192..255, Back 256..319. The lid, strip x 128..191, stays black.

Two calibrations are start fields and `timebox_set_params` fields:

- `mic_flip` (default true). The ReSpeaker was mounted upside down, so the column is reversed (`255 - column` on a 256-wide circle). The 2020 comment is "MICROPHONE IS UPSIDE DOWN".
- `face_offset` (default 64). Subtracted after the flip, then wrapped. 64 is one wall, the 2020 "offset for current box design".

The 2020 code wrapped that subtraction with modulo 255, so column 255 never accumulated. This port wraps on 256. An offset of 64 is then exactly one face, and the four walls stay 64 columns each.

`view` selects the picture:

- `cumulative` (default). The 2020 picture. Activity sums on each column for as long as the process runs. Each column is a vertical bar, smoothed with the 2020 5-tap window, colored black, cyan, green, yellow, red. A column that has a source in the latest frame is drawn green, on top of the heat.
- `timeline`. Time against direction. One row is `row_ms` milliseconds (default 1000, range 20..3600000). The newest row is the bottom and older rows scroll up. 64 rows fit the panel, so the default window is about a minute. The same gradient colors a cell by its share of the hottest visible cell. The bottom row paints whoever is talking now in green.

`timebox_set_params` switches the view without clearing the sums. Changing `mic_flip` or `face_offset` affects later frames only. Columns already on screen stay where they were written. `timebox_stop` with the process name removes it. A second stop is an error, and the process is not started again by the host.

```bash
bazel build //src:timebox_mcp
# in one shell: bazel run //src:timebox_mcp
python3 tools/talker_feeder/talker_feeder.py --stream-port 7391 --start --row-ms 200
```

`tools/talker_feeder/talker_feeder.py` writes a short multi-speaker meeting as ODAS-shaped SST. The coordinates are synthetic. There is no ReSpeaker and no `odaslive` in that process. `--chunk` splits each object across writes so a slow reader sees the same stream the parser accepts from ODAS.

## Two-process demo

Starts a 30s meeting timer and a paint process, pushes a green lid, and `show`s each in turn.

```bash
bazel build //src:timebox_mcp
python3 examples/two_process_demo.py bazel-bin/src/timebox_mcp
```

## NYSE strip

`examples/render_nyse_strip.py` builds one RGB888 strip from `examples/nyse_quotes.json` and a replacement price patch. Upload the strip once with `timebox_upload`, then change the price with `timebox_patch_region` or the stream `patch_region` op. The host scrolls it on the tick.

```bash
python3 examples/render_nyse_strip.py /tmp/nyse
```

## Test

```bash
bazel test //src:timebox_host_test
```

The unfolded cross (SDL, not the panels) is checked by `bazel test //media:box_layout_test`.
