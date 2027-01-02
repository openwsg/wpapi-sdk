"""Native C++ header contracts and the v4.2 fault engine fixture."""
from pathlib import Path
import subprocess
import tempfile
import unittest


class TestNativeHeaders(unittest.TestCase):
    def _run_fixture(self, name):
        sdk = Path(__file__).resolve().parents[1]
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / name
            subprocess.run([
                "g++", "-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror", "-Iinclude",
                "-fno-exceptions", "-fno-rtti", "-fno-math-errno", "-mno-avx512f",
                "-include", "runtime/linux/glibc_compat.h", f"tests/linux_rt/{name}.cpp", "-o", exe,
            ], cwd=sdk, check=True, timeout=90)
            subprocess.run([exe], cwd=tmp, check=True, stdout=subprocess.PIPE, timeout=30)

    def test_bypass_v42(self):
        self._run_fixture("test_bypass_v42")

    def test_rt_guard_stepper_and_companion(self):
        self._run_fixture("rt_headers_test")

    def test_c11_rt_headers_and_async_valid_probe(self):
        sdk = Path(__file__).resolve().parents[1]
        with tempfile.TemporaryDirectory() as tmp:
            for name in ("rt_headers_test", "valid_probe"):
                exe = Path(tmp) / f"{name}_c11"
                subprocess.run([
                    "gcc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-pedantic",
                    "-Iinclude", "-fno-math-errno", "-mno-avx512f",
                    f"tests/linux_rt/{name}.c", "-pthread", "-lm", "-o", exe,
                ], cwd=sdk, check=True, timeout=90)
                subprocess.run([exe], cwd=tmp, check=True, stdout=subprocess.PIPE, timeout=30)

    def test_meter_split_headers_standalone_c11_and_cpp20_pedantic(self):
        sdk = Path(__file__).resolve().parents[1]
        cases = (
            (
                "wsg_meter_math.h",
                "WsgMeterBlock blk; wsg_meter_init_block(&blk, 2u, 48000u, 60u);\n"
                "wsg_meter_update_peak_rms(&blk.channels[0], 0.5f, 0.25f, -3.0f);\n"
                "return wsg_meter_linear_to_dbfs(blk.channels[0].peak_linear, -120.0f) < 0.0f ? 0 : 1;",
            ),
            (
                "wsg_telemetry_wsgt.h",
                "WsgTelemetryFrame buf, out; float pk[2] = {0.5f, 0.25f}, rms[2] = {0.2f, 0.1f};\n"
                "wsg_telemetry_write(&buf, 1u, 1u, WSG_TELEM_FLAG_PEAK, 2u, pk, rms, 0u, -1.0f, 0u, 0);\n"
                "return wsg_telemetry_read_checked(&buf, sizeof(buf), 1u, 0u, &out) == WSG_TELEM_OK ? 0 : 1;",
            ),
            (
                "wsg_spectrum_wsg2.h",
                "unsigned char buf[256]; WsgSpectrumHeader hdr; float rta[4] = {-12.0f, -6.0f, -3.0f, -24.0f}, out[4];\n"
                "size_t n = wsg_spectrum_write(buf, sizeof(buf), 1u, 1u, WSG_TELEM_FLAG_RTA, WSG_SPECTRUM_FMT_Q8_8,\n"
                "                              1u, 0, 0, 0u, 0.0f, 4u, rta, 0u, 0, 0u, 0);\n"
                "return (n > 0u && wsg_spectrum_read_checked(buf, n, 1u, 0u, &hdr, out, 4u, 0, 0u, 0, 0u) == WSG_TELEM_OK) ? 0 : 1;",
            ),
            (
                "wsg_meter.h",
                "uint32_t f = wsg_telemetry_pack_bypass_flags(WSG_TELEM_FLAG_PEAK, 1u, 9u);\n"
                "return (wsg_telemetry_unpack_auto_bypass_blocks(f) == 9u && wsg_spectrum_total_bytes(WSG_SPECTRUM_FMT_F32, 4u, 0u, 0u) > 0u) ? 0 : 1;",
            ),
            (
                "wsg_compute_abi.h",
                "WsgSlotSpec sp = {WSG_MODE_A, WSG_BACKEND_AUTO, 48000u, 1u, 192u, 512u, wsg_fnv1a64(\"openwsg.test\"), 0u};\n"
                "WsgReply r; memset(&r, 0, sizeof r); r.seq = 1u; r.finished_ns = 100u; r.session_id = 1u;\n"
                "r.slot_generation = 1u; r.binding_epoch = 1u; r.status = WSG_REPLY_OK; r.payload_bytes = 64u;\n"
                "return (WSG_ABI_VERSION == 3 && WSG_BACKEND_AUTO == 0 && !wsg_arena_alive(0) && sp.engine_id_hash != 0u && "
                "wsg_reply_envelope_valid(&r, 1u, 1u, 1u, 1u, 200u, 64u)) ? 0 : 1;",
            ),
            (
                "wsg_backend_route.h",
                "WsgRouteState st; wsg_route_reset(&st);\n"
                "if (wsg_route_bind_once(&st, false, true) != WSG_ROUTE_LOCAL) return 1;\n"
                "if (wsg_route_bind_once(&st, true, true) != WSG_ROUTE_LOCAL) return 2;\n"
                "wsg_route_reset(&st);\n"
                "if (wsg_route_bind_once(&st, true, true) != WSG_ROUTE_ACCELD) return 3;\n"
                "wsg_route_mark_no_quota(&st);\n"
                "return (wsg_route_kind(&st) == WSG_ROUTE_NO_QUOTA && wsg_route_bind_once(&st, false, true) == WSG_ROUTE_NO_QUOTA) ? 0 : 4;",
            ),
            (
                "wsg_accel_engine_abi.h",
                "WsgAccelEngineV2 e; memset(&e, 0, sizeof e); e.abi_version = WSG_ACCEL_ENGINE_ABI_VERSION;\n"
                "e.struct_size = (uint32_t)sizeof(e); e.backend_kind = WSG_ENGINE_BACKEND_CUDA;\n"
                "e.mode_mask = WSG_ACCEL_MODE_BIT_A | WSG_ACCEL_MODE_BIT_B;\n"
                "e.capabilities = WSG_ENGINE_CAP_ASYNC_SUBMIT; e.cost_units_per_lane = 4u;\n"
                "return (e.abi_version == 2u && e.struct_size == sizeof(WsgAccelEngineV2)) ? 0 : 1;",
            ),
        )
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            for hdr, body in cases:
                for cc, std, ext in (("gcc", "c11", ".c"), ("g++", "c++20", ".cpp")):
                    with self.subTest(header=hdr, std=std):
                        src = work / f"{Path(hdr).stem}_{std.replace('+', 'p')}{ext}"
                        exe = src.with_suffix("")
                        src.write_text(f'#include "native/{hdr}"\nint main(void) {{\n{body}\n}}\n', encoding="utf-8")
                        subprocess.run(
                            [cc, f"-std={std}", "-O2", "-Wall", "-Wextra", "-Werror", "-pedantic",
                             f"-I{sdk / 'include'}", str(src), "-lm", "-o", str(exe)],
                            cwd=work, check=True, timeout=60,
                        )
                        subprocess.run([str(exe)], cwd=work, check=True, timeout=15)
