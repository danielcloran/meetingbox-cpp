#!/usr/bin/env python3
"""Synthetic ODAS SST feeder for the talker heatmap.

Connects to 127.0.0.1:9002 (the SST port in respeaker_usb_4_mic_array.cfg)
and writes a short multi-speaker meeting. The x/y values are chosen so the
default calibration (mic upside down, face offset 64) lands each speaker
in the middle of a different wall. This is not a ReSpeaker and it does not
run odaslive.

ODAS concatenates JSON objects and a read can split one. --chunk sends each
object in small writes so the host parser sees that stream.
"""

import argparse
import json
import math
import socket
import sys
import time

# Same pi constant as talkerTrackerProcess.cc and timebox/talker.hpp.
PI = 3.14159265

# 3-decimal coordinates. column_for_xy puts these on left, front, right, back.
SPEAKERS = (
    {"id": 1, "name": "ada", "x": -0.730, "y": -0.683, "z": 0.100, "face": "left"},
    {"id": 2, "name": "ben", "x": -0.696, "y": 0.718, "z": 0.100, "face": "front"},
    {"id": 3, "name": "chi", "x": 0.719, "y": 0.695, "z": 0.100, "face": "right"},
    {"id": 4, "name": "dee", "x": 0.683, "y": -0.730, "z": 0.100, "face": "back"},
)

# (start_s, end_s, speaker ids). Overlaps are two turns that share the clock.
MEETING = (
    (0.0, 3.0, (1,)),
    (3.0, 5.5, (2,)),
    (5.0, 7.0, (1, 3)),
    (7.5, 9.0, (4,)),
    (9.0, 12.0, (3, 4)),
)


def column_for_xy(x, y, columns=256, mic_flip=True, face_offset=64):
    """Match talker::column_for_xy, including the 2020 integer truncation."""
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
    mod = (column - face_offset) % columns
    if mod < 0:
        mod += columns
    return mod


def _by_id(speaker_id):
    for speaker in SPEAKERS:
        if speaker["id"] == speaker_id:
            return speaker
    raise KeyError(speaker_id)


def activity_at(turn_start, turn_end, now):
    """Rise and fall inside a turn so a held note is hotter than the edges."""
    span = turn_end - turn_start
    if span <= 0:
        return 0.0
    u = (now - turn_start) / span
    if u < 0 or u > 1:
        return 0.0
    return 0.35 + 0.65 * math.sin(math.pi * u)


def meeting_frames(hz=10, meeting=MEETING):
    """Yield ODAS-shaped JSON objects, one per hop, through the meeting."""
    if hz <= 0:
        raise ValueError("hz must be positive")
    end = max(turn[1] for turn in meeting)
    step = 1.0 / float(hz)
    timestamp = 1
    now = 0.0
    # Include the last hop at `end` so the closing speakers stay live.
    while now <= end + 1e-9:
        active = []
        for start, stop, ids in meeting:
            level = activity_at(start, stop, now)
            if level <= 0:
                continue
            for speaker_id in ids:
                speaker = _by_id(speaker_id)
                active.append(
                    {
                        "id": speaker["id"],
                        "tag": "dynamic",
                        "x": speaker["x"],
                        "y": speaker["y"],
                        "z": speaker["z"],
                        "activity": round(level, 3),
                    }
                )
        while len(active) < 4:
            active.append(
                {"id": 0, "tag": "", "x": 0.0, "y": 0.0, "z": 0.0, "activity": 0.0}
            )
        lines = []
        for source in active[:4]:
            lines.append(
                '        {{ "id": {id}, "tag": "{tag}", "x": {x:.3f}, "y": {y:.3f}, '
                '"z": {z:.3f}, "activity": {activity:.3f} }}'.format(**source)
            )
        text = (
            "{\n"
            '    "timeStamp": %d,\n'
            '    "src": [\n%s\n'
            "    ]\n"
            "}"
        ) % (timestamp, ",\n".join(lines))
        yield now, text
        timestamp += 1
        now += step


def stream_call(port, payload, timeout=5.0):
    """One newline JSON request on the host stream. Returns the parsed reply."""
    sock = socket.create_connection(("127.0.0.1", port), timeout)
    try:
        sock.sendall((json.dumps(payload) + "\n").encode("utf-8"))
        buf = b""
        while b"\n" not in buf:
            chunk = sock.recv(65536)
            if not chunk:
                break
            buf += chunk
    finally:
        sock.close()
    line = buf.split(b"\n", 1)[0]
    return json.loads(line.decode("utf-8"))


def start_talker(stream_port, view, row_ms, mic_flip, face_offset, sst_port):
    reply = stream_call(
        stream_port,
        {
            "op": "start",
            "kind": "talker",
            "name": "talker",
            "view": view,
            "row_ms": row_ms,
            "mic_flip": mic_flip,
            "face_offset": face_offset,
            "sst_port": sst_port,
            "focus": True,
        },
    )
    if not reply.get("ok"):
        raise SystemExit("start talker failed: %s" % reply.get("error", reply))
    return reply


def send_meeting(port, hz, chunk, hold, until=None):
    """Write the meeting. chunk 0 sends each object whole.

    until stops early, in meeting seconds. None plays all 12 seconds.
    """
    sock = socket.create_connection(("127.0.0.1", port), 5)
    try:
        sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        started = time.monotonic()
        count = 0
        for at, text in meeting_frames(hz):
            if until is not None and at > until:
                break
            target = started + at
            delay = target - time.monotonic()
            if delay > 0:
                time.sleep(delay)
            payload = text.encode("utf-8")
            if chunk <= 0 or chunk >= len(payload):
                sock.sendall(payload)
            else:
                for i in range(0, len(payload), chunk):
                    sock.sendall(payload[i : i + chunk])
            count += 1
        if hold > 0:
            time.sleep(hold)
    finally:
        sock.close()
    return count


def main(argv):
    parser = argparse.ArgumentParser(description="Feed a synthetic meeting as ODAS SST JSON")
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=9002, help="SST port (ODAS default 9002)")
    parser.add_argument("--stream-port", type=int, default=0, help="Host stream port, with --start")
    parser.add_argument("--start", action="store_true", help="Start the talker process first")
    parser.add_argument("--view", default="cumulative", choices=("cumulative", "timeline"))
    parser.add_argument("--row-ms", type=int, default=200)
    parser.add_argument("--mic-flip", dest="mic_flip", action="store_true", default=True)
    parser.add_argument("--no-mic-flip", dest="mic_flip", action="store_false")
    parser.add_argument("--face-offset", type=int, default=64)
    parser.add_argument("--sst-port", type=int, default=9002)
    parser.add_argument("--hz", type=float, default=10)
    parser.add_argument("--chunk", type=int, default=128, help="Bytes per write. 0 sends a whole object")
    parser.add_argument("--hold", type=float, default=0.4, help="Keep the socket open after the last frame")
    args = parser.parse_args(argv)
    if args.start:
        if args.stream_port <= 0:
            raise SystemExit("--start needs --stream-port")
        started = start_talker(
            args.stream_port, args.view, args.row_ms, args.mic_flip, args.face_offset, args.sst_port
        )
        print(
            "started talker id=%s view=%s sst_port=%s"
            % (started.get("id"), started.get("view"), started.get("sst_port")),
            file=sys.stderr,
        )
        args.port = int(started.get("sst_port", args.port))
    # Give a fresh listen a moment before the first connect.
    deadline = time.monotonic() + 2
    last_error = None
    while time.monotonic() < deadline:
        try:
            count = send_meeting(args.port, args.hz, args.chunk, args.hold)
            print("sent %d sst frames to 127.0.0.1:%d" % (count, args.port), file=sys.stderr)
            return 0
        except (ConnectionRefusedError, ConnectionResetError, OSError) as exc:
            last_error = exc
            time.sleep(0.05)
    raise SystemExit("could not send SST to port %d: %s" % (args.port, last_error))


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
