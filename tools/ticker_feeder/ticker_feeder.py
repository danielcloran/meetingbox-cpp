#!/usr/bin/env python3
"""Long-running NYSE tape for the TimeBox host.

The feeder uploads one strip and starts an indefinite process named
"ticker". After that it sends only update_text and set_params. The process
stays until ``timebox_stop ticker`` or ``ticker_feeder.py stop``. A missing
process is created again, unless that stop file is set.

Quote source, no API key: Yahoo Finance chart v8.

    https://query1.finance.yahoo.com/v8/finance/chart/SYMBOL?interval=1d&range=5d

``regularMarketPrice`` and ``regularMarketChangePercent`` are the fields.
If query1 fails, the same path is tried on query2.finance.yahoo.com. If
both fail, the last good prices stay up and the next poll waits longer.
Stooq's public CSV returned HTTP 404, and Yahoo's v7 quote URL returned
HTTP 401, so those are not used.

Polls happen on weekdays 09:30–16:00 America/New_York, every 15–60 seconds.
Outside that window the status cell is CLOSE and the network is left alone
after the first sample. Weekday holidays are not a separate calendar.
``--source sim`` and ``--source replay`` still emit samples while the
clock says CLOSE, so a closed market can show a price edit.
"""

from __future__ import annotations

import argparse
import base64
import json
import os
import signal
import socket
import sys
import threading
import time
import urllib.error
import urllib.request
from dataclasses import dataclass, field
from datetime import datetime, timedelta, timezone
from pathlib import Path

HEIGHT = 64
LEAD = 320
TEXT_Y = 24
FONT_W = 8
SYM_CHARS = 5
PRICE_CHARS = 8
PCT_CHARS = 8
GAP_CHARS = 4
STATUS_CHARS = 5

AMBER = (255, 170, 0)
WHITE = (230, 230, 230)
GREEN = (0, 230, 60)
RED = (255, 40, 40)
DIM = (90, 55, 0)
OPEN_TINT = (255, 255, 255)
CLOSE_TINT = (180, 140, 60)

YAHOO_HOSTS = ("query1.finance.yahoo.com", "query2.finance.yahoo.com")
USER_AGENT = "meetingbox-ticker/1.0"
PROCESS_NAME = "ticker"


class HostError(RuntimeError):
    pass


class QuoteError(RuntimeError):
    pass


def log(message: str) -> None:
    print(f"ticker_feeder: {message}", file=sys.stderr, flush=True)


def state_dir() -> Path:
    return Path.home() / ".local" / "state" / "meetingbox"


def default_stop_file() -> Path:
    override = os.environ.get("TICKER_STOP_FILE")
    if override:
        return Path(override)
    return state_dir() / "ticker.stopped"


def default_status_file() -> Path:
    override = os.environ.get("TICKER_STATUS_FILE")
    if override:
        return Path(override)
    return state_dir() / "ticker-status.json"


def repo_root() -> Path:
    return Path(__file__).resolve().parents[2]


def load_seed(path: Path | None = None) -> list[dict]:
    quote_path = path or (repo_root() / "examples" / "nyse_quotes.json")
    raw = json.loads(quote_path.read_text())
    return [
        {"sym": str(item["sym"]).upper(), "price": float(item["price"]), "pct": float(item["pct"])}
        for item in raw
    ]


def nth_sunday(year: int, month: int, n: int) -> int:
    first = datetime(year, month, 1, tzinfo=timezone.utc)
    offset = (6 - first.weekday()) % 7
    return 1 + offset + (n - 1) * 7


def is_edt(moment: datetime) -> bool:
    """US daylight time, second Sunday in March 07:00 UTC through first Sunday in November 06:00 UTC."""
    utc = moment.astimezone(timezone.utc)
    start = datetime(utc.year, 3, nth_sunday(utc.year, 3, 2), 7, 0, tzinfo=timezone.utc)
    end = datetime(utc.year, 11, nth_sunday(utc.year, 11, 1), 6, 0, tzinfo=timezone.utc)
    return start <= utc < end


def eastern_fallback(moment: datetime) -> datetime:
    utc = moment.astimezone(timezone.utc)
    offset = timedelta(hours=-4 if is_edt(utc) else -5)
    return (utc + offset).replace(tzinfo=timezone.utc)


def eastern(moment: datetime) -> datetime:
    utc = moment.astimezone(timezone.utc)
    try:
        from zoneinfo import ZoneInfo

        return utc.astimezone(ZoneInfo("America/New_York"))
    except Exception:
        shifted = eastern_fallback(utc)
        return shifted


def market_open(moment: datetime) -> bool:
    """Weekdays 09:30 inclusive through 16:00 exclusive, America/New_York."""
    local = eastern(moment)
    if local.weekday() >= 5:
        return False
    minutes = local.hour * 60 + local.minute
    return (9 * 60 + 30) <= minutes < (16 * 60)


def backoff_seconds(failures: int, interval: float) -> float:
    if failures <= 0:
        return float(interval)
    shift = min(failures - 1, 6)
    return float(min(interval * (2**shift), 300))


def format_price(price: float) -> str:
    text = f"{price:8.2f}"
    if len(text) > PRICE_CHARS:
        text = f"{price:.0f}"
    return text[:PRICE_CHARS].rjust(PRICE_CHARS)


def format_pct(pct: float) -> str:
    arrow = "▲" if pct >= 0 else "▼"
    text = f"{arrow}{abs(pct):5.1f}%"
    return text[:PCT_CHARS].ljust(PCT_CHARS)


def format_symbol(symbol: str) -> str:
    return symbol.upper()[:SYM_CHARS].ljust(SYM_CHARS)


def status_text(is_open: bool) -> str:
    return "OPEN " if is_open else "CLOSE"


@dataclass
class Field:
    key: str
    x: int
    y: int
    chars: int
    text: str
    color: tuple


@dataclass
class Plan:
    width: int
    strip: bytes
    symbols: list[str]
    slots: dict


def _put(buf: bytearray, width: int, x: int, y: int, rgb: tuple) -> None:
    if x < 0 or y < 0 or x >= width or y >= HEIGHT:
        return
    index = (y * width + x) * 3
    buf[index] = rgb[0]
    buf[index + 1] = rgb[1]
    buf[index + 2] = rgb[2]


def render_strip(width: int) -> bytes:
    buf = bytearray(width * HEIGHT * 3)
    for x in range(0, width, 4):
        _put(buf, width, x, 3, DIM)
        if x + 2 < width:
            _put(buf, width, x + 2, HEIGHT - 4, DIM)
    for x in range(width):
        _put(buf, width, x, 6, DIM)
        _put(buf, width, x, HEIGHT - 7, DIM)
    return bytes(buf)


def build_plan(symbols: list[str]) -> Plan:
    names = [symbol.upper() for symbol in symbols]
    quote_chars = SYM_CHARS + 1 + PRICE_CHARS + 1 + PCT_CHARS + GAP_CHARS
    body_chars = STATUS_CHARS + GAP_CHARS + quote_chars * len(names)
    width = LEAD + body_chars * FONT_W + LEAD
    slots = {"status": {"x": LEAD, "chars": STATUS_CHARS}}
    cursor = LEAD + (STATUS_CHARS + GAP_CHARS) * FONT_W
    for symbol in names:
        slots[symbol] = {
            "sym_x": cursor,
            "price_x": cursor + (SYM_CHARS + 1) * FONT_W,
            "pct_x": cursor + (SYM_CHARS + 1 + PRICE_CHARS + 1) * FONT_W,
        }
        cursor += quote_chars * FONT_W
    return Plan(width=width, strip=render_strip(width), symbols=names, slots=slots)


def fields_for(plan: Plan, quotes: list[dict], is_open: bool) -> dict[str, Field]:
    by_symbol = {quote["sym"].upper(): quote for quote in quotes}
    fields = {
        "status": Field(
            "status",
            plan.slots["status"]["x"],
            TEXT_Y,
            STATUS_CHARS,
            status_text(is_open),
            GREEN if is_open else AMBER,
        )
    }
    for symbol in plan.symbols:
        quote = by_symbol.get(symbol)
        if quote is None:
            continue
        slot = plan.slots[symbol]
        pct = float(quote["pct"])
        fields[f"{symbol}:sym"] = Field(
            f"{symbol}:sym", slot["sym_x"], TEXT_Y, SYM_CHARS, format_symbol(symbol), AMBER
        )
        fields[f"{symbol}:price"] = Field(
            f"{symbol}:price",
            slot["price_x"],
            TEXT_Y,
            PRICE_CHARS,
            format_price(float(quote["price"])),
            WHITE,
        )
        fields[f"{symbol}:pct"] = Field(
            f"{symbol}:pct",
            slot["pct_x"],
            TEXT_Y,
            PCT_CHARS,
            format_pct(pct),
            GREEN if pct >= 0 else RED,
        )
    return fields


def tint_for(is_open: bool) -> tuple:
    return OPEN_TINT if is_open else CLOSE_TINT


def diff_ops(process_id: int, previous: dict[str, Field], previous_tint, fields: dict[str, Field], tint: tuple) -> list[dict]:
    ops = []
    if previous_tint != tint:
        ops.append(
            {
                "op": "set_params",
                "process_id": process_id,
                "color": {"r": tint[0], "g": tint[1], "b": tint[2]},
            }
        )
    for key, cell in fields.items():
        old = previous.get(key)
        if old is not None and old.text == cell.text and old.color == cell.color:
            continue
        ops.append(
            {
                "op": "update_text",
                "process_id": process_id,
                "x": cell.x,
                "y": cell.y,
                "text": cell.text,
                "box_w": cell.chars * FONT_W,
                "r": cell.color[0],
                "g": cell.color[1],
                "b": cell.color[2],
                "bg_r": 0,
                "bg_g": 0,
                "bg_b": 0,
            }
        )
    return ops


def parse_yahoo_chart(body: bytes, symbol: str) -> dict:
    try:
        payload = json.loads(body.decode("utf-8"))
        result = payload["chart"]["result"]
        if not result:
            raise QuoteError(f"{symbol}: empty chart")
        meta = result[0]["meta"]
        price = float(meta["regularMarketPrice"])
    except (KeyError, TypeError, ValueError, json.JSONDecodeError) as exc:
        raise QuoteError(f"{symbol}: {exc}") from exc
    if meta.get("regularMarketChangePercent") is not None:
        pct = float(meta["regularMarketChangePercent"])
    else:
        prev = float(meta.get("chartPreviousClose") or 0)
        pct = ((price - prev) / prev * 100.0) if prev else 0.0
    return {"sym": symbol.upper(), "price": price, "pct": pct}


def yahoo_url(host: str, symbol: str) -> str:
    return f"https://{host}/v8/finance/chart/{symbol}?interval=1d&range=5d"


def default_opener(url: str, timeout: float = 8) -> bytes:
    request = urllib.request.Request(url, headers={"User-Agent": USER_AGENT})
    try:
        with urllib.request.urlopen(request, timeout=timeout) as response:
            return response.read()
    except urllib.error.URLError as exc:
        raise QuoteError(str(exc)) from exc


def fetch_symbol(symbol: str, opener, hosts=YAHOO_HOSTS) -> dict:
    errors = []
    for host in hosts:
        url = yahoo_url(host, symbol)
        try:
            return parse_yahoo_chart(opener(url), symbol)
        except Exception as exc:  # noqa: BLE001 - keep the last good value on any source failure
            errors.append(f"{host}: {exc}")
    raise QuoteError(f"{symbol}: " + "; ".join(errors))


def fetch_quotes(symbols: list[str], previous: list[dict], opener=default_opener, hosts=YAHOO_HOSTS) -> tuple[list[dict], int]:
    prior = {quote["sym"].upper(): quote for quote in previous}
    merged = []
    failed = 0
    hard = []
    for symbol in symbols:
        try:
            merged.append(fetch_symbol(symbol, opener, hosts))
        except QuoteError as exc:
            failed += 1
            if symbol in prior:
                merged.append(prior[symbol])
            else:
                hard.append(str(exc))
    if hard:
        raise QuoteError("; ".join(hard))
    if failed == len(symbols) and symbols:
        raise QuoteError("every symbol failed")
    return merged, failed


class SimSource:
    """Deterministic stand-in. Each fetch moves the first price."""

    def __init__(self, seed: list[dict]):
        self.seed = [dict(quote) for quote in seed]
        self.n = 0

    def fetch(self, symbols: list[str], previous: list[dict]) -> tuple[list[dict], int]:
        del previous
        self.n += 1
        out = []
        for index, quote in enumerate(self.seed):
            if quote["sym"] not in symbols:
                continue
            price = quote["price"] + (0.42 * self.n if index == 0 else 0)
            pct = quote["pct"] + (0.1 * self.n if index == 0 else 0)
            out.append({"sym": quote["sym"], "price": price, "pct": pct})
        return out, 0


class ReplaySource:
    def __init__(self, frames: list[list[dict]]):
        if not frames:
            raise QuoteError("replay has no frames")
        self.frames = frames
        self.index = 0

    def fetch(self, symbols: list[str], previous: list[dict]) -> tuple[list[dict], int]:
        del previous
        frame = self.frames[min(self.index, len(self.frames) - 1)]
        self.index += 1
        wanted = set(symbols)
        return [dict(quote) for quote in frame if quote["sym"] in wanted], 0


def load_replay(path: Path) -> list[list[dict]]:
    raw = json.loads(path.read_text())
    if isinstance(raw, dict):
        raw = raw.get("frames") or raw.get("quotes")
    if raw and isinstance(raw[0], dict):
        raw = [raw]
    frames = []
    for frame in raw:
        frames.append(
            [
                {"sym": str(item["sym"]).upper(), "price": float(item["price"]), "pct": float(item["pct"])}
                for item in frame
            ]
        )
    return frames


def should_poll(source_name: str, is_open: bool, have_network_sample: bool) -> bool:
    if source_name in ("sim", "replay"):
        return True
    if not have_network_sample:
        return True
    return is_open


@dataclass
class TickerState:
    process_id: int = 0
    uploads: int = 0
    fields: dict = field(default_factory=dict)
    tint: tuple | None = None
    quotes: list = field(default_factory=list)
    have_network_sample: bool = False
    session_open: bool = False
    last_error: str = ""


class StreamClient:
    def __init__(self, port: int, timeout: float = 10):
        self.port = port
        self.timeout = timeout
        self.ops: list[str] = []

    def call(self, payload: dict) -> dict:
        self.ops.append(payload.get("op", ""))
        data = json.dumps(payload, separators=(",", ":")).encode() + b"\n"
        try:
            with socket.create_connection(("127.0.0.1", self.port), timeout=self.timeout) as sock:
                sock.settimeout(self.timeout)
                sock.sendall(data)
                buf = b""
                while b"\n" not in buf:
                    chunk = sock.recv(65536)
                    if not chunk:
                        break
                    buf += chunk
                    if len(buf) > 8_000_000:
                        raise HostError("response too large")
        except OSError as exc:
            raise HostError(str(exc)) from exc
        if not buf:
            raise HostError("empty response")
        try:
            reply = json.loads(buf.split(b"\n", 1)[0].decode("utf-8"))
        except json.JSONDecodeError as exc:
            raise HostError("bad response") from exc
        if not reply.get("ok", False):
            raise HostError(str(reply.get("error") or "host error"))
        return reply


def find_ticker(listing: dict) -> dict | None:
    for process in listing.get("processes") or []:
        if process.get("name") == PROCESS_NAME:
            return process
    return None


def stop_requested(path: Path) -> bool:
    return path.exists()


def write_stop_file(path: Path) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text("stopped\n")


def clear_stop_file(path: Path) -> None:
    try:
        path.unlink()
    except FileNotFoundError:
        pass


def adopt_or_create(host: StreamClient, plan: Plan, state: TickerState, stop_file: Path, speed: float) -> TickerState | None:
    if stop_requested(stop_file):
        return None
    listing = host.call({"op": "list"})
    existing = find_ticker(listing)
    if (
        existing
        and existing.get("kind") == "tape"
        and existing.get("indefinite")
        and existing.get("content_width") == plan.width
    ):
        state.process_id = int(existing["id"])
        return state
    if existing:
        host.call({"op": "stop", "name": PROCESS_NAME})
    if stop_requested(stop_file):
        return None
    created = host.call(
        {
            "op": "start",
            "kind": "tape",
            "name": PROCESS_NAME,
            "indefinite": True,
            "loop": True,
            "speed_px_s": speed,
            "direction": "left",
            "focus": True,
        }
    )
    encoded = base64.b64encode(plan.strip).decode("ascii")
    uploaded = host.call(
        {
            "op": "upload",
            "process_id": int(created["id"]),
            "offset": 0,
            "total_bytes": len(plan.strip),
            "width": plan.width,
            "data_base64": encoded,
        }
    )
    if not uploaded.get("complete"):
        raise HostError("strip upload did not complete")
    state.process_id = int(created["id"])
    state.uploads += 1
    state.fields = {}
    state.tint = None
    return state


def push_state(host: StreamClient, plan: Plan, state: TickerState, moment: datetime) -> TickerState:
    is_open = market_open(moment)
    fields = fields_for(plan, state.quotes, is_open)
    tint = tint_for(is_open)
    for op in diff_ops(state.process_id, state.fields, state.tint, fields, tint):
        if op["op"] not in ("update_text", "set_params"):
            raise HostError("price update tried to " + op["op"])
        host.call(op)
    state.fields = fields
    state.tint = tint
    state.session_open = is_open
    return state


def apply_source(source_name: str, source, symbols: list[str], state: TickerState) -> None:
    quotes, failed = source.fetch(symbols, state.quotes)
    state.quotes = quotes
    if failed:
        state.last_error = f"{failed} symbol(s) kept their last price"
        raise QuoteError(state.last_error)
    state.last_error = ""
    if source_name == "yahoo":
        state.have_network_sample = True


def write_status(path: Path, payload: dict) -> None:
    try:
        path.parent.mkdir(parents=True, exist_ok=True)
        tmp = path.with_suffix(path.suffix + ".tmp")
        tmp.write_text(json.dumps(payload, indent=2) + "\n")
        tmp.replace(path)
    except OSError as exc:
        log(f"status file: {exc}")


def _inject_quotes(path: Path) -> list[dict]:
    raw = json.loads(path.read_text())
    if isinstance(raw, dict):
        raw = raw.get("quotes", [])
    return [
        {"sym": str(item["sym"]).upper(), "price": float(item["price"]), "pct": float(item["pct"])}
        for item in raw
    ]


class SpawnedHost:
    def __init__(self, binary: Path, port: int):
        env = os.environ.copy()
        env["TIMEBOX_STREAM_PORT"] = str(port)
        env.setdefault("SDL_VIDEODRIVER", "dummy")
        self.proc = __import__("subprocess").Popen(
            [str(binary)],
            stdin=__import__("subprocess").PIPE,
            stdout=__import__("subprocess").PIPE,
            stderr=__import__("subprocess").PIPE,
            env=env,
        )
        self.stderr_tail: list[str] = []
        self._lock = threading.Lock()
        threading.Thread(target=self._drain, args=(self.proc.stdout, False), daemon=True).start()
        threading.Thread(target=self._drain, args=(self.proc.stderr, True), daemon=True).start()

    def _drain(self, pipe, keep: bool) -> None:
        for line in iter(pipe.readline, b""):
            text = line.decode("utf-8", "replace").rstrip()
            if keep:
                with self._lock:
                    self.stderr_tail.append(text)
                    del self.stderr_tail[:-20]

    def exited(self) -> bool:
        return self.proc.poll() is not None

    def close_stdin(self) -> None:
        if self.proc.stdin:
            self.proc.stdin.close()


def wait_for_stream(client: StreamClient, timeout: float = 10) -> None:
    deadline = time.monotonic() + timeout
    last = "stream did not answer"
    while time.monotonic() < deadline:
        try:
            client.call({"op": "ping"})
            return
        except HostError as exc:
            last = str(exc)
            time.sleep(0.05)
    raise HostError(last)


def sleep_until(seconds: float, stop_file: Path, inject: Path | None, inject_mtime: float) -> tuple[bool, float]:
    """Return (stopped, inject_mtime). Wakes early when the stop file or inject file changes."""
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        if stop_requested(stop_file):
            return True, inject_mtime
        if inject is not None and inject.is_file():
            mtime = inject.stat().st_mtime
            if mtime != inject_mtime:
                return False, inject_mtime
        time.sleep(min(0.5, max(0.0, deadline - time.monotonic())))
    return stop_requested(stop_file), inject_mtime


def run(config: argparse.Namespace) -> int:
    stop_file = Path(config.stop_file)
    status_file = Path(config.status_file)
    if not config.keep_stop:
        clear_stop_file(stop_file)
    seed = load_seed(Path(config.seed) if config.seed else None)
    symbols = [quote["sym"] for quote in seed]
    plan = build_plan(symbols)
    if config.source == "sim":
        source = SimSource(seed)
        source_name = "sim"
    elif config.source == "replay":
        source = ReplaySource(load_replay(Path(config.replay)))
        source_name = "replay"
    else:
        source = None
        source_name = "yahoo"
    state = TickerState(quotes=seed)
    spawned = None
    client = StreamClient(config.stream_port)
    if not config.attach:
        binary = Path(config.host_bin) if config.host_bin else repo_root() / "bazel-bin" / "src" / "timebox_mcp"
        if not binary.is_file():
            log(f"host binary not found: {binary}")
            return 1
        spawned = SpawnedHost(binary, config.stream_port)
    try:
        wait_for_stream(client)
    except HostError as exc:
        log(str(exc))
        return 1
    log(f"stream 127.0.0.1:{config.stream_port} source={source_name} interval={config.interval}s")
    failures = 0
    last_fetch = 0.0
    inject_path = Path(config.inject) if config.inject else None
    inject_mtime = inject_path.stat().st_mtime if inject_path and inject_path.is_file() else 0.0
    started = time.time()
    host_pid = spawned.proc.pid if spawned else (config.host_pid or 0)

    def publish(stopped: bool) -> None:
        present_count = 0
        try:
            status = client.call({"op": "status"})
            present_count = int(status.get("present_count") or 0)
        except HostError:
            pass
        write_status(
            status_file,
            {
                "stopped": stopped,
                "pid": os.getpid(),
                "host_pid": host_pid,
                "started_unix": started,
                "wall_unix": time.time(),
                "uptime_s": time.time() - started,
                "present_count": present_count,
                "process_id": state.process_id,
                "process_name": PROCESS_NAME,
                "uploads": state.uploads,
                "session": "open" if state.session_open else "closed",
                "status_text": status_text(state.session_open),
                "source": source_name,
                "last_error": state.last_error,
                "quotes": state.quotes,
                "indefinite": True,
            },
        )

    try:
        while not stop_requested(stop_file):
            now = datetime.now(timezone.utc)
            try:
                if spawned and spawned.exited():
                    log("host exited; starting it again")
                    spawned = SpawnedHost(Path(config.host_bin) if config.host_bin else repo_root() / "bazel-bin" / "src" / "timebox_mcp", config.stream_port)
                    host_pid = spawned.proc.pid
                    wait_for_stream(client)
                    state.process_id = 0
                    state.fields = {}
                    state.tint = None
                created = adopt_or_create(client, plan, state, stop_file, config.speed)
                if created is None:
                    break
                state = created
                due = (time.monotonic() - last_fetch) >= backoff_seconds(failures, config.interval) or last_fetch == 0.0
                if due and should_poll(source_name, market_open(now), state.have_network_sample):
                    try:
                        if source_name == "yahoo":
                            quotes, failed = fetch_quotes(symbols, state.quotes)
                            state.quotes = quotes
                            if failed:
                                failures += 1
                                state.last_error = f"{failed} symbol(s) kept their last price"
                            else:
                                failures = 0
                                state.last_error = ""
                                state.have_network_sample = True
                        else:
                            apply_source(source_name, source, symbols, state)
                            failures = 0
                    except QuoteError as exc:
                        failures += 1
                        state.last_error = str(exc)
                        log(f"quotes: {exc}; backoff {backoff_seconds(failures, config.interval):.0f}s")
                    last_fetch = time.monotonic()
                if inject_path is not None and inject_path.is_file():
                    mtime = inject_path.stat().st_mtime
                    if mtime != inject_mtime:
                        state.quotes = _inject_quotes(inject_path)
                        inject_mtime = mtime
                        state.last_error = ""
                        log("applied injected quotes")
                state = push_state(client, plan, state, now)
                publish(False)
            except HostError as exc:
                failures += 1
                state.last_error = str(exc)
                state.process_id = 0
                log(f"host: {exc}")
            stopped, inject_mtime = sleep_until(
                backoff_seconds(failures, config.interval) if failures else config.interval,
                stop_file,
                inject_path,
                inject_mtime,
            )
            if stopped:
                break
    finally:
        publish(True)
        log("feeder stopped; ticker will not be created again until the feeder is started")
    return 0


def stop_main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(prog="timebox_stop")
    parser.add_argument("name", nargs="?", default=PROCESS_NAME)
    parser.add_argument("--stream-port", type=int, default=int(os.environ.get("TIMEBOX_STREAM_PORT", "7391")))
    parser.add_argument("--stop-file", default=str(default_stop_file()))
    args = parser.parse_args(argv)
    if args.name == PROCESS_NAME:
        write_stop_file(Path(args.stop_file))
        log(f"stop file {args.stop_file}")
    try:
        reply = StreamClient(args.stream_port).call({"op": "stop", "name": args.name})
        log(f"stopped {reply.get('name')} id={reply.get('stopped_id')}")
    except HostError as exc:
        log(f"stop {args.name}: {exc}")
        if args.name == PROCESS_NAME:
            return 0
        return 1
    return 0


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description="Keep an indefinite NYSE tape on the TimeBox host")
    parser.add_argument("--host-bin", default="")
    parser.add_argument("--stream-port", type=int, default=int(os.environ.get("TIMEBOX_STREAM_PORT", "7391")))
    parser.add_argument("--attach", action="store_true", help="use a host that is already listening")
    parser.add_argument("--host-pid", type=int, default=0)
    parser.add_argument("--interval", type=float, default=30)
    parser.add_argument("--speed", type=float, default=48)
    parser.add_argument("--source", choices=("yahoo", "sim", "replay"), default="yahoo")
    parser.add_argument("--replay", default="")
    parser.add_argument("--inject", default="", help="JSON quote file applied when it changes, without uploading")
    parser.add_argument("--seed", default="")
    parser.add_argument("--stop-file", default=str(default_stop_file()))
    parser.add_argument("--status-file", default=str(default_status_file()))
    parser.add_argument("--keep-stop", action="store_true", help="do not clear an existing stop file")
    return parser


def main(argv: list[str] | None = None) -> int:
    argv = list(sys.argv[1:] if argv is None else argv)
    if argv and argv[0] == "stop":
        return stop_main(argv[1:])
    if argv and argv[0] == "timebox_stop":
        return stop_main(argv[1:])
    parser = build_parser()
    config = parser.parse_args(argv)
    if config.interval < 15 or config.interval > 60:
        parser.error("--interval must be 15..60 seconds")
    if config.source == "replay" and not config.replay:
        parser.error("--source replay needs --replay")

    def on_signal(signum, _frame):
        log(f"signal {signum}; not recreating the ticker")
        write_stop_file(Path(config.stop_file))

    signal.signal(signal.SIGTERM, on_signal)
    signal.signal(signal.SIGINT, on_signal)
    return run(config)


if __name__ == "__main__":
    raise SystemExit(main())
