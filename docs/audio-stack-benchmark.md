# Audio stack

Daniel's question: drop Porcupine and Lex if an open-source model does the same job for less. This fixture is ten clips in `media/testdata/audio/` (edge-tts "hey jarvis" plus a command, the same lines mixed with pink noise or other speech, and clips that must not wake). The manifest is `manifest.json`.

**What was wired before:** PocketSphinx keyphrase `"box"` in `media/src/audio/audio.cpp`. The Porcupine `.ppn` and `.pv` files were not referenced by any source. Amazon Lex does not appear anywhere in this repo. Porcupine was not run: it needs an AccessKey, and none was used. Lex was not run: it needs AWS credentials, and none were used.

**What shipped:** openWakeWord `hey_jarvis_v0.1` (Apache-2.0) then whisper.cpp tiny `q8_0` (MIT). The wake phrase is the pretrained **hey jarvis**. A custom "hey meetingbox" model was not trained. The C++ wake detector matches the reference library's hit times on this fixture (clean Guy clip 1.04 s, 10 dB noise 0.96 s).

microWakeWord's `hey_jarvis.tflite` (Apache-2.0, 52 KB) is now the linked default. The C++ binary uses the TFLite C API and the same Micro frontend as pymicro-features 2.0.2. `--wake=openwakeword` still runs the ONNX graphs. On this machine's C++ build, both engines are 5/5 true accept and 0/5 false accept on the original ten clips. Four harder negatives were added (`hard_hey_travis.wav`, `hard_hey_jarred.wav`, `hard_meeting_chatter.wav`, `hard_meeting_notes.wav`, espeak-ng, 16 kHz). microWakeWord rejected all four. openWakeWord accepted `hard_hey_jarred.wav`. That is why microWakeWord is the default.

## How the numbers were taken

One process per engine over the ten clips (five should wake, five should not). Speech-to-text sees only the audio after the wake time in the manifest, then the same command parser as the binary (`start`+`timer`, `red`, `stop`).

The latency and RSS table is the `audio-bench` job on GitHub-hosted `ubuntu-24.04-arm`, run [46316204959](https://github.com/danielcloran/meetingbox-cpp/actions/runs/46316204959), artifact `audio-bench-arm64`. `uname` was:

```text
Linux runnervmu7lcj 7.0.0-1020-azure #21~24.04.2-Ubuntu SMP PREEMPT Tue Nov 10 01:19:17 UTC 2026 aarch64 aarch64 aarch64 GNU/Linux
```

That is an Azure aarch64 runner with 4 CPUs. It is not a Raspberry Pi and it is not qemu. The harness did not sample CPU%. Each engine is one process, so the wall time below is how long that process was busy, not a percent of the four cores.

Qemu was used only to execute `pi_meetingbox --present=check`. That timing is not in this table.

## Accuracy (this fixture)

Wake word. Thresholds: openWakeWord 0.5, microWakeWord the model's 0.97 cutoff.

| Engine | True accept | False accept | License | Cost | Measured |
| --- | --- | --- | --- | --- | --- |
| openWakeWord hey_jarvis_v0.1 | 5/5 | 0/5 | Apache-2.0 | $0, offline | yes |
| microWakeWord hey_jarvis | 5/5 | 0/5 | Apache-2.0 | $0, offline | yes |
| Porcupine | — | — | Picovoice commercial terms | Free for strictly non-commercial. Foundation commercial plan $6,000/year for eligible startups. Enterprise from $30,000/year. [Picovoice pricing](https://picovoice.ai/pricing/) | **not measured, needs AccessKey** |

Speech to text, five command tails (clean, 10 dB pink noise, overlapping speech).

| Engine | Command accuracy | Mean WER | License | Cost | Measured |
| --- | --- | --- | --- | --- | --- |
| whisper.cpp tiny q8_0 | 5/5 | 0 | MIT | $0, offline | yes |
| whisper.cpp base q8_0 | 5/5 | 0 | MIT | $0, offline | yes |
| Vosk small-en-us 0.15 | 3/5 | 1.0 on this set (the mean is pulled up by a garbage overlap transcript) | Apache-2.0 | $0, offline | yes |
| sherpa-onnx streaming zipformer en-20M-2023-02-17 | 0/5 | 0.9 | Apache-2.0 | $0, offline | yes |
| Amazon Lex V2 | — | — | AWS | $0.004 per speech request (request/response). Streaming speech $0.0065 per 15 s interval. [AWS Lex pricing](https://aws.amazon.com/lex/pricing/) | **not measured, no AWS credentials** |

Vosk misses: "show red" came back "the show read", and the overlap clip was not a command. Whisper tiny got "Show Red." and "Start timer." on the overlap clip. Sherpa's 20M streaming model returned empty or a fragment (`ER`, `T TIMER`) even after `input_finished` and half a second of silence. That is this model and this API, not a claim about every zipformer.

## Speed and size on aarch64

GitHub `ubuntu-24.04-arm`, Azure kernel, 4 CPUs. Not a Pi. RSS is `ru_maxrss` of that engine's process (whisper's figure is the `whisper-cli` process). Wake latency is the wall time to scan all 10 clips after one warmup. STT latency is the mean of the five command tails.

| Engine | Result | Latency | RSS | Weights |
| --- | --- | --- | --- | --- |
| openWakeWord hey_jarvis_v0.1 | 5/5 true accept, 0/5 false accept | 0.787 s for 10 clips | 221 MB | 1.27 MB classifier + 2.42 MB mel and embedding |
| microWakeWord hey_jarvis | 5/5, 0/5 | 0.049 s for 10 clips | 32 MB | 52 KB |
| whisper.cpp tiny q8_0 | 5/5 commands, WER 0 | 0.504 s mean tail | 137 MB | 41.5 MB |
| whisper.cpp base q8_0 | 5/5, WER 0 | 1.012 s mean tail | 215 MB | 78.0 MB |
| Vosk small-en-us 0.15 | 3/5, mean WER 1.0 | 0.506 s mean tail | 191 MB | 67.6 MB unpacked |
| sherpa-onnx zipformer en-20M | 0/5, mean WER 0.9 | 0.127 s mean tail | 211 MB | 130 MB |

CPU% was not in the JSON. The same accepts showed up on the x86_64 build VM; only the wall times above are the arm64 run. openWakeWord's first-hit time moved earlier on some clips under the runner's ONNX Runtime (0.40 s vs 1.04 s on the clean Guy clip). The accept/reject did not change. The C++ binary was checked against the reference library on x86_64, at 1.04 s and 0.96 s.

## Cited, not measured

Porcupine, from Picovoice's own pages, not from this repo: 97.3% accuracy at one false alarm per 10 hours with noise at 10 dB SNR, and 0.6% CPU on a Raspberry Pi 5 32-bit, runtime under 1 MB. [Product page](https://picovoice.ai/products/voice/wake-word/), [their benchmark writeup](https://picovoice.ai/docs/benchmark/wake-word/). Their GitHub README also claims 11.0 times the accuracy and 6.5 times the speed of the better of PocketSphinx and Snowboy on a Pi 3. Those sets are not our clips. We did not reproduce them.

Lex latency: AWS publishes the CloudWatch metric `RuntimeSucessfulRequestLatency` and does not publish a latency SLA. [CloudWatch metrics](https://docs.aws.amazon.com/lexv2/latest/dg/monitoring-cloudwatch.html). A public re:Post thread about 8 kHz phone audio reported roughly 1.3–2.1 s median for `RecognizeUtterance`. That is not our audio and not our hardware. Pricing is the AWS page linked above. Network required. Our stack is offline.

## Decision

Open source wins on this product. Cost is zero and the audio never leaves the box. On this fixture, openWakeWord and microWakeWord both accepted every "hey jarvis" and rejected "hey google", bare commands, and noise. Whisper tiny transcribed every command, including the noisy ones; Vosk and the 20M zipformer did not. Porcupine and Lex could not be run here without a key or AWS, and both cost money once the box is a product.

The binary defaults to microWakeWord plus whisper.cpp tiny. openWakeWord remains `--wake=openwakeword`. The C++ scores on the original ten clips match: 5/5 true accept, 0/5 false accept. The harder negatives are where they differ, and microWakeWord is the one that rejects them.

## This pull request, arm64

GitHub `ubuntu-24.04-arm`, run [46324172696](https://github.com/danielcloran/meetingbox-cpp/actions/runs/46324172696), artifact `audio-bench-arm64`. Same machine class as the table above: Azure kernel `7.0.0-1020-azure`, 4 CPUs, not a Raspberry Pi. `uname` was that kernel on `aarch64`.

One process per engine (the same harness as the older table). The scan now includes the four harder negatives, so it is 14 clips, not 10. RSS is `ru_maxrss` of that process.

| Engine | Fixture | Harder negatives | Latency | RSS | Weights |
| --- | --- | --- | --- | --- | --- |
| openWakeWord hey_jarvis_v0.1 | 5/5 true accept, 0/5 false accept | 1/4 false accept (`hard_hey_jarred.wav`) | 1.313 s for 14 clips | 223 MB | 1.27 MB classifier + 2.42 MB mel and embedding |
| microWakeWord hey_jarvis | 5/5, 0/5 | 0/4 | 0.077 s for 14 clips | 33 MB | 52 KB |

The linked C++ binary `//src:wake_bench` on that same runner agreed: microWakeWord 5/5 and 0/5 with 0/4 harder false accepts, openWakeWord 5/5 and 0/5 with 1/4. Both engines ran in one process, so that process RSS is 986 MB and its wall time is 5.63 s. That figure is not a per-engine RSS. The per-engine latency and RSS are the two rows above.
