# OpenWSG Pure SoundGrid Server WPAPI SDK — Architecture & Contract Reference

## 1. Core Architectural Invariants

1. **Exclusive Linux Audio Data Plane (`Linux64/XLMC` + optional `XLAV`)**
   - All real-time audio DSP and asynchronous model inference compile and execute **100% on Linux x86-64** (`-fPIC -fvisibility=hidden -Wl,-Bsymbolic -Wl,--exclude-libs,ALL`, `GLIBC_2.28` ceiling, zero `libstdc++.so.6` / `libgcc_s.so.1` dynamic dependencies).
   - Plugin DSP translation units forbid `#ifdef _WIN32` (enforced by `wsg_sdk hygiene`) and assert `#ifndef __linux__ #error` at compile time.
2. **Pure Windows LV1 Control & UI Shell (`Win64/<Plugin>.dll` + 15-line `runtime/win_stub.c`)**
   - `Win64/<Plugin>.dll` handles Waves eMotion LV1 V17+ UI rendering, parameter/preset `Coefs` encoding, remote DMA telemetry readback (`WP_ReadMetersSend` / `WP_ReadMetersReceive`), `WP_PluginAPI3` JSON-RPC, and `.incbin`-embedded `XLMC`/`XLAV` image delivery.
   - `Win64/GenericMultiCoreProcessor.dll` is automatically cross-compiled from `runtime/win_stub.c` (sample size `12,800 B`; admission cap `131,072 B`). `Win64/AVXProcessor.dll` is abolished; `WP_PreScan` and `WP_ProcessWithInputFromAlg` return `SFWP_UNSUPPORTED`.
3. **Single-Host Linux Build & Deterministic Packaging (`python3 -O -B -m wsg_sdk`)**
   - Native Linux `gcc/g++` + `x86_64-w64-mingw32-gcc/g++` produces `.bundle`, native `fixtures/*.bin`, `provenance.json`, and deterministic source-free `<Plugin>-release.zip` in a single pass with zero `wsl.exe` calls and zero Python `assert` statements.
4. **Compute Service Unavailable -> Equal-Latency Auto-Bypass**
   - `include/native/wsg_async.h` (`sf_async_range_valid`, `sf_async_compute_valid`) validates `[apply_start, apply_end)` intervals and 4-generation task identity (`instance_gen`, `binding_gen`, `model_gen`, `history_gen`).
   - `include/native/wsg_bypass.h` enforces equal-latency dry alignment, mute priority, stereo-linked channel sync, and automatic dry pass-through whenever async compute is unavailable.

---

## 2. Public Header Surface (`include/`)

| Header | Role |
|---|---|
| `native/wsg_audio_buffer.h`, `native/wsg_buffer_checks.h`, `native/wsg_process.h` | 32-byte `WsgAudioBuffer` ABI (`fmt=1` SG17 tag1 float32, `fmt=3` PCM16, `fmt=4` float32), pointer/stride validation, and `WsgProcess` / `WsgLinuxAuxiliary` signatures |
| `native/wsg_bypass.h`, `native/wsg_latency.h` | Equal-latency dry alignment ring, `D = 0` / `D > 0` soft/auto bypass selector, `WsgDelayPlan` sample-delay rounding |
| `native/wsg_async.h` | 4-generation resource lifetime (`SfResourceLifetime`) and ticket-authenticated async job queue (`SfAsyncQueue`) |
| `native/wsg_rt_guard.h`, `native/wsg_stepper.h` | Fail-silent output recovery, MXCSR scope, coefficient caching and causal window processing |
| `native/wsg_compute_telemetry.h` | An optional 16-word WSGC segment alongside the original 50-word WSGT. Both must have matching even sequences and epochs. |
| `native/wsg_backend_route.h` | Load-time once-only backend route state machine (`UNBOUND -> ACCELD | LOCAL | BYPASS_OFFLINE | NO_QUOTA`), preventing runtime cross-backend switching. |
| `native/wsg_compute_abi.h`, `native/wsg_accel_engine_abi.h` | C11/C++ firmware Pure-SHM v3 (80 slots, transparent 4 KiB request / 16 KiB reply payloads, `WSG_BACKEND_AUTO`, `wsg_arena_alive`, PID+pidns `owner_token` crash-pin reclamation) and loadable Engine ABI v2 (`wsg_accel_engine_v2`, including optional `build_calibration_request`). The daemon runs outside the SDK. |
| `native/wsg_meter.h` | `WsgTelemetryFrame` (`WSGT` v1) & `WsgSpectrumHeader` (`WSG2` v2 Q8.8/FP32) dual-ended DMA anti-tear seqlock (`seq` / `seq_commit` pre-invalidation + 32-bit atomic word transport) + bypass-reason packing |
| `native/wsg_route.h`, `native/wsg_memory.h`, `native/wsg_transport.h`, `native/wpapi_control.h`, `native/wpapi3.h` | V17 `Coefs`/`States`/`ExternalReq` route contract, `Wp17Buffer` / `Wp17Location` DMA descriptors, and 64-byte `Wp17Api3Call` ABI |
| `native/wsg_cue_link.h`, `sfwp/cue_link.hpp` | Session-local lock-free control-plane shared-memory bus for PA-safe headphone Solo / Sidechain Audition |
| `sfwp/dsp.hpp`, `sfwp/block.hpp`, `sfwp/block_native.hpp` | Pure Linux `block`-mode DSP views, channel normalization, and `sfwp::Ramp` |
| `sfwp/host_controls.hpp`, `sfwp/mini_json.hpp`, `sfwp/graphic_stream.hpp`, `gui/*` | Win64 LV1 control state, zero-dependency JSON-RPC 2.0 parser, HiDPI vector `GraphicStream` validator & control renderer |

---

## 3. Declarative Plugin Project Contract (`plugin.yaml`)

- **`direct` mode** (`dsp.mode: direct`):
  - `layout.h` defines `ProjectCoefficients`, `ProjectHistory`, `PROJECT_LATENCY` (or `PROJECT_LATENCY_RULE`), `PROJECT_ACCEPTS`, and `project_encode` (or `project_encode_at`).
  - Optional telemetry: `#define PROJECT_TELEMETRY_OFFSET_WORDS ...` and `#define PROJECT_TELEMETRY_WORDS ...` (or `PROJECT_TELEMETRY_SEGMENTS`).
    Encode `wsg_current_binding_epoch()` for WSGT/WSGC. Keep it separate from `PROJECT_STAMP_HISTORY`: a setup recall can advance the binding epoch without resetting audio history.
  - Linux DSP sources (`dsp.entry` + `dsp.sources`) compile exclusively into `Linux64/XLMC` (& `XLAV`).
- **`block` mode** (`dsp.mode: block`):
  - `src/block_algorithm.hpp` defines `struct Effect : NativeDescription` and compiles **exclusively on Linux** (`never` included in Win64 control TUs).
  - Optional Win64 control hooks:
    - `project_delay.hpp`: `int projectDelay(const SfParams&) noexcept` for parameter-dependent latency;
    - `project_eq.hpp`: `float projectEqResponse(const SfParams&, float hz) noexcept` for `WP_GetEqCurveData`;
    - `#define PROJECT_TELEMETRY_TAIL_WORDS <N>`: binds the trailing `N` 32-bit words of `States` as a remote telemetry DMA segment at `WP_CreateInstance` time;
    - `project_view.hpp` (`ProjectView::detach() noexcept`) & `project_panel.hpp` for custom vector UI panels.

`XLMC` always targets baseline x86-64 (SSE2). `dsp.xlav_isa` selects `avx` (default) or `avx2` (with FMA and F16C) for `XLAV`. Direct-mode `dsp.isa_overrides` apply only to individual `XLAV` sources. Neither image enables AVX-512.

```yaml
sync:
  local_monitor_params: ["PARAM_SOLO_*", "PARAM_AUDITION_*", "PARAM_SOLO_GAIN", "PARAM_CUE_ROLE"]
  trigger_params: ["PARAM_RESET"]
```

Each case-sensitive name or glob must match a ParamXML `Name`. The two groups must be disjoint. The builder writes sorted, unique, zero-based indices (numeric XML resource order, then document order) to `Contents/Resources/openwsg_sync.json` before hashing and packaging. Omitted groups default to empty arrays, including when `sync` is absent.

---

## 4. Unified CLI & Independent 6-Gate Admission

```bash
PYTHONPATH=/path/to/wpapi-sdk python3 -O -B -m wsg_sdk hygiene --repo . --tracked-only
PYTHONPATH=/path/to/wpapi-sdk python3 -O -B -m wsg_sdk locate --sdk /path/to/wpapi-sdk --lock sdk_lock.json
PYTHONPATH=/path/to/wpapi-sdk python3 -O -B -m wsg_sdk build . --out build/release --profile release --pack-zip --verify-negatives
PYTHONPATH=/path/to/wpapi-sdk python3 -O -B -m wsg_sdk admit build/release/<Plugin>-release.zip \
  --provenance build/release/provenance.json \
  --registry /path/to/wpapi-marketplace/registry/registry.json \
  --ledger /path/to/wpapi-marketplace/ledger/releases.json \
  --require-ledger \
  --out build/release/admission_report.json
```

`wsg_sdk admit` executes all 6 non-short-circuiting gates:
1. `no_plugin_source_in_release_zip` — forbids C/C++ sources and `Win64/AVXProcessor.dll`;
2. `build_provenance_binding` — binds all 12 provenance digests (`source_commit`, `sdk_commit`, `bundle_sha256`, `zip_sha256`, `contract_sha256`, `fixtures_sha256`, `verifier_sha`, `policy_rev`, `registry_sha256`, etc.);
3. `registry_and_ledger_policy` — enforces trusted marketplace FourCC/GUID/bundle identity, `async_compute` policy, and immutable release ledger;
4. `contract_and_fixture_binding` — cross-checks `Info.xml`, `manifest.yaml`, `AlgXML`, `ParamXML`, `ProcessXML`, and binary `Coefs` fixtures;
5. `elf_and_pe_static_gate` — audits ELF64 `DT_SYMBOLIC`, `DT_NEEDED`, `GLIBC_2.28` ceiling, PE32+ `105` `ordinary_wp.csv` exports, Win64 stub <= `131,072 B`, and `.incbin` ELF byte parity;
6. `linux_rt_preload_and_tempo_replay` checks each Linux nsPI route at supported 48/96 kHz rates, formats 1 and 4, with 26 thread-local hooks, EAGAIN, poisoned outputs at 0 Hz, MXCSR restoration and paired normal/subnormal input (median ABBA/BAAB ratio below 1.25).

`build` seals rate-specific Coefs (including the 0 Hz packet) in `fixtures/fixtures_manifest.json` under `fixtures_sha256`. A direct layout rejecting 0 Hz in its encoder can implement `PROJECT_SET_TEST_RATE(ptr, hz)` for the fixture generator. `bench` accepts the ZIP or `build/<Plugin>.bundle` with the corresponding `fixtures/` and `contract/` next to `build/`. A detached factory bundle carries no test packets.

Both reports include `cpu_cycles_3ghz` (thread CPU nanoseconds capped at elapsed TSC time, then multiplied by three) and `wall_cycles_3ghz` (TSC calibrated against `CLOCK_MONOTONIC`). Admission uses the capped CPU time: default eight-frame p99 <= 36,000 (or <= 150,000 for always-on `cross_instance_coeff` local SIMD pools) and worst single callback over tempo, default, stress and active <= 225,000 at 48 kHz or 135,000 at 96 kHz. Set `rt_active` at the top level of `plugin.yaml` or inside `dsp` to a mapping of ParamXML names to in-range values. Omitted parameters use defaults. Active runs 384 eight-frame calls per route, rate and format under all 26 hooks. A single CPU peak overrun with no other failures can trigger one `peak_recheck` with fresh state; both attempts are retained, without assigning a cause. Use `--physical-sgs` or `--no-peak-recheck` to disable this. Skipped replay and looser budgets are diagnostic only. Bench also measures 1, 7, 8, 31, 32, 64 and 193 frames without applying eight-frame limits.

## 5. Control and compute contracts

`compute` is optional. Supply `topology`, an ordered, distinct `backends` list and `fault_policy` (`bypass_dry`, `mute_smooth` or `hold_safe_coeffs`).

| Topology | Allowed backends | Timing |
|---|---|---|
| `sample_block` | `host_cpu_direct` | Inline |
| `causal_window` | `host_cpu_direct`, `acceld_isolated_cpu`, `acceld_gpu` | Causal windows |
| `cross_instance_coeff` | All four, including `host_cpu_simd_pool` | `delay_samples` = 0 |
| `waveform_stream` | `acceld_isolated_cpu`, `acceld_gpu` | `delay_samples - hop_frames - lookahead_frames - xfade_margin_frames >= 32` |

Marketplace registry capabilities have a stricter policy. Every active row must supply both `topology` and `fault_policy`. If a processor declares `compute`, its two fields must agree with those in the registry.

| Registry topology | Allowed `fault_policy` | `async_compute` |
|---|---|---|
| `sample_block` | `bypass_dry`, `mute_smooth` | false or absent |
| `causal_window` | `bypass_dry`, `mute_smooth` | optional boolean |
| `cross_instance_coeff` | `hold_safe_coeffs` | optional boolean |
| `waveform_stream` | `bypass_dry` | true |

For Live Lock, define `PROJECT_LIVE_LOCK_INDEX` and a `constexpr unsigned PROJECT_LIVE_LOCKED_INDICES[]` in the project control header. A single protected parameter may instead use `PROJECT_LOCKED_TIER_INDEX`. `PROJECT_TRIGGER_INDEX` is optional. Live Lock only guards panel gestures and internal preset edits. Host writes, FIT, A/B and scene recall can change locked values and the lock itself. Host recall clears the momentary trigger in both banks.

A new telemetry relocation generation retires a pending read even if the host restores the previous offset. The Cue Link 160-byte block keeps its layout; writers use the two reserved words as independent millisecond stamps. After 50 ms a writer is presumed dead. All peers sharing a block should use the same timestamp protocol.
