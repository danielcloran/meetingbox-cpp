# Audio stack

Daniel's question: drop Porcupine and Lex if an open-source model does the same job for less. This fixture is ten clips in `media/testdata/audio/` (edge-tts "hey jarvis" plus a command, the same lines mixed with pink noise or other speech, and clips that must not wake). The manifest is `manifest.json`.

**What was wired before:** PocketSphinx keyphrase `"box"` in `media/src/audio/audio.cpp`. The Porcupine `.ppn` and `.pv` files were not referenced by any source. Amazon Lex does not appear anywhere in this repo. Porcupine was not run: it needs an AccessKey, and none was used. Lex was not run: it needs AWS credentials, and none were used.

**What shipped:** openWakeWord `hey_jarvis_v0.1` (Apache-2.0) then whisper.cpp tiny `q8_0` (MIT). The wake phrase is the pretrained **hey jarvis**. A custom "hey meetingbox" model was not trained. The C++ wake detector matches the reference library's hit times on this fixture (clean Guy clip 1.04 s, 10 dB noise 0.96 s).

microWakeWord's `hey_jarvis.tflite` (Apache-2.0, 52 KB) matched every accept and reject and was the small, fast wake word. It is not the linked engine. Its frontend is a TFLite Micro feature extractor; the binary runs the ONNX graphs so the product path is the same models as the reference library.

## How the numbers were taken

Accuracy below is from one process per engine over the ten clips (five should wake, five should not). Speech-to-text sees only the audio after the wake time in the manifest, then the same command parser as the binary (`start`+`timer`, `red`, `stop`).

Two machines:

| Machine | Role |
| --- | --- |
| x86_64, 4 cores, this build VM | Script check. Accuracy for these fixed-point and ONNX models is not a CPU question. Latency and RSS here are **not** Pi numbers. |
| GitHub-hosted `ubuntu-24.04-arm` (job `audio-bench` in `.github/workflows/pi-path.yml`) | The aarch64 measurement. It is a Graviton runner, not a Raspberry Pi, and it is not qemu. Latency, CPU, and RSS in the aarch64 table come from that job's `audio-bench-arm64` artifact. |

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

## Speed and size

x86_64 smoke (4 cores, **not a Pi**). RSS is peak resident of that engine's process. Wake scan is the five-plus-five clips after one warmup. STT time is the mean of the five tails.

| Engine | Scan or mean STT | RSS | Weights |
| --- | --- | --- | --- |
| openWakeWord | 0.43 s for all 10 clips | 280 MB | 1.3 MB classifier + 2.4 MB mel and embedding |
| microWakeWord | 0.051 s for all 10 clips | 33 MB | 52 KB |
| whisper.cpp tiny q8_0 | 0.23 s mean tail | see arm job (the CLI's own RSS; the parent process is not the model) | 42 MB |
| whisper.cpp base q8_0 | 0.37 s mean tail | see arm job | 78 MB |
| Vosk small-en-us 0.15 | 0.55 s mean tail | 200 MB | about 40 MB unpacked |
| sherpa-onnx en-20M | 0.05 s mean tail, and the text was wrong | 121 MB | the 20M streaming pack |

The aarch64 rows (latency, CPU%, RSS) are whatever `audio-bench` on `ubuntu-24.04-arm` prints. Those JSON files are the artifact `audio-bench-arm64`. If that job failed, these x86 rows are the only timings, and they are the wrong machine for a Pi estimate.

## Cited, not measured

Porcupine, from Picovoice's own pages, not from this repo: 97.3% accuracy at one false alarm per 10 hours with noise at 10 dB SNR, and 0.6% CPU on a Raspberry Pi 5 32-bit, runtime under 1 MB. [Product page](https://picovoice.ai/products/voice/wake-word/), [their benchmark writeup](https://picovoice.ai/docs/benchmark/wake-word/). Their GitHub README also claims 11.0 times the accuracy and 6.5 times the speed of the better of PocketSphinx and Snowboy on a Pi 3. Those sets are not our clips. We did not reproduce them.

Lex latency: AWS publishes the CloudWatch metric `RuntimeSucessfulRequestLatency` and does not publish a latency SLA. [CloudWatch metrics](https://docs.aws.amazon.com/lexv2/latest/dg/monitoring-cloudwatch.html). A public re:Post thread about 8 kHz phone audio reported roughly 1.3–2.1 s median for `RecognizeUtterance`. That is not our audio and not our hardware. Pricing is the AWS page linked above. Network required. Our stack is offline.

## Decision

Open source wins on this product. Cost is zero and the audio never leaves the box. On this fixture, openWakeWord and microWakeWord both accepted every "hey jarvis" and rejected "hey google", bare commands, and noise. Whisper tiny transcribed every command, including the noisy ones; Vosk and the 20M zipformer did not. Porcupine and Lex could not be run here without a key or AWS, and both cost money once the box is a product.

The binary uses openWakeWord plus whisper.cpp tiny, not microWakeWord, because the ONNX graphs are the whole frontend and the C++ scores were checked against the reference library. microWakeWord is the smaller wake word if a later change ports its feature frontend.
