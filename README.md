# TimeBox MCP

TimeBox / MeetingBox targets a Raspberry Pi with a microphone and a physical HUB75 LED matrix. The panels are FM6126A 64×64 modules, chain length 2 and parallel 3, driven by [rpi-rgb-led-matrix](https://github.com/hzeller/rpi-rgb-led-matrix) (`hardware_mapping` `regular`, `gpio_slowdown` 4, LED order `BGR`). SDL is the demo and the default host only. The strip, the chain map, and a power note are in [docs/hardware.md](docs/hardware.md).

The Pi present select is not on master. It is open pull request [#7](https://github.com/danielcloran/meetingbox-cpp/pull/7). Until that lands, the command below is the SDL host.

**Do not use `@rpi_ws281x` or the GPIO 18 `ws2811` path.** That driver targets a WS2811/WS2812B string. These panels are HUB75. Master still contains that code. See [docs/hardware.md](docs/hardware.md#do-not-use-ws281x).

No panel current is recorded in this repo. Measure the 5V rail, and keep a full-white frame brief. TODO: measure. See [docs/hardware.md](docs/hardware.md#power).

The box shows one process. Others keep running until they finish or `timebox_stop`.
Clients push frames. The present thread copies the focused 320×64 slot and never reads MCP input. If a new frame is late, the last one stays on the LEDs.

A frame is packed RGB888, 320×64 (61440 bytes), five 64×64 panels: `Left | Front | Top | Right | Back`. The lid is panel index 2, the center of the unfolded cross.

`timer` uses `InterruptTimer` and the existing faces (blue row-fade on the walls, spiral on the lid). `paint` only stores the latest frame a client pushed. `tape` scrolls one uploaded strip (any width, 64 rows, RGB888) at a speed in pixels per second. `sequence` plays uploaded 320×64 frames at a requested fps, capped at the 50 Hz tick. All four kinds share one tick, the same 8 slots, and the same reap: a timer that hits zero, a tape that scrolls off without looping, or a sequence that finishes a once-through is removed on that tick and frees its slot. If it was focused, focus clears and the last frame stays on the LEDs until the next show or start. `timebox_start` also drops finished processes before it allocates, and still fails when 8 live processes remain.

A running tape or sequence takes a small update on the next present. `timebox_update_text` draws the host 8×16 font into the source. `timebox_patch_region` replaces a rectangle (one price, or one sequence frame via `frame_index`). `timebox_set_params` changes speed, direction, loop, fps, or a color multiply. None of these restarts the process or re-uploads the strip. The same three calls are on the loopback stream (newline JSON, no JSON-RPC envelope) for updates that cannot wait on a tool round-trip.

Audio, HTTP, and a skill registry are not part of this host. The product includes a microphone; this host does not start it, and the microphone model is not recorded in the tree.

## Run the server

```bash
bazel run //src:timebox_mcp
```

Newline-delimited JSON-RPC on stdin, responses on stdout, logs on stderr. On master the present thread is headless SDL (`SDL_VIDEODRIVER=dummy` when that variable is unset). It does not open the HUB75 driver and it does not open `ws2811`.

The present loop also listens on `127.0.0.1:7391` unless `TIMEBOX_STREAM_PORT` is set (`-1` turns it off, `0` picks a free port). One connection, one JSON object per line, field `op` of `update_text`, `patch_region`, `set_params`, `upload`, `status`, or `ping`. The arguments match the tools below. `TIMEBOX_PRESENT_LOG` appends `count, steady_ns, system_ns, frame_seq` for each present.

## Tools

- `timebox_status` — focus, process count, frames the present thread has shown
- `timebox_list_processes`
- `timebox_start` — `kind` (`timer`, `paint`, `tape`, or `sequence`), `name`, optional `seconds` (timer default 60), optional `focus` (default true). Tape also takes `speed_px_s` (default 60), `direction` (`left` or `right`, default `left`), and `loop` (default true). Sequence takes `fps` (default 10, capped at 50) and `loop`. Focusing does not stop anyone else.
- `timebox_stop` — `id` or `name`
- `timebox_show` — `id` or `name`. Switches the LEDs only.
- `timebox_paint_frame` — `process_id` and `frame_base64` (raw RGB888 bytes). Paint processes only. Unchanged: a short buffer is rejected, and a timer, tape, or sequence is rejected.
- `timebox_upload` — `process_id`, `data_base64`, `total_bytes`, optional `offset` and `width`. Tape bytes are `width*64*3` with width 1..8192. Sequence bytes are `N*61440` frames, N 1..64. Chunks may arrive out of order. The previous picture stays up until the last byte, so a quote refresh does not restart the scroll.
- `timebox_update_text` — `process_id`, `text`, optional `x`, `y`, `r`, `g`, `b`, `bg_r`, `bg_g`, `bg_b`, `frame_index`, `box_w`. Printable ASCII plus `▲`/`▼`, each glyph a full 8×16 cell (the decimal point sits in that cell). `box_w` is the glyph box to clear; set it to the old width when the new text is narrower. It must be at least the new text's width, so a wider string is not clipped.
- `timebox_patch_region` — `process_id`, `x`, `y`, `w`, `h`, `pixels_base64`, optional `frame_index`. Packed RGB888, `w*h*3` bytes, every row. For text, `w` and `h` are the full glyph box of the wider string (same origin and baseline as the text it replaces), not a tight crop of the ink. `frame_index` swaps one sequence frame; `-1` is the frame on screen.
- `timebox_set_params` — any of `speed_px_s`, `direction`, `loop`, `fps`, and `color` `{r,g,b}`. Color multiplies source channels by `channel/255`. `255,255,255` is identity.
- `timebox_snapshot` — focused process, or pass `id` / `name`

`left` means the strip moves toward smaller x (the usual ticker). A non-looping tape is reaped once the strip has left the 320-wide window. A non-looping sequence is reaped after the last frame has been held for one frame period.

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
