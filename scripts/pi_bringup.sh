#!/usr/bin/env bash
# One-command Seattle bring-up. Each stage prints PASS or FAIL and the stage
# name. The first failure stops the script and prints a hint.
#
#   scripts/pi_bringup.sh            # on the Pi, with the ReSpeaker and the panel
#   scripts/pi_bringup.sh --dry-run  # host / CI. No sound card, no /dev/mem.
#   scripts/pi_bringup.sh --host     # same as --dry-run
#
# Idempotent: bazel rebuilds only what changed, and generated ALSA/ODAS files
# are rewritten under ${ODAS_STATE_DIR:-/tmp/meetingbox-odas}.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
DRY=0
if [[ "${1:-}" == "--dry-run" || "${1:-}" == "--host" ]]; then
  DRY=1
elif [[ -n "${1:-}" ]]; then
  echo "usage: scripts/pi_bringup.sh [--dry-run|--host]" >&2
  exit 2
fi

pass() { printf 'PASS %s\n' "$1"; }
fail() {
  printf 'FAIL %s\n' "$1"
  printf 'hint: %s\n' "$2"
  exit 1
}

BIN_VOICE="bazel-bin/src/voice_path"
BIN_PI="bazel-bin/src/pi_meetingbox"
FIXTURE="media/testdata/audio/hey_jarvis_start_timer_guy.wav"
STATE="${ODAS_STATE_DIR:-/tmp/meetingbox-odas}"
mkdir -p "$STATE"

# --- deps_build -----------------------------------------------------------
if [[ "$DRY" == "1" ]]; then
  if ! bazel build //src:voice_path //src:timebox_mcp //src:wake_bench @odas//:odaslive; then
    fail deps_build "bazel build of voice_path, timebox_mcp, wake_bench, and odaslive failed. Install gcc, libfftw3-dev, libconfig-dev, libasound2-dev, and libpulse-dev."
  fi
else
  if ! bazel build --config=pi //src:pi_meetingbox //src:voice_path //src:timebox_mcp @odas//:odaslive; then
    fail deps_build "bazel build --config=pi failed. On the Pi this uses the Pi's gcc. Install the same apt libraries as the host, plus the HUB75 build tools."
  fi
fi
pass deps_build

# --- alsa_respeaker -------------------------------------------------------
if [[ "$DRY" == "1" ]]; then
  FAKE="$STATE/arecord.txt"
  printf 'card 2: seeed4mic [seeed-4mic-voicecard], device 0: USB Audio [USB Audio]\n' > "$FAKE"
  if ! bash scripts/odas_launch.sh --arecord-text "$FAKE" --no-start --config-out "$STATE/dry.cfg" > "$STATE/dry-odas.cfg"; then
    fail alsa_respeaker "the launcher could not turn a fake arecord listing into an ODAS config."
  fi
  if grep -q 'card =' "$STATE/dry.cfg"; then
    fail alsa_respeaker "the generated ODAS config still contains card =. The card number has to come from arecord -l."
  fi
  if ! grep -q 'meetingbox_respeaker' "$STATE/dry.cfg"; then
    fail alsa_respeaker "the generated config does not use the dsnoop device name meetingbox_respeaker."
  fi
  python3 - "$FIXTURE" <<'PY' || fail alsa_respeaker "the host fixture WAV is silent or not 16 kHz mono s16."
import struct, sys, wave
path = sys.argv[1]
with wave.open(path) as w:
    if w.getframerate() != 16000 or w.getnchannels() != 1 or w.getsampwidth() != 2:
        sys.exit(1)
    pcm = w.readframes(w.getnframes())
samples = struct.unpack("<%dh" % (len(pcm) // 2), pcm)
rms = (sum(s * s for s in samples) / len(samples)) ** 0.5
print("host_fixture_rms=%.1f" % rms)
if rms < 200:
    sys.exit(1)
PY
  pass alsa_respeaker
else
  if ! LISTING="$(arecord -l 2>&1)"; then
    fail alsa_respeaker "arecord -l failed. Install alsa-utils and plug in the ReSpeaker USB 4-mic array."
  fi
  if ! printf '%s\n' "$LISTING" | grep -Eiq 'respeaker|seeed'; then
    fail alsa_respeaker "arecord -l has no ReSpeaker/SEEED card. Plug in the USB 4-mic array and rerun. Do not hard-code card 1."
  fi
  if ! bash scripts/odas_launch.sh --no-start --config-out "$STATE/live.cfg"; then
    fail alsa_respeaker "the launcher could not write the dsnoop config from arecord -l."
  fi
  export ALSA_CONFIG_PATH="$STATE/asoundrc"
  if ! arecord -D meetingbox_voice -f S16_LE -r 16000 -c 1 -d 3 "$STATE/mic3.wav"; then
    fail alsa_respeaker "3 second capture on meetingbox_voice failed. That PCM is channel 0 of the shared 6-channel dsnoop."
  fi
  python3 - "$STATE/mic3.wav" <<'PY' || fail alsa_respeaker "the 3 second capture is silent. Check the USB array and that channel 0 is the processed ASR channel."
import struct, sys, wave
path = sys.argv[1]
with wave.open(path) as w:
    pcm = w.readframes(w.getnframes())
samples = struct.unpack("<%dh" % (len(pcm) // 2), pcm)
rms = (sum(s * s for s in samples) / max(1, len(samples))) ** 0.5
print("capture_rms=%.1f" % rms)
if rms < 50:
    sys.exit(1)
PY
  pass alsa_respeaker
fi

# --- hub75_pattern --------------------------------------------------------
python3 - <<'PY' || fail hub75_pattern "renderer.cpp no longer has the FM6126A defaults this checklist expects. Do not change those assignments to make this pass."
import pathlib, re, sys
text = pathlib.Path("media/src/graphics/rpi/renderer.cpp").read_text()
need = {
    "hardware_mapping": "regular",
    "panel_type": "FM6126A",
    "chain_length": "2",
    "parallel": "3",
    "led_rgb_sequence": "BGR",
    "gpio_slowdown": "4",
}
for key, value in need.items():
    if not re.search(r"%s\s*=\s*\"?%s\"?" % (key, value), text):
        print("missing", key, value)
        sys.exit(1)
print("face_order=Left,Front,Top,Right,Back mic_flip=true face_offset=64 colour_order=BGR gpio_slowdown=4 chain=2 parallel=3")
PY
if [[ "$DRY" == "1" ]]; then
  pass hub75_pattern
else
  if [[ ! -x "$BIN_PI" ]]; then
    fail hub75_pattern "pi_meetingbox was not built."
  fi
  if ! timeout 20 "$BIN_PI" --present=pattern > "$STATE/hub75.txt" 2>&1; then
    fail hub75_pattern "pi_meetingbox --present=pattern failed. It needs the panel, sudo or /dev/gpiomem, and no other process on the GPIO. See $STATE/hub75.txt."
  fi
  if ! grep -q 'panel_type=FM6126A' "$STATE/hub75.txt" || ! grep -q 'gpio_slowdown=4' "$STATE/hub75.txt"; then
    fail hub75_pattern "the pattern log did not print FM6126A and gpio_slowdown=4."
  fi
  pass hub75_pattern
fi

# --- wake_live ------------------------------------------------------------
WAKE_WAV="$FIXTURE"
if [[ "$DRY" == "0" ]]; then
  echo "say: hey jarvis" >&2
  export ALSA_CONFIG_PATH="$STATE/asoundrc"
  if ! arecord -D meetingbox_voice -f S16_LE -r 16000 -c 1 -d 4 "$STATE/wake.wav"; then
    fail wake_live "could not record 4 seconds from meetingbox_voice."
  fi
  WAKE_WAV="$STATE/wake.wav"
fi
if ! "$BIN_VOICE" --mic="file:${WAKE_WAV}" > "$STATE/wake.txt" 2>&1; then
  # A miss is exit 0 today when the command is none. Check the log either way.
  true
fi
if ! grep -q 'wake=hit' "$STATE/wake.txt"; then
  if [[ "$DRY" == "1" ]]; then
    fail wake_live "the fixture did not wake. See $STATE/wake.txt."
  fi
  fail wake_live "no wake=hit. Say hey jarvis during the 4 second capture and rerun. Channel 0 is the voice channel."
fi
pass wake_live

# --- stt ------------------------------------------------------------------
if ! grep -q 'stt=whisper.cpp' "$STATE/wake.txt"; then
  fail stt "wake hit but whisper did not print stt=. Rebuild //src:voice_path so ggml-tiny-q8_0.bin is in the runfiles."
fi
pass stt

# --- wake_stt_panel -------------------------------------------------------
if [[ "$DRY" == "1" ]]; then
  rm -rf "$STATE/frames"
  mkdir -p "$STATE/frames"
  if ! "$BIN_VOICE" --mic="file:${FIXTURE}" --frames="$STATE/frames" > "$STATE/panel.txt" 2>&1; then
    fail wake_stt_panel "voice_path --frames failed. See $STATE/panel.txt."
  fi
  if ! grep -q 'command=start_timer' "$STATE/panel.txt"; then
    fail wake_stt_panel "the fixture did not dispatch start_timer. See $STATE/panel.txt."
  fi
  if [[ ! -s "$STATE/frames/command.ppm" ]]; then
    fail wake_stt_panel "the command frame was not written."
  fi
  if ! "$BIN_VOICE" --wake=openwakeword --mic="file:${FIXTURE}" > "$STATE/oww.txt" 2>&1; then
    true
  fi
  if ! grep -q 'engine=openwakeword-hey_jarvis_v0.1' "$STATE/oww.txt"; then
    fail wake_stt_panel "--wake=openwakeword did not select the ONNX engine. See $STATE/oww.txt."
  fi
else
  if ! grep -q 'command=' "$STATE/wake.txt"; then
    fail wake_stt_panel "no command= line after the wake word."
  fi
  if ! grep -Eq 'command=start_timer|command=show_red|command=show_green|command=stop' "$STATE/wake.txt"; then
    fail wake_stt_panel "the transcript did not map to a panel command. Say hey jarvis, then start timer, show red, or stop."
  fi
fi
pass wake_stt_panel

# --- odas_heatmap ---------------------------------------------------------
export ODASLIVE
found="$(find -L bazel-bin -type f -name odaslive -perm -111 | head -n 1 || true)"
ODASLIVE=""
if [[ -n "$found" ]]; then
  ODASLIVE="$(readlink -f "$found")"
fi
export TIMEBOX_MCP="$ROOT/bazel-bin/src/timebox_mcp"
if [[ -z "$ODASLIVE" ]]; then
  fail odas_heatmap "odaslive is not in bazel-bin. The deps_build stage should have built @odas//:odaslive."
fi
if ! python3 tools/odas_replay/replay_sst.py --workdir "$STATE/replay"; then
  fail odas_heatmap "odaslive did not put SST on 127.0.0.1:9002 or the heatmap missed the aimed wall. A listener must already be gone from those ports."
fi
pass odas_heatmap

echo "PASS pi_bringup"
