#!/usr/bin/env python3
"""Replay a synthetic 4-mic array through odaslive and check the heatmap.

The raw file is 6 channels, 16 kHz, s16le, interleaved. Channels 1..4 (0-based)
are the four mics in respeaker_usb_4_mic_array.cfg map (2, 3, 4, 5). A little
uncorrelated sensor noise keeps the SSL energy near the tracker's active
Gaussian (mu 0.4). A perfect anechoic delay scores ~1 and that prior refuses
to birth a track.

SST is the tracked-source JSON odaslive writes. This script listens on
127.0.0.1:9002 the way the talker does, and on :9001 so the separated-audio
socket has a peer. It then plays those same bytes into the talker and checks
that each aimed wall is the hot one.
"""

import argparse
import json
import math
import os
import random
import socket
import struct
import subprocess
import sys
import time
from collections import Counter
from pathlib import Path

SR = 16000
C_SOUND = 343.0
PI = 3.14159265
# 0-based channels 1..4, same order as general.mics in the reference cfg.
MICS = ((-0.032, 0.0), (0.0, -0.032), (0.032, 0.0), (0.0, 0.032))
# Wall centres. column_for_xy with mic_flip and face_offset 64.
TARGETS = (
    (32, "left"),
    (96, "front"),
    (160, "right"),
    (224, "back"),
)
DIFFUSE = 0.03
TOLERANCE = 16


def column_for_xy(x, y, columns=256, mic_flip=True, face_offset=64):
    angle = int(math.atan2(y, x) * 180.0 / PI)
    if angle < 0:
        angle += 360
    if angle >= 360:
        angle -= 360
    column = (angle * columns) // 360
    if column >= columns:
        column = columns - 1
    if column < 0:
        column = 0
    if mic_flip:
        column = (columns - 1) - column
    return (column - face_offset) % columns


def azimuth_for_column(col):
    col1 = (col + 64) % 256
    col0 = 255 - col1
    return math.radians((col0 + 0.5) * 360.0 / 256.0)


def strip_x(column):
    if column < 128:
        return column
    return column + 64


def find_exe(name, extra):
    if extra and not os.path.isabs(extra):
        extra = os.path.abspath(extra)
    if extra and os.path.isfile(extra) and os.access(extra, os.X_OK):
        return extra
    env = os.environ.get(name.upper())
    if env and os.path.isfile(env) and os.access(env, os.X_OK):
        return env
    here = Path(__file__).resolve()
    roots = []
    for key in ("RUNFILES_DIR", "TEST_SRCDIR"):
        if os.environ.get(key):
            roots.append(Path(os.environ[key]))
    roots.append(here.parents[2] / "bazel-bin")
    for root in roots:
        if not root.exists():
            continue
        for dirpath, dirnames, filenames in os.walk(root):
            dirnames[:] = [d for d in dirnames if d not in (".git", "external")]
            if name in filenames:
                path = Path(dirpath) / name
                if os.access(path, os.X_OK):
                    return str(path)
            # odaslive lives under external/. Keep walking that one tree.
            if "external" in Path(dirpath).parts and name in filenames:
                path = Path(dirpath) / name
                if os.access(path, os.X_OK):
                    return str(path)
    # Second pass includes external, which is where cmake drops odaslive.
    for root in roots:
        if not root.exists():
            continue
        for dirpath, _, filenames in os.walk(root):
            if name in filenames:
                path = Path(dirpath) / name
                if os.access(path, os.X_OK):
                    return str(path)
    return ""


def synthesize(path, seconds=2.0):
    """Return (sample_count, segments) and write the raw file."""
    seg = int(seconds * SR)
    gap = int(0.35 * SR)
    cursor = 0
    segments = []
    channels = None
    for index, (col, face) in enumerate(TARGETS):
        if index:
            cursor += gap
        rad = azimuth_for_column(col)
        ux, uy = math.cos(rad), math.sin(rad)
        delays = [-(mx * ux + my * uy) / C_SOUND for mx, my in MICS]
        base = min(delays)
        delays = [d - base for d in delays]
        rng = random.Random(20 + index)
        acc = 0.0
        signal = []
        for _ in range(seg):
            acc = 0.98 * acc + rng.uniform(-1, 1)
            signal.append(acc)
        peak = max(abs(v) for v in signal) or 1.0
        signal = [v / peak for v in signal]
        noises = [[rng.uniform(-1, 1) for _ in range(seg)] for _ in range(4)]
        piece = [[0.0] * seg for _ in range(6)]
        for i, sample in enumerate(signal):
            piece[0][i] = sample
            for mic, tau in enumerate(delays):
                src = i - tau * SR
                if 0 <= src < seg - 1:
                    j = int(src)
                    frac = src - j
                    val = signal[j] * (1 - frac) + signal[j + 1] * frac
                else:
                    val = 0.0
                piece[mic + 1][i] = val + DIFFUSE * noises[mic][i]
        segments.append((cursor, cursor + seg, col, face))
        if channels is None:
            total = seg * len(TARGETS) + gap * (len(TARGETS) - 1)
            channels = [[0] * total for _ in range(6)]
        for ch in range(6):
            for i, val in enumerate(piece[ch]):
                channels[ch][cursor + i] = max(-32767, min(32767, int(val * 18000)))
        cursor += seg
    with open(path, "wb") as handle:
        for i in range(len(channels[0])):
            for ch in range(6):
                handle.write(struct.pack("<h", channels[ch][i]))
    return segments


def listen(port):
    sock = socket.socket()
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.bind(("127.0.0.1", port))
    sock.listen(1)
    sock.settimeout(20)
    return sock


def read_until(proc, conn):
    conn.settimeout(0.5)
    buf = b""
    while proc.poll() is None:
        try:
            chunk = conn.recv(1 << 16)
        except socket.timeout:
            continue
        if not chunk:
            break
        buf += chunk
    while True:
        try:
            chunk = conn.recv(1 << 16)
        except socket.timeout:
            break
        if not chunk:
            break
        buf += chunk
    return buf


def parse_objects(blob):
    text = blob.decode("utf-8", "replace")
    dec = json.JSONDecoder()
    frames = []
    i = 0
    while True:
        j = text.find("{", i)
        if j < 0:
            break
        try:
            obj, end = dec.raw_decode(text, j)
        except json.JSONDecodeError:
            break
        frames.append(obj)
        i = end
    return frames


def column_modes(frames, segments):
    hop = 128 / SR
    report = []
    for start, end, col, face in segments:
        cols = []
        for obj in frames:
            ts = obj.get("timeStamp", 0) * hop
            if not (start / SR + 0.5 <= ts <= end / SR):
                continue
            best = None
            for src in obj.get("src", []):
                if src.get("id", 0) == 0:
                    continue
                act = src.get("activity", 0)
                if best is None or act > best[0]:
                    best = (act, src["x"], src["y"])
            if best and best[0] > 0.15:
                cols.append(column_for_xy(best[1], best[2]))
        if not cols:
            report.append((col, face, None, 0))
            continue
        mode, count = Counter(cols).most_common(1)[0]
        report.append((col, face, mode, count))
    return report


def paint_cross(frame, scale=3):
    """Unfolded cross, same panel placement as paint_box_layout."""
    # strip: Left Front Top Right Back. Cross: back / left top right / front.
    panels = (
        (2, 1, 0),  # top, dest panel col 1 row 0
        (0, 0, 1),
        (3, 2, 1),
        (1, 1, 2),
        (4, 1, 0) if False else (4, 1, 0),
    )
    # back is panel 4 at (1, 0), top is panel 2 at (1, 1)? 
    # box_layout: top/lid strip 2 at (64, 64) which is col 1 row 1
    # left strip 0 at (0, 64) col 0 row 1
    # right strip 3 at (128, 64) col 2 row 1
    # front strip 1 at (64, 128) col 1 row 2
    # back strip 4 at (64, 0) col 1 row 0
    placements = (
        (4, 1, 0),
        (0, 0, 1),
        (2, 1, 1),
        (3, 2, 1),
        (1, 1, 2),
    )
    side = 64 * 3 * scale
    pixels = bytearray(side * side * 3)
    bg = (0x10, 0x10, 0x10)
    for i in range(0, len(pixels), 3):
        pixels[i : i + 3] = bytes(bg)
    for strip_index, dx, dy in placements:
        for y in range(64):
            for x in range(64):
                src = ((y * 320) + strip_index * 64 + x) * 3
                color = frame[src : src + 3]
                for sy in range(scale):
                    for sx in range(scale):
                        px = (dx * 64 + x) * scale + sx
                        py = (dy * 64 + y) * scale + sy
                        at = (py * side + px) * 3
                        pixels[at : at + 3] = color
    return pixels, side


def write_png(path, rgb, side):
    import zlib

    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    raw = b"".join(b"\x00" + rgb[y * side * 3 : (y + 1) * side * 3] for y in range(side))
    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", side, side, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(raw, 9))
    png += chunk(b"IEND", b"")
    Path(path).write_bytes(png)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--evidence", default="")
    parser.add_argument("--workdir", default="")
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[2]
    work = Path(args.workdir) if args.workdir else Path("/tmp/meetingbox-odas-replay")
    work.mkdir(parents=True, exist_ok=True)
    raw = work / "array.raw"
    segments = synthesize(raw)
    cfg = work / "replay.cfg"
    launch = root / "scripts" / "odas_launch.sh"
    gen = subprocess.run(
        [str(launch), "--file", str(raw), "--no-start", "--config-out", str(cfg)],
        check=False,
        capture_output=True,
        text=True,
    )
    if gen.returncode != 0:
        sys.stderr.write(gen.stderr)
        return 1
    text = cfg.read_text()
    if "card =" in text or 'type = "file"' not in text or "9002" not in text:
        sys.stderr.write("replay config did not switch the raw interface to the file\n")
        return 1

    odas = find_exe("odaslive", os.environ.get("ODASLIVE", ""))
    if not odas:
        sys.stderr.write("odaslive not found\n")
        return 1
    sst_srv = listen(9002)
    sep_srv = listen(9001)
    proc = subprocess.Popen([odas, "-c", str(cfg)], cwd=str(work), stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    try:
        sst_conn, _ = sst_srv.accept()
        sep_conn, _ = sep_srv.accept()
    except socket.timeout:
        sys.stderr.write(proc.stdout.read().decode("utf-8", "replace"))
        proc.kill()
        return 1
    sst = read_until(proc, sst_conn)
    sep = b""
    sep_conn.settimeout(0.2)
    try:
        while True:
            chunk = sep_conn.recv(1 << 16)
            if not chunk:
                break
            sep += chunk
    except socket.timeout:
        pass
    proc.wait(timeout=30)
    sst_conn.close()
    sep_conn.close()
    sst_srv.close()
    sep_srv.close()
    frames = parse_objects(sst)
    if proc.returncode != 0 or len(frames) < 10:
        sys.stderr.write("odaslive produced %d SST objects, exit %s\n" % (len(frames), proc.returncode))
        return 1
    if len(sep) < 1000:
        sys.stderr.write("separated audio on :9001 was %d bytes\n" % len(sep))
        return 1
    report = column_modes(frames, segments)
    ok = True
    for expect, face, mode, count in report:
        if mode is None or abs(mode - expect) > TOLERANCE:
            ok = False
            print("FAIL column face=%s expect=%s mode=%s n=%s" % (face, expect, mode, count))
        else:
            print("ok column face=%s expect=%s mode=%s n=%s" % (face, expect, mode, count))
    if not ok:
        return 1
    print("PASS odas_sst frames=%d sep_bytes=%d" % (len(frames), len(sep)))

    mcp = find_exe("timebox_mcp", os.environ.get("TIMEBOX_MCP", ""))
    if not mcp:
        if args.evidence:
            sys.stderr.write("timebox_mcp not found for evidence\n")
            return 1
        print("heatmap skipped (timebox_mcp not on the path)")
        return 0

    env = os.environ.copy()
    env["SDL_VIDEODRIVER"] = "dummy"
    env["TIMEBOX_STREAM_PORT"] = "0"
    host = subprocess.Popen([mcp], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env)
    captured = b""
    deadline = time.monotonic() + 20
    stream_port = None
    while time.monotonic() < deadline and stream_port is None:
        line = host.stderr.readline()
        if not line:
            time.sleep(0.02)
            continue
        captured += line
        text = captured.decode("utf-8", "replace")
        marker = "127.0.0.1:"
        at = text.find(marker)
        if at >= 0:
            digits = ""
            for ch in text[at + len(marker) :]:
                if ch.isdigit():
                    digits += ch
                elif digits:
                    break
            if digits:
                stream_port = int(digits)
    if stream_port is None:
        host.kill()
        sys.stderr.write(captured.decode("utf-8", "replace"))
        return 1

    def stream(payload):
        sock = socket.create_connection(("127.0.0.1", stream_port), 5)
        sock.sendall((json.dumps(payload) + "\n").encode("utf-8"))
        buf = b""
        while b"\n" not in buf:
            buf += sock.recv(1 << 20)
        sock.close()
        return json.loads(buf.split(b"\n", 1)[0])

    try:
        started = stream(
            {
                "op": "start",
                "kind": "talker",
                "name": "talker",
                "view": "cumulative",
                "sst_port": 9002,
                "mic_flip": True,
                "face_offset": 64,
                "focus": True,
            }
        )
        if not started.get("ok", True) and "id" not in started and "sst_port" not in started:
            # The stream start reply uses the tool result shape.
            if started.get("error"):
                raise SystemExit("talker start failed: %s" % started)
        # Give the listener a moment to bind.
        time.sleep(0.3)
        client = socket.create_connection(("127.0.0.1", 9002), 5)
        # Objects are concatenated. Send them in order with a short pause so
        # the cumulative bars build for the recording.
        parts = []
        text = sst.decode("utf-8", "replace")
        dec = json.JSONDecoder()
        i = 0
        while True:
            j = text.find("{", i)
            if j < 0:
                break
            try:
                obj, end = dec.raw_decode(text, j)
            except json.JSONDecodeError:
                break
            parts.append(text[j:end].encode("utf-8"))
            i = end
        shots = []
        step = max(1, len(parts) // 12)
        for n, part in enumerate(parts):
            client.sendall(part)
            if args.evidence and n % step == 0:
                time.sleep(0.04)
                snap = stream({"op": "snapshot", "name": "talker"})
                if snap.get("frame_base64"):
                    import base64

                    shots.append(base64.b64decode(snap["frame_base64"]))
        client.close()
        time.sleep(0.2)
        import base64

        snap = stream({"op": "snapshot", "name": "talker"})
        final = base64.b64decode(snap["frame_base64"])
        if len(final) != 320 * 64 * 3:
            raise SystemExit("snapshot is %d bytes" % len(final))
        for expect, face, mode, count in report:
            x = strip_x(mode)
            # A hot column is not black. Sample the middle row.
            px = final[(32 * 320 + x) * 3 : (32 * 320 + x) * 3 + 3]
            lit = px != b"\x00\x00\x00"
            print("%s heatmap face=%s strip_x=%s rgb=%s" % ("ok" if lit else "FAIL", face, x, px.hex()))
            if not lit:
                ok = False
        if args.evidence:
            ev = Path(args.evidence)
            ev.mkdir(parents=True, exist_ok=True)
            rgb, side = paint_cross(final, 3)
            write_png(ev / "odas_heatmap_final.png", rgb, side)
            # One still per aimed wall, from the frames we kept.
            if shots:
                for label, shot in (("early", shots[0]), ("mid", shots[len(shots) // 2])):
                    rgb, side = paint_cross(shot, 3)
                    write_png(ev / ("odas_heatmap_%s.png" % label), rgb, side)
                # ppm sequence for ffmpeg
                seq = ev / "frames"
                seq.mkdir(exist_ok=True)
                for i, shot in enumerate(shots):
                    rgb, side = paint_cross(shot, 3)
                    ppm = seq / ("f%02d.ppm" % i)
                    with ppm.open("wb") as handle:
                        handle.write(b"P6\n%d %d\n255\n" % (side, side))
                        handle.write(rgb)
                print("evidence_frames=%d side=%d" % (len(shots), side))
        if not ok:
            return 1
        print("PASS odas_heatmap")
        return 0
    finally:
        host.stdin.close()
        host.terminate()
        try:
            host.wait(timeout=3)
        except subprocess.TimeoutExpired:
            host.kill()


if __name__ == "__main__":
    sys.exit(main())
