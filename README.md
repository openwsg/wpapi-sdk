# OpenWSG WPAPI SDK (`v1.0.0`)

English | [简体中文](README.zh-CN.md)

OpenWSG WPAPI SDK is an open-source C11/C++20 SDK, single-host cross-compiler, and real-time verification suite for developing third-party audio plugins that run natively on **Waves SoundGrid V17+** Linux servers and **Waves eMotion LV1 / SuperRack** hosts.

It gives audio developers a self-contained way to write Linux real-time DSP code, define parameters and HiDPI vector UIs declaratively, compile both the Linux server binaries and the Windows control shell from a single Linux machine, and test real-time safety before loading anything on live hardware.

> **Status:** Early release (`v1.0.0`) under active development. APIs, ABIs, and tooling are still evolving and are not yet considered production-stable. Contributions, issue reports, and testing on additional SoundGrid servers, LV1/SuperRack builds, and host setups are welcome.
>
> **Scope:** This repository contains only the plugin SDK, build/verification toolchain, and public ABI headers. It does **not** contain any Waves or eMotion LV1 licensing, activation, DRM, or authorization bypass code. Loading plugins in official Waves hosts requires valid licenses from Waves Audio Ltd.

## Architecture

SoundGrid separates control from audio processing: the mixing host on Windows manages the UI, presets, and automation, while the Linux SoundGrid Server executes real-time audio callbacks. This SDK enforces that boundary strictly at both build time and runtime:

```text
Windows x64 Host (eMotion LV1 / SuperRack)
  ├── Win64/<Plugin>.dll                 LV1 UI, Coefs encoding, telemetry display, ELF delivery
  └── Win64/GenericMultiCoreProcessor.dll  Shared 15-line SDK route stub (zero Windows audio DSP)
                │
                │  Coefs / States / Telemetry / Embedded ELF images
                ▼
Linux x86-64 SoundGrid Server (SCHED_FIFO real-time audio threads)
  └── Linux64/XLMC (+ optional XLAV)     Plugin DSP compiled strictly for Linux x86-64
                │
                │  Optional: Pure-SHM v3 (/dev/shm/openwsg_accel_v3)
                ▼
openwsg-acceld (optional sidecar daemon from openwsg/wsg-firmware)
  └── Isolated CPU workers or async GPU engines for heavy DSP / AI inference
```

Key architectural choices:

- **Linux-only DSP**: Plugin DSP sources compile and run exclusively on Linux x86-64 (`Linux64/XLMC` baseline and optional `Linux64/XLAV` AVX2/FMA build). Windows audio DSP (`Win64/AVXProcessor.dll`) is not supported, so plugin code contains zero `#ifdef _WIN32` branches.
- **Single-host Linux build**: A single Linux machine (native or WSL2) compiles the Linux ELF processors with native GCC, cross-compiles the Windows x64 LV1 control shell and route stub with MinGW-w64, embeds the Linux ELF images via `.incbin`, generates native binary `Coefs` fixtures, seals Git provenance, and packs a deterministic, source-free `-release.zip`.
- **Factory server compatible, optional offload**: Pure DSP plugins run directly on unmodified stock SoundGrid V17+ servers. Heavy DSP or neural-network plugins can optionally offload inference to `openwsg-acceld` over Pure-SHM v3; backend choice locks once at load time (`wsg_backend_route.h`) and never switches mid-show.
- **Zero build scripts in plugin repos**: Plugin repositories do not maintain their own Python or shell build glue—they declare `plugin.yaml` and Waves `Contents/` XML, and delegate build, pack, hygiene, and admission to `python3 -O -B -m wsg_sdk`.

## Features

### Real-Time Linux DSP Runtime (`include/native/`, `include/sfwp/`)
- **Two DSP programming models**:
  - `block` mode (`sfwp/block.hpp`, `sfwp/dsp.hpp`): write a C++ `process_block(...)` function on `sfwp::AudioView` with typed parameter access and smoothing ramps—suited for EQ, filter, dynamics, and standard effects.
  - `direct` mode (`native/wsg_process.h`): implement the C11 `WsgProcess` entry point and custom `Coefs`/`States` layouts directly—suited for low-level optimizations, custom state structs, or async compute offload.
- **Strict ELF isolation**: enforces `-Wl,-Bsymbolic`, static C++ runtime linking, dynamic linkage restricted to `libc.so.6` and `libm.so.6`, and a `GLIBC_2.28` ceiling (`GLIBC_2.14` with `--strict-glibc`) for stock V17 server compatibility.
- **Real-time safety primitives**: scoped MXCSR FTZ/DAZ guards (`wsg_rt_guard.h`), audio buffer stride/alignment/format checks (`fmt=1/3/4`, `wsg_buffer_checks.h`), fail-silent zeroing on invalid input or sample rate, equal-latency bypass rings (`wsg_bypass.h`), and causal window steppers (`wsg_stepper.h`).

### Windows LV1 / SuperRack Control & UI Shell (`runtime/control/`, `include/gui/`)
- **Declarative Waves V17 resources**: parses `Info.xml`, `AlgXML`, `ParamXML`, `GUIXML`, `ProcessXML`, `Presets`, `PageTable`, `ToolbarXML`, and synthesizes omitted boilerplate shell resources automatically.
- **HiDPI vector UI**: built-in `GraphicStream` canvas (`sfwp/graphic_stream.hpp`) and vector control primitives (`gui/control_renderer.hpp`, `gui/viewport_transform.hpp`) supporting native 100% and 200% LV1 scaling without external UI frameworks.
- **Scene/preset state & API3**: two-bank `SETUP_A`/`SETUP_B` `XPst` XML state codec with schema validation, counter-wraparound-safe `Coefs` delivery, optional Live Lock, and 64-byte `Wp17Api3Call` JSON-RPC (`sfwp/mini_json.hpp`).
- **Multi-version `WavesLib` targeting**: host version metadata lives in declarative profiles (`docs/waves_profiles.json` and `profiles/waves_v17.json`), allowing `--waveslib X.Y.Z` retargeting across Waves V17.1.42–17.4.67 (and future V18+ profiles) without modifying plugin source.

### Telemetry, Metering & Cue Link
- **Lock-free DMA telemetry**: seqlock + CRC32 framing for peak/RMS/clip/GR/RTA metering (`wsg_telemetry_wsgt.h`), spectrum readback (`wsg_spectrum_wsg2.h`), and offload backend/quota status (`wsg_compute_telemetry.h`).
- **Cue Link monitoring bus** (`wsg_cue_link.h`, `sfwp/cue_link.hpp`): session-scoped shared-memory solo/audition bus for headphone monitoring that stays isolated from the main PA output and hot-standby state sync (`openwsg_sync.json`).

### Optional Async Compute Offload (Pure-SHM v3)
- **Transport ABI** (`wsg_compute_abi.h`): 80-slot, 64-byte-aligned POSIX shared memory arena with transparent 4 KiB request / 16 KiB reply payloads, generation-fenced lock-free SPSC mailboxes, and `WSG_BACKEND_AUTO` GPU-first routing.
- **Load-time route lock** (`wsg_backend_route.h`): binds an instance once at prepare/load time (`ACCELD`, `LOCAL`, `BYPASS_OFFLINE`, or `NO_QUOTA`) so live audio never hot-switches backends.
- **Loadable Engine ABI v2** (`wsg_accel_engine_abi.h`): plugin-agnostic interface for external CPU batch and async GPU (`submit_batch` / `poll_completed`) compute engines hosted by `openwsg/wsg-firmware`.

### Single-Host Toolchain & 6-Gate Admission (`wsg_sdk`)
- **`build` & `pack`**: native Linux ELF + MinGW Win64 cross-compilation, native binary `Coefs` fixture generation, Git provenance sealing, deterministic source-free `-release.zip` packaging, and optional negative tamper self-tests (`--verify-negatives`).
- **`admit`**: runs 6 non-short-circuiting gates binding 12 provenance digests—source-free ZIP check, provenance binding, registry/ledger policy, XML-to-fixture contract parity, ELF64/PE32+ static audit (`105` `WP_*` exports and `.incbin` ELF byte parity), and full Linux route replay at 48/96 kHz (`fmt=1` and `fmt=4`) under a 26-hook `LD_PRELOAD` interposer (zero heap allocs, locks, file/socket I/O, sleeps, or C++ throws), `EAGAIN` pthread-blocking test, 0 Hz poison fail-silent test, MXCSR restoration, subnormal stability (`< 1.25`), and 3.0 GHz hardware cycle limits.
- **`bench`, `hygiene`, `locate`**: fixed-8 and variable-block (`1, 7, 8, 31, 32, 64, 193`) 3.0 GHz cycle benchmark, AST zero-`assert`/LF/no-WIN32-DSP repository hygiene check, and `sdk_lock.json` verification.

## Example Plugin in Waves eMotion LV1

The repository includes three CI-verified reference plugins under [tests/ref_plugins](tests/ref_plugins):

- [`ref_block`](tests/ref_plugins/ref_block) (`OpenWSG Mini Filter`, `block` mode): 2-pole state-variable filter (LP/HP/BP) with EQ curve readback (`project_eq.hpp`) and interactive Freq/Q XY pad.
- [`ref_direct`](tests/ref_plugins/ref_direct) (`OpenWSG Native Gain`, `direct` mode): minimal C11 `WsgProcess` gain processor with custom `layout.h`.
- [`ref_stream_offload`](tests/ref_plugins/ref_stream_offload) (`StreamOffload`, `direct` mode): Mode-B waveform offload over Pure-SHM v3 (192-frame hops, up to 120-frame callbacks, 512-sample equal-latency dry auto-bypass).

`OpenWSG Mini Filter` (`tests/ref_plugins/ref_block`) loaded in Waves eMotion LV1:

![OpenWSG Mini Filter running in Waves eMotion LV1](docs/lv1_mini_filter.png)

## Requirements

Build host (Linux x86-64, native or WSL2):

- Python 3.11+ and `PyYAML`
- `gcc` / `g++` (11+ recommended)
- `x86_64-w64-mingw32-gcc` / `x86_64-w64-mingw32-g++` (`mingw-w64`)
- `binutils` (`readelf`, `objdump`)

```sh
sudo apt-get install -y build-essential mingw-w64 binutils python3 python3-yaml
```

Target runtime:

- **SoundGrid Linux Server**: x86-64 ELF64, `GLIBC <= 2.28` (`<= 2.14` with `--strict-glibc`), `DT_SYMBOLIC`, dynamically linked only against `libc.so.6` and `libm.so.6`.
- **Control Host**: Windows x64 Waves V17+ (`WavesLib` 17.1.42–17.4.67 registered in [docs/waves_profiles.json](docs/waves_profiles.json)).

## Quick Start

```sh
git clone https://github.com/openwsg/wpapi-sdk.git
cd wpapi-sdk
export WPAPI_SDK="$PWD"

# 1. Run repository hygiene and full test suite (60 tests, including all reference plugins)
python3 -O -B -m wsg_sdk hygiene --repo . --tracked-only
python3 -O -B -m unittest discover -s tests -v

# 2. Build, benchmark, and admit the reference block-mode plugin
python3 -O -B -m wsg_sdk build tests/ref_plugins/ref_block \
  --out /tmp/ref_block_out --strict-glibc --pack-zip

python3 -O -B -m wsg_sdk bench /tmp/ref_block_out/OpenWSG-Mini-Filter-release.zip

# Full 6-gate release admission (pass a registry containing SFFL, e.g. openwsg/wpapi-marketplace):
python3 -O -B -m wsg_sdk admit /tmp/ref_block_out/OpenWSG-Mini-Filter-release.zip \
  --provenance /tmp/ref_block_out/provenance.json \
  --registry /path/to/wpapi-marketplace/registry/registry.json --strict-glibc
```

## Plugin Structure & `plugin.yaml`

A plugin repository contains only declarative config, Waves `Contents/` metadata, Linux DSP code, and optional UI headers:

```text
my-plugin/
├── plugin.yaml
├── sdk_lock.json
├── Contents/          # Info.xml, manifest.yaml, Resources/ (AlgXML, ParamXML, ProcessXML, GUIXML, Presets)
├── src/               # Pure Linux x86-64 DSP (no #ifdef _WIN32)
└── ui/                # Optional HiDPI vector panel (project_view.hpp / project_panel.hpp)
```

Minimal `plugin.yaml` (`block` mode):

```yaml
schema: 1
plugin_id: MYEQ
repository: openwsg/my-plugin
bundle_name: My Plugin.bundle
release_zip: My-Plugin-release.zip
compute:
  topology: sample_block # sample_block | causal_window | cross_instance_coeff | waveform_stream
  backends: [host_cpu_direct]
  fault_policy: bypass_dry
  delay_samples: 0
dsp:
  mode: block
  xlav: true
  min_sample_rate: 44100
  cxx_standard: 17
  include_dirs: [src]
```

## CLI Reference

All commands run via `python3 -O -B -m wsg_sdk` and emit structured JSON:

```sh
python3 -O -B -m wsg_sdk build [repo] --out DIR [--waveslib X.Y.Z] [--strict-glibc] [--pack-zip]
python3 -O -B -m wsg_sdk pack [repo] --release-dir DIR
python3 -O -B -m wsg_sdk admit <zip> --provenance FILE [--registry FILE] [--ledger FILE] [--strict-glibc]
python3 -O -B -m wsg_sdk bench <bundle_or_zip>
python3 -O -B -m wsg_sdk hygiene --repo DIR [--tracked-only]
python3 -O -B -m wsg_sdk locate [--sdk DIR] [--lock FILE]
```

Optional Windows `WavesLib1` control-shell and handle-leak verification (requires Waves V17+ installed):

```powershell
$env:OPENWSG_WAVES_PLUGINS_DIR = "C:\Program Files (x86)\Waves\Plug-Ins V17"
py -3 -O -B tests/waveslib_host/check_control_shell.py --require-waveslib path\to\plugin-release.zip
py -3 -O -B tests/waveslib_host/check_control_lifecycle.py path\to\Plugin.bundle --cycles 128
```

## Repository Layout & Companion Repositories

- `include/` — Public C11/C++20 headers (`native/`, `sfwp/`, `gui/`).
- `runtime/` — Static C++17 Win64 control shell, Linux `block` wrapper, `glibc` shim, and 15-line `win_stub.c`.
- `wsg_sdk/` — Python build, pack, admit, bench, and hygiene toolchain + C11 `probes/` interposers.
- `profiles/` & `docs/` — Platform ABI profiles and detailed design spec ([docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)).
- `tests/` — C11/C++20 header/RT tests, reference plugins, and Windows `WavesLib1` host verifiers.

Companion OpenWSG repositories (`v1.0.0`, `GPL-3.0-or-later`):

- **`openwsg/wpapi-plugin-template`** — Minimal starter plugin repository (`StarterGain`) ready to use as a template.
- **`openwsg/wpapi-marketplace`** — Plugin identity registry, capability policy, and immutable release ledger.
- **`openwsg/wsg-firmware`** — Out-of-process Linux compute daemon (`openwsg-acceld`) for Pure-SHM v3 CPU/GPU offload.

## Contributing & Hardware Testing

The project is still experimental and needs broader real-world validation. Pull requests, bug reports, and test logs from different SoundGrid Server models, `WavesLib` / eMotion LV1 / SuperRack versions, and Linux/Windows setups are very welcome. Before opening a PR, run `python3 -O -B -m wsg_sdk hygiene --repo . --tracked-only` and `python3 -O -B -m unittest discover -s tests`.

## License

Licensed under **GPL-3.0-or-later**; see [LICENSE](LICENSE).

*Waves*, *SoundGrid*, *eMotion LV1*, and *SuperRack* are trademarks of Waves Audio Ltd. This project is independent and not affiliated with or endorsed by Waves Audio Ltd.
