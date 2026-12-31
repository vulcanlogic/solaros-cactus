# SolarOS Cactus provider

An independent resident SolarOS model library for ESP32-P4, ESP32-S3 and ESP32-S31. The provider
dispatches supported Cactus model families by their validated model format.
Whistle is the first family and exposes offline speech transcription through
SolarOS `service.stt`. The firmware manages storage, model handles, capture,
PCM conversion and client APIs.

## Build

Place this checkout beside `solar_os`, with the SolarOS toolchain for the target installed.

```sh
python3 packages/cactus/build.py --target esp32p4 --output /tmp/cactus
python3 packages/cactus/build.py --target esp32s3 --output /tmp/cactus-s3
python3 packages/cactus/build.py --target esp32s31 --output /tmp/cactus-s31
```

This produces `cactus.library.elf` and build metadata for the native library.
The provider is also a native component under `packages/cactus` for CID builds.

## Models

The accepted Whistle export is from [Cactus-Compute/whistle](https://huggingface.co/Cactus-Compute/whistle/tree/88cb00eeb8928ddbcd410b491584f938ba030b07).
Both the complete model and its four-decoder-layer derivative (generated with
the upstream `tools/whistle_strip.py`) are supported.

```sh
python3 /path/to/whistle-esp32/tools/whistle_strip.py whistle.cact 4 whistle-d4.cact
```

| File | Bytes | SHA-256 |
| --- | ---: | --- |
| `whistle.cact` | 16,919,407 | `b6e02f048568ac5d01a2042556c658061e699acbc0aa2a1439f52f3d461dffeb` |
| `whistle-d4.cact` | 14,515,887 | `e2ccbe2d342a8438ec9a7610809ad095acdbcc359b959202fe18dc4fef66dbb1` |

Both use 16 kHz mono input, with a maximum clip duration of eight seconds in
this integration. The four-layer model reduces storage and decoder compute.
When a model cannot fit in PSRAM, the provider uses the firmware's seekable model
source. It retains control tensors in PSRAM, reads the Engram tables by row,
caches other weight tensors as needed and keeps the tied output head and a
bounded cache of frequently used matrices in memory only during decoding. This
allows smaller-memory targets to use the same model from SD storage. Keep the
storage mounted while the model is loaded. Available inference memory and clip
length determine whether transcription can complete.
The model files are maintained in the [SolarOS model Zoo](https://github.com/nilseuropa/solar_os_zoo)
as `whistle-d4-p4`, `whistle-d4-s3`, `whistle-d4-s31`, `whistle-full-p4` and
`whistle-full-s31` version `1.0.0` provider bundles.

After installing the library and copying the model onto the device:

```text
model load /sdcard/whistle-d4.cact
stt transcribe /sdcard/speech.wav --language en
stt listen --duration 5
```

A Zoo-installed release can also be loaded with `model bundle` and its
`bundle.json` path. The same `stt` commands select the resulting resident model.

## Engine provenance

The Apache-2.0 engine sources in `packages/cactus/upstream/engine` are derived
from [whistle-esp32](https://github.com/andrisgauracs/whistle-esp32/tree/383e0088d7140a89a9111aa985671190a9048aa3).
The SolarOS port adds resident per-model state, scoped allocations, cooperative
cancellation, file-backed weight access, and integer dot-product kernels for
ESP32-S3 PIE and ESP32-P4/ESP32-S31 PIE v2. The ESP32-S31 scheduler migrates
tasks using the PIE instructions to its supported CPU core.

The family registration table in `library.c` separates model format matching,
opening, closing, and task execution. A new family can share the same resident
model manager and native library lifecycle.
