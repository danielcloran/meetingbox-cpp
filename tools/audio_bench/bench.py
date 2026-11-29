#!/usr/bin/env python3
"""Compare wake-word and speech-to-text engines on the committed fixtures.

One engine per process so RSS is that engine's. Prints a JSON object on stdout.
This is a measurement harness, not the product binary. The product path is
//src:voice_path (openWakeWord hey_jarvis + whisper.cpp tiny q8_0).
"""

import argparse
import json
import os
import resource
import sys
import time
import wave
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parents[2]
AUDIO = ROOT / "media" / "testdata" / "audio"


def load_wav(path):
    with wave.open(str(path)) as w:
        if w.getframerate() != 16000 or w.getnchannels() != 1 or w.getsampwidth() != 2:
            raise SystemExit(f"bad wav {path}")
        return np.frombuffer(w.readframes(w.getnframes()), dtype=np.int16).copy()


def clips():
    manifest = json.loads((AUDIO / "manifest.json").read_text())
    out = []
    for row in manifest["clips"]:
        row = dict(row)
        row["pcm"] = load_wav(AUDIO / row["file"])
        row["hard"] = row.get("group") == "hard"
        out.append(row)
    return out


def rss_kb():
    return resource.getrusage(resource.RUSAGE_SELF).ru_maxrss


def wer(ref, hyp):
    r = ref.lower().split()
    h = hyp.lower().replace(".", " ").replace(",", " ").split()
    if not r:
        return 0.0 if not h else 1.0
    dp = list(range(len(h) + 1))
    for i, rw in enumerate(r, 1):
        ndp = [i]
        for j, hw in enumerate(h, 1):
            ndp.append(min(dp[j] + 1, ndp[-1] + 1, dp[j - 1] + (rw != hw)))
        dp = ndp
    return dp[-1] / len(r)


def score_wake(detect):
    rows = []
    t0 = time.perf_counter()
    for clip in clips():
        hit, at = detect(clip["pcm"])
        rows.append({
            "file": clip["file"],
            "expect_wake": clip["wake"],
            "hard": bool(clip["hard"]),
            "hit": bool(hit),
            "at_s": None if at is None else round(at, 3),
        })
    wall = time.perf_counter() - t0
    # The original ten clips are the 5/5 and 0/5 gate. group=hard is extra.
    base = [r for r in rows if not r["hard"]]
    hard = [r for r in rows if r["hard"]]
    pos = [r for r in base if r["expect_wake"]]
    neg = [r for r in base if not r["expect_wake"]]
    ta = sum(r["hit"] for r in pos) / max(1, len(pos))
    fa = sum(r["hit"] for r in neg) / max(1, len(neg))
    return {
        "clips": rows,
        "true_accept": ta,
        "false_accept": fa,
        "true_accept_n": "%d/%d" % (sum(r["hit"] for r in pos), len(pos)),
        "false_accept_n": "%d/%d" % (sum(r["hit"] for r in neg), len(neg)),
        "hard_false_accept_n": "%d/%d" % (sum(r["hit"] for r in hard), len(hard)),
        "scan_s": wall,
    }


def score_stt(transcribe):
    rows = []
    t0 = time.perf_counter()
    for clip in clips():
        if not clip["wake"]:
            continue
        start = int(clip["stt_start_s"] * 16000)
        tail = clip["pcm"][start:]
        st = time.perf_counter()
        text = transcribe(tail)
        dt = time.perf_counter() - st
        cmd = parse_command(text)
        expect = clip["command"]
        rows.append({
            "file": clip["file"],
            "transcript": text,
            "expect": expect,
            "command_ok": command_ok(cmd, expect),
            "wer": round(wer(expect, text), 3),
            "stt_s": round(dt, 4),
        })
    wall = time.perf_counter() - t0
    return {
        "clips": rows,
        "command_accuracy": sum(r["command_ok"] for r in rows) / max(1, len(rows)),
        "mean_wer": sum(r["wer"] for r in rows) / max(1, len(rows)),
        "mean_stt_s": sum(r["stt_s"] for r in rows) / max(1, len(rows)),
        "scan_s": wall,
    }


def parse_command(text):
    t = text.lower()
    if "start" in t and "timer" in t:
        return "start_timer"
    if "red" in t:
        return "show_red"
    if "green" in t:
        return "show_green"
    if "stop" in t:
        return "stop"
    return "none"


def command_ok(got, expect):
    return (expect == "start timer" and got == "start_timer") or (
        expect == "show red" and got == "show_red"
    ) or (expect == "stop" and got == "stop")


def engine_openwakeword():
    from openwakeword.model import Model

    path = os.environ.get("OWW_MODEL")
    if not path:
        import openwakeword
        base = Path(openwakeword.__file__).parent / "resources" / "models" / "hey_jarvis_v0.1.onnx"
        path = str(base)
    model = Model(wakeword_model_paths=[path])

    def detect(pcm):
        model.reset()
        hit = None
        step = 1280
        for i in range(0, len(pcm) - step + 1, step):
            pred = model.predict(pcm[i:i + step])
            score = float(list(pred.values())[0])
            if score >= 0.5 and hit is None:
                hit = i / 16000
                return True, hit
        return False, None

    detect(clips()[0]["pcm"])  # warmup
    before = rss_kb()
    body = score_wake(detect)
    body["rss_kb"] = rss_kb()
    body["rss_before_kb"] = before
    body["model_bytes"] = os.path.getsize(path)
    # Shared mel + embedding graphs are part of the runtime, not just the classifier.
    model_dir = Path(path).parent
    extra = 0
    for name in ("melspectrogram.onnx", "embedding_model.onnx"):
        p = model_dir / name
        if p.exists():
            extra += p.stat().st_size
    body["runtime_models_bytes"] = extra
    return body


def engine_microwakeword():
    from pymicro_wakeword import MicroWakeWord, MicroWakeWordFeatures, Model

    det0 = MicroWakeWord.from_builtin(Model.HEY_JARVIS)
    model_path = str(det0.tflite_model)

    def detect(pcm):
        feats = MicroWakeWordFeatures()
        det = MicroWakeWord.from_builtin(Model.HEY_JARVIS)
        raw = pcm.tobytes()
        chunk = 320
        for i in range(0, len(raw) - chunk + 1, chunk):
            for feat in feats.process_streaming(raw[i:i + chunk]):
                prob = det.process_streaming_prob(feat)
                if prob is not None and prob >= det.probability_cutoff:
                    return True, (i / 2) / 16000
        return False, None

    detect(clips()[0]["pcm"])
    body = score_wake(detect)
    body["rss_kb"] = rss_kb()
    body["model_bytes"] = os.path.getsize(model_path)
    body["probability_cutoff"] = det0.probability_cutoff
    return body


def engine_vosk():
    from vosk import KaldiRecognizer, Model

    model_dir = os.environ["VOSK_MODEL"]
    model = Model(model_dir)

    def transcribe(pcm):
        rec = KaldiRecognizer(model, 16000)
        rec.AcceptWaveform(pcm.tobytes())
        return json.loads(rec.FinalResult()).get("text", "")

    transcribe(clips()[0]["pcm"][:16000])
    body = score_stt(transcribe)
    body["rss_kb"] = rss_kb()
    body["model_bytes"] = sum(p.stat().st_size for p in Path(model_dir).rglob("*") if p.is_file())
    return body


def engine_sherpa():
    import sherpa_onnx

    d = Path(os.environ["SHERPA_DIR"])
    recognizer = sherpa_onnx.OnlineRecognizer.from_transducer(
        tokens=str(d / "tokens.txt"),
        encoder=str(next(d.glob("encoder*.onnx"))),
        decoder=str(next(d.glob("decoder*.onnx"))),
        joiner=str(next(d.glob("joiner*.onnx"))),
        num_threads=1,
        sample_rate=16000,
        feature_dim=80,
    )

    def transcribe(pcm):
        stream = recognizer.create_stream()
        audio = pcm.astype(np.float32) / 32768.0
        stream.accept_waveform(16000, audio)
        if hasattr(stream, "input_finished"):
            stream.input_finished()
        while recognizer.is_ready(stream):
            recognizer.decode_stream(stream)
        return recognizer.get_result(stream)

    transcribe(clips()[0]["pcm"][:16000])
    body = score_stt(transcribe)
    body["rss_kb"] = rss_kb()
    body["model_bytes"] = sum(p.stat().st_size for p in d.rglob("*") if p.is_file())
    return body


def engine_whisper(model_path):
    import subprocess

    cli = os.environ["WHISPER_CLI"]
    rss = {"kb": None}

    def transcribe(pcm):
        wav = Path("/tmp/bench_tail.wav")
        with wave.open(str(wav), "w") as w:
            w.setnchannels(1)
            w.setsampwidth(2)
            w.setframerate(16000)
            w.writeframes(pcm.tobytes())
        proc = subprocess.run(
            ["/usr/bin/time", "-v", cli, "-m", model_path, "-f", str(wav), "-nt", "-np", "-l", "en"],
            check=False,
            capture_output=True,
            text=True,
        )
        for line in proc.stderr.splitlines():
            if "Maximum resident set size" in line:
                rss["kb"] = int(line.split(":")[-1].strip())
        lines = [ln.strip() for ln in proc.stdout.splitlines() if ln.strip() and not ln.startswith("whisper_")]
        return " ".join(lines)

    transcribe(clips()[0]["pcm"][:16000])
    body = score_stt(transcribe)
    body["rss_kb"] = rss["kb"]
    body["model_bytes"] = os.path.getsize(model_path)
    return body


ENGINES = {
    "openwakeword": engine_openwakeword,
    "microwakeword": engine_microwakeword,
    "vosk": engine_vosk,
    "sherpa": engine_sherpa,
}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--engine", required=True)
    parser.add_argument("--whisper-model")
    args = parser.parse_args()
    t0 = time.perf_counter()
    if args.engine == "whisper":
        body = engine_whisper(args.whisper_model)
    else:
        body = ENGINES[args.engine]()
    body["engine"] = args.engine
    body["wall_s"] = round(time.perf_counter() - t0, 3)
    body["machine"] = os.uname().machine
    print(json.dumps(body))


if __name__ == "__main__":
    main()
