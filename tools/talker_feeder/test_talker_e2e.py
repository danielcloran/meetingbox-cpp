#!/usr/bin/env python3
"""End to end: timebox_mcp, a talker on port 9002, and the synthetic feeder.

The frames are the meeting in talker_feeder.py, played through the handoff
from the first speaker to the second. Nothing here is a microphone or
odaslive. The host process is the Bazel-built //src:timebox_mcp.
"""

import base64
import json
import os
import re
import socket
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import talker_feeder  # noqa: E402


def find_binary():
    names = []
    runfiles = os.environ.get("RUNFILES_DIR", "")
    srcdir = os.environ.get("TEST_SRCDIR", "")
    for root in (runfiles, srcdir):
        if not root:
            continue
        for workspace in ("meetingbox", "_main"):
            names.append(Path(root) / workspace / "src" / "timebox_mcp")
    here = Path(__file__).resolve()
    names.append(here.parents[2] / "src" / "timebox_mcp")
    names.append(here.parents[2] / "bazel-bin" / "src" / "timebox_mcp")
    for path in names:
        if path.is_file() and os.access(path, os.X_OK):
            return path
    raise SystemExit("timebox_mcp not found:\n" + "\n".join(str(p) for p in names))


def stream_call(port, payload, timeout=5):
    sock = socket.create_connection(("127.0.0.1", port), timeout)
    try:
        sock.sendall((json.dumps(payload) + "\n").encode("utf-8"))
        buf = b""
        while b"\n" not in buf:
            chunk = sock.recv(1 << 20)
            if not chunk:
                break
            buf += chunk
    finally:
        sock.close()
    return json.loads(buf.split(b"\n", 1)[0].decode("utf-8"))


class Host:
    def __init__(self, binary):
        env = os.environ.copy()
        env["SDL_VIDEODRIVER"] = "dummy"
        env["TIMEBOX_STREAM_PORT"] = "0"
        env.pop("TIMEBOX_WINDOW", None)
        self.proc = subprocess.Popen(
            [str(binary)],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            env=env,
        )
        self.port = self._read_port()

    def _read_port(self):
        # The present thread and the stream log both write stderr, so the
        # port line can be split by the SDL init text. Wait until the digits
        # are followed by a non-digit.
        captured = b""
        deadline = time.monotonic() + 20
        while time.monotonic() < deadline:
            if self.proc.poll() is not None:
                err = captured + self.proc.stderr.read()
                raise SystemExit(
                    "timebox_mcp exited %s\n%s" % (self.proc.returncode, err.decode("utf-8", "replace"))
                )
            line = self.proc.stderr.readline()
            if not line:
                time.sleep(0.02)
                continue
            captured += line
            text = captured.decode("utf-8", "replace")
            match = re.search(r"127\.0\.0\.1:(\d+)\D", text)
            if match:
                return int(match.group(1))
        raise SystemExit("stream port was not announced:\n" + captured.decode("utf-8", "replace"))

    def close(self):
        if self.proc.poll() is None:
            try:
                self.proc.stdin.close()
            except Exception:
                pass
            try:
                self.proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait(timeout=5)


def pixel(frame, x, y, width=320):
    i = (y * width + x) * 3
    return frame[i], frame[i + 1], frame[i + 2]


def column_green(frame, x):
    return all(pixel(frame, x, y) == (0, 255, 0) for y in (0, 31, 63))


def column_heat(frame, x):
    """Full-height heat that is not the live green line and not black."""
    colors = [pixel(frame, x, y) for y in (0, 31, 63)]
    if any(color == (0, 0, 0) or color == (0, 255, 0) for color in colors):
        return False
    return len(set(colors)) == 1


def lid_black(frame):
    for x in range(128, 192):
        for y in (0, 33, 63):
            if pixel(frame, x, y) != (0, 0, 0):
                return False
    return True


def snapshot(port):
    reply = stream_call(port, {"op": "snapshot", "name": "talker"})
    if not reply.get("ok"):
        raise SystemExit("snapshot failed: %s" % reply)
    raw = base64.b64decode(reply["frame_base64"])
    if len(raw) != 320 * 64 * 3:
        raise SystemExit("frame is %d bytes" % len(raw))
    return raw


def snapshot_until(port, predicate, timeout=4):
    deadline = time.monotonic() + timeout
    last = None
    while time.monotonic() < deadline:
        last = snapshot(port)
        if predicate(last):
            return last
        time.sleep(0.05)
    return last


def main():
    binary = find_binary()
    host = Host(binary)
    failures = []

    def check(cond, message):
        if not cond:
            failures.append(message)
            print("FAIL", message, file=sys.stderr)
        else:
            print("ok", message, file=sys.stderr)

    ada = talker_feeder.SPEAKERS[0]
    ben = talker_feeder.SPEAKERS[1]
    ada_col = talker_feeder.column_for_xy(ada["x"], ada["y"])
    ben_col = talker_feeder.column_for_xy(ben["x"], ben["y"])
    ada_x = ada_col if ada_col < 128 else ada_col + 64
    ben_x = ben_col if ben_col < 128 else ben_col + 64

    try:
        started = talker_feeder.start_talker(host.port, "cumulative", 250, True, 64, 9002)
        check(started.get("indefinite") is True, "talker is indefinite")
        check(started.get("view") == "cumulative", "starts on the cumulative view")
        check(int(started.get("sst_port")) == 9002, "listens on ODAS SST port 9002")
        talker_id = int(started["id"])

        # First four seconds: ada, then ben. Chunked writes split objects.
        count = talker_feeder.send_meeting(9002, hz=10, chunk=17, hold=0.15, until=4.0)
        check(count > 20, "feeder wrote the opening of the meeting (%d frames)" % count)

        cumulative = snapshot_until(
            host.port,
            lambda raw: column_green(raw, ben_x) and column_heat(raw, ada_x) and lid_black(raw),
        )
        check(cumulative is not None and column_green(cumulative, ben_x), "ben's column is the green line")
        check(cumulative is not None and column_heat(cumulative, ada_x), "ada's column kept the heat")
        check(cumulative is not None and lid_black(cumulative), "cumulative view leaves the lid black")

        listed = stream_call(host.port, {"op": "list"})
        check(listed.get("process_count") == 1, "the meeting did not add a process")
        check(int(listed["processes"][0]["id"]) == talker_id, "the talker kept its id")
        check(listed["processes"][0].get("indefinite") is True, "still indefinite after the meeting")

        switched = stream_call(
            host.port, {"op": "set_params", "process_id": talker_id, "view": "timeline"}
        )
        check(switched.get("ok") is True and switched.get("view") == "timeline", "view switches to timeline")

        def timeline_ok(raw):
            if not lid_black(raw):
                return False
            if pixel(raw, ada_x, 0) != (0, 0, 0) or pixel(raw, ben_x, 0) != (0, 0, 0):
                return False
            if pixel(raw, ben_x, 63) == (0, 0, 0):
                return False
            return any(pixel(raw, ada_x, y) != (0, 0, 0) for y in range(0, 63))

        timeline = snapshot_until(host.port, timeline_ok, timeout=3)
        check(timeline is not None and timeline_ok(timeline), "timeline shows ada then ben, lid black")

        rejected = stream_call(
            host.port, {"op": "set_params", "process_id": talker_id, "loop": False}
        )
        check(rejected.get("ok") is False and "expiry" in rejected.get("error", ""), "no expiry")

        stopped = stream_call(host.port, {"op": "stop", "name": "talker"})
        check(
            stopped.get("ok") is True and int(stopped.get("stopped_id", 0)) == talker_id,
            "stop by name",
        )
        empty = stream_call(host.port, {"op": "list"})
        check(empty.get("process_count") == 0, "the slot is free")
        time.sleep(0.4)
        still = stream_call(host.port, {"op": "list"})
        check(still.get("process_count") == 0, "stop does not restart the talker")
        again = stream_call(host.port, {"op": "stop", "name": "talker"})
        check(again.get("ok") is False, "a second stop is an error")
    finally:
        host.close()

    if failures:
        print("%d e2e checks failed" % len(failures), file=sys.stderr)
        return 1
    print("PASS talker feeder e2e")
    return 0


if __name__ == "__main__":
    sys.exit(main())
