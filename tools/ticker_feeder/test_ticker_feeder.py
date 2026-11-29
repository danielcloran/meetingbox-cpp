#!/usr/bin/env python3
"""Feeder behavior that does not need the LED host, plus one host integration."""

from __future__ import annotations

import json
import os
import socket
import subprocess
import tempfile
import unittest
from datetime import datetime, timezone
from pathlib import Path

import ticker_feeder as feeder


UTC = timezone.utc


def utc(year, month, day, hour, minute):
    return datetime(year, month, day, hour, minute, tzinfo=UTC)


class MarketHoursTest(unittest.TestCase):
    def test_closed_on_sunday(self):
        self.assertFalse(feeder.market_open(utc(2026, 11, 29, 15, 0)))

    def test_weekday_bounds_in_winter(self):
        self.assertFalse(feeder.market_open(utc(2026, 11, 30, 14, 29)))
        self.assertTrue(feeder.market_open(utc(2026, 11, 30, 14, 30)))
        self.assertTrue(feeder.market_open(utc(2026, 11, 30, 20, 59)))
        self.assertFalse(feeder.market_open(utc(2026, 11, 30, 21, 0)))

    def test_saturday_closed(self):
        self.assertFalse(feeder.market_open(utc(2026, 11, 28, 15, 0)))

    def test_weekday_bounds_in_summer(self):
        self.assertFalse(feeder.market_open(utc(2026, 7, 6, 13, 29)))
        self.assertTrue(feeder.market_open(utc(2026, 7, 6, 13, 30)))
        self.assertTrue(feeder.market_open(utc(2026, 7, 6, 19, 59)))
        self.assertFalse(feeder.market_open(utc(2026, 7, 6, 20, 0)))

    def test_fallback_matches_zoneinfo(self):
        from zoneinfo import ZoneInfo

        zone = ZoneInfo("America/New_York")
        samples = [
            utc(2026, 1, 15, 15, 0),
            utc(2026, 3, 8, 6, 59),
            utc(2026, 3, 8, 7, 0),
            utc(2026, 7, 6, 14, 0),
            utc(2026, 11, 1, 5, 59),
            utc(2026, 11, 1, 6, 0),
            utc(2026, 11, 30, 14, 30),
        ]
        for moment in samples:
            fallback = feeder.eastern_fallback(moment)
            zoned = moment.astimezone(zone)
            self.assertEqual(fallback.hour, zoned.hour, moment)
            self.assertEqual(fallback.minute, zoned.minute, moment)


class BackoffAndPollTest(unittest.TestCase):
    def test_backoff_grows_and_caps(self):
        self.assertEqual(feeder.backoff_seconds(0, 30), 30)
        self.assertEqual(feeder.backoff_seconds(1, 30), 30)
        self.assertEqual(feeder.backoff_seconds(2, 30), 60)
        self.assertEqual(feeder.backoff_seconds(3, 15), 60)
        self.assertEqual(feeder.backoff_seconds(20, 30), 300)

    def test_yahoo_does_not_poll_outside_hours_after_a_sample(self):
        self.assertTrue(feeder.should_poll("yahoo", False, False))
        self.assertFalse(feeder.should_poll("yahoo", False, True))
        self.assertTrue(feeder.should_poll("yahoo", True, True))
        self.assertTrue(feeder.should_poll("sim", False, True))


class QuoteParseTest(unittest.TestCase):
    def test_yahoo_chart_fields(self):
        body = json.dumps(
            {
                "chart": {
                    "result": [
                        {
                            "meta": {
                                "symbol": "AAPL",
                                "regularMarketPrice": 361.2,
                                "regularMarketChangePercent": 1.25,
                            }
                        }
                    ]
                }
            }
        ).encode()
        quote = feeder.parse_yahoo_chart(body, "AAPL")
        self.assertEqual(quote["sym"], "AAPL")
        self.assertEqual(quote["price"], 361.2)
        self.assertEqual(quote["pct"], 1.25)

    def test_fallback_host_is_used(self):
        def opener(url):
            if "query1" in url:
                raise feeder.QuoteError("query1 down")
            return json.dumps(
                {"chart": {"result": [{"meta": {"regularMarketPrice": 10.5, "chartPreviousClose": 10.0}}]}}
            ).encode()

        quote = feeder.fetch_symbol("IBM", opener)
        self.assertEqual(quote["price"], 10.5)
        self.assertAlmostEqual(quote["pct"], 5.0)

    def test_total_failure_keeps_the_error(self):
        def opener(url):
            raise feeder.QuoteError("down " + url)

        with self.assertRaises(feeder.QuoteError):
            feeder.fetch_quotes(["AAPL"], [], opener)

    def test_partial_failure_keeps_last_good(self):
        def opener(url):
            if url.endswith("MSFT?interval=1d&range=5d") or "/MSFT?" in url:
                raise feeder.QuoteError("msft down")
            return json.dumps(
                {"chart": {"result": [{"meta": {"regularMarketPrice": 3, "regularMarketChangePercent": 1}}]}}
            ).encode()

        previous = [{"sym": "MSFT", "price": 9, "pct": 0.5}, {"sym": "AAPL", "price": 1, "pct": 0}]
        quotes, failed = feeder.fetch_quotes(["AAPL", "MSFT"], previous, opener)
        self.assertEqual(failed, 1)
        by_symbol = {quote["sym"]: quote for quote in quotes}
        self.assertEqual(by_symbol["AAPL"]["price"], 3)
        self.assertEqual(by_symbol["MSFT"]["price"], 9)


class StripUpdateTest(unittest.TestCase):
    def test_price_change_does_not_upload(self):
        seed = feeder.load_seed()
        plan = feeder.build_plan([quote["sym"] for quote in seed])
        self.assertGreaterEqual(plan.width, 320)
        self.assertLessEqual(plan.width, 8192)
        self.assertEqual(len(plan.strip), plan.width * 64 * 3)
        closed = feeder.fields_for(plan, seed, False)
        self.assertEqual(closed["status"].text, "CLOSE")
        for cell in closed.values():
            self.assertGreaterEqual(cell.x, 0)
            self.assertLessEqual(cell.x + cell.chars * feeder.FONT_W, plan.width)
            self.assertEqual(len(cell.text), cell.chars)
        ops = feeder.diff_ops(7, {}, None, closed, feeder.CLOSE_TINT)
        self.assertIn("set_params", [op["op"] for op in ops])
        self.assertIn("update_text", [op["op"] for op in ops])
        self.assertNotIn("upload", [op["op"] for op in ops])
        changed = [dict(quote) for quote in seed]
        changed[0]["price"] = changed[0]["price"] + 1.25
        changed[0]["pct"] = -0.4
        nxt = feeder.fields_for(plan, changed, False)
        delta = feeder.diff_ops(7, closed, feeder.CLOSE_TINT, nxt, feeder.CLOSE_TINT)
        self.assertTrue(delta)
        self.assertTrue(all(op["op"] == "update_text" for op in delta))
        self.assertTrue(any(op["text"].strip() != feeder.format_price(seed[0]["price"]).strip() for op in delta))
        self.assertEqual(nxt["status"].text, "CLOSE")
        opened = feeder.fields_for(plan, changed, True)
        session = feeder.diff_ops(7, nxt, feeder.CLOSE_TINT, opened, feeder.OPEN_TINT)
        self.assertEqual(session[0]["op"], "set_params")
        self.assertEqual(session[0]["color"], {"r": 255, "g": 255, "b": 255})
        self.assertTrue(any(op["op"] == "update_text" and op["text"] == "OPEN " for op in session))
        self.assertNotIn("upload", [op["op"] for op in session])

    def test_boxes_do_not_overlap(self):
        plan = feeder.build_plan(["AAPL", "MSFT"])
        fields = list(feeder.fields_for(plan, feeder.load_seed(), True).values())
        spans = sorted((cell.x, cell.x + cell.chars * feeder.FONT_W) for cell in fields)
        for (left, right), (nxt, _) in zip(spans, spans[1:]):
            self.assertLessEqual(right, nxt)


class MemoryHost:
    def __init__(self):
        self.procs = {}
        self.next_id = 1
        self.uploads = 0
        self.ops = []

    def call(self, payload):
        op = payload["op"]
        self.ops.append(op)
        if op == "ping" or op == "status":
            return {"ok": True, "present_count": 10, "process_count": len(self.procs)}
        if op == "list":
            return {"ok": True, "processes": list(self.procs.values())}
        if op == "start":
            if any(proc["name"] == payload["name"] for proc in self.procs.values()):
                raise feeder.HostError("name already in use")
            if len(self.procs) >= 8:
                raise feeder.HostError("process table full (8)")
            proc = {
                "id": self.next_id,
                "name": payload["name"],
                "kind": payload["kind"],
                "indefinite": bool(payload.get("indefinite")),
                "content_width": 0,
                "ok": True,
            }
            self.next_id += 1
            self.procs[proc["id"]] = proc
            return {"ok": True, **proc}
        if op == "upload":
            proc = self.procs[payload["process_id"]]
            proc["content_width"] = payload["width"]
            self.uploads += 1
            return {"ok": True, "complete": True, "id": proc["id"]}
        if op == "update_text" or op == "set_params":
            if payload["process_id"] not in self.procs:
                raise feeder.HostError("no such process")
            return {"ok": True, "id": payload["process_id"]}
        if op == "stop":
            name = payload.get("name")
            found = [pid for pid, proc in self.procs.items() if proc["name"] == name or proc["id"] == payload.get("id")]
            if not found:
                raise feeder.HostError("no such process")
            proc = self.procs.pop(found[0])
            return {"ok": True, "stopped_id": proc["id"], "name": proc["name"]}
        raise feeder.HostError("unknown " + op)


class CreateAndStopTest(unittest.TestCase):
    def test_recreate_until_stop_file(self):
        seed = feeder.load_seed()[:2]
        plan = feeder.build_plan([quote["sym"] for quote in seed])
        host = MemoryHost()
        stop = Path(tempfile.mkdtemp()) / "ticker.stopped"
        state = feeder.TickerState(quotes=seed)
        moment = utc(2026, 11, 29, 15, 0)
        state = feeder.adopt_or_create(host, plan, state, stop, 48)
        state = feeder.push_state(host, plan, state, moment)
        self.assertEqual(host.uploads, 1)
        self.assertEqual(state.fields["status"].text, "CLOSE")
        state = feeder.push_state(host, plan, state, moment)
        self.assertEqual(host.uploads, 1)
        self.assertNotIn("upload", host.ops[host.ops.index("upload") + 1 :])
        host.procs.clear()
        state.process_id = 0
        state = feeder.adopt_or_create(host, plan, state, stop, 48)
        self.assertEqual(host.uploads, 2)
        feeder.write_stop_file(stop)
        host.procs.clear()
        state.process_id = 0
        again = feeder.adopt_or_create(host, plan, state, stop, 48)
        self.assertIsNone(again)
        self.assertEqual(host.uploads, 2)


def _free_port() -> int:
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


class HostIntegrationTest(unittest.TestCase):
    def test_real_host_updates_without_reupload_and_stop_sticks(self):
        binary = feeder.repo_root() / "bazel-bin" / "src" / "timebox_mcp"
        if not binary.is_file():
            self.skipTest("timebox_mcp is not built")
        port = _free_port()
        env = os.environ.copy()
        env["TIMEBOX_STREAM_PORT"] = str(port)
        env["SDL_VIDEODRIVER"] = "dummy"
        proc = subprocess.Popen(
            [str(binary)],
            stdin=subprocess.PIPE,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            env=env,
        )
        try:
            client = feeder.StreamClient(port, timeout=5)
            feeder.wait_for_stream(client)
            seed = feeder.load_seed()[:2]
            plan = feeder.build_plan([quote["sym"] for quote in seed])
            stop = Path(tempfile.mkdtemp()) / "ticker.stopped"
            state = feeder.TickerState(quotes=seed)
            moment = utc(2026, 11, 29, 18, 0)
            state = feeder.adopt_or_create(client, plan, state, stop, 48)
            state = feeder.push_state(client, plan, state, moment)
            self.assertEqual(state.uploads, 1)
            before = client.call({"op": "snapshot", "name": "ticker"})
            self.assertEqual(before["name"], "ticker")
            self.assertTrue(before["indefinite"])
            moved = [dict(quote) for quote in seed]
            moved[0]["price"] = 361.2
            moved[0]["pct"] = 1.1
            state.quotes = moved
            uploads_before = client.ops.count("upload")
            state = feeder.push_state(client, plan, state, moment)
            self.assertEqual(client.ops.count("upload"), uploads_before)
            price_ops = [op for op in client.ops if op == "update_text"]
            self.assertGreaterEqual(len(price_ops), 2)
            self.assertEqual(state.fields["AAPL:price"].text, feeder.format_price(361.2))
            self.assertEqual(state.fields["status"].text, "CLOSE")
            listed = client.call({"op": "list"})
            ticker = feeder.find_ticker(listed)
            self.assertTrue(ticker["indefinite"])
            feeder.write_stop_file(stop)
            stopped = client.call({"op": "stop", "name": "ticker"})
            self.assertEqual(stopped["name"], "ticker")
            state.process_id = 0
            self.assertIsNone(feeder.adopt_or_create(client, plan, state, stop, 48))
            listing = client.call({"op": "list"})
            self.assertIsNone(feeder.find_ticker(listing))
        finally:
            if proc.stdin:
                proc.stdin.close()
            proc.wait(timeout=5)


if __name__ == "__main__":
    unittest.main()
