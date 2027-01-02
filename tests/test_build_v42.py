"""Compile tiny ELF fixtures; none of the foreign instructions or imports are executed."""
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch
from itertools import product

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from wsg_sdk import build


class BuildV42(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)

    def elf(self, source, *args, name="XLMC"):
        out = self.root / name
        subprocess.run(["gcc", "-shared", "-fPIC", "-nostdlib", "-Wl,-Bsymbolic", "-fno-builtin",
                        "-x", "c", "-", "-x", "none", *args, "-o", str(out)],
                       cwd=self.root, text=True, input=source, check=True)
        return out

    def test_undefined_dynamic_symbols_including_weak(self):
        for name in ("XLMC", "XLAV"):
            for symbol in ("pthread_create", "dlopen", "shm_open", "_dl_find_object", "__cxa_throw",
                           "arc4random", "__isoc23_strtol", "__isoc23_future",
                           "aligned_alloc", "posix_memalign", "memalign", "valloc", "pvalloc",
                           "socket", "connect", "poll", "ppoll", "pselect", "epoll_wait",
                           "fopen", "clock_nanosleep", "pthread_spin_lock", "pthread_mutex_timedlock",
                           "sem_timedwait", "fork", "system", "popen", "syscall"):
                with self.subTest(name=name, symbol=symbol):
                    out = self.elf(f'extern void f(void) __asm__("{symbol}") __attribute__((weak));'
                                   'void Run(void) { if (f) f(); }', name=name)
                    with self.assertRaisesRegex(ValueError, "forbidden undefined symbol " + symbol):
                        build.verify_linux_elf(out)

    def test_defined_symbols_and_similar_names_are_not_imports(self):
        out = self.elf("extern void dlopen_extra(void); void dlopen(void) { dlopen_extra(); }", name="XLAV")
        report = build.verify_linux_elf(out, {"dlopen"})
        self.assertTrue(report["dt_symbolic"])
        with self.assertRaisesRegex(ValueError, "ELF export mismatch"):
            build.verify_linux_elf(out, {"Run"})

    def test_loader_cannot_be_a_direct_dependency(self):
        lib = self.elf("int helper(void){return 1;}", "-Wl,-soname,ld-linux-x86-64.so.2", name="helper.so")
        out = self.elf("extern int helper(void); int Run(void){return helper();}", str(lib))
        with self.assertRaisesRegex(ValueError, r"disallowed DT_NEEDED.*ld-linux-x86-64\.so\.2"):
            build.verify_linux_elf(out)

    def versioned(self, version):
        # Link against a tiny versioned dependency, independent of the build host's glibc.
        (self.root / "version.map").write_text(f"{version} {{ global: probe; }};\n", encoding="ascii")
        lib = self.elf("int probe(void){return 42;}", "-Wl,--version-script=version.map",
                       "-Wl,-soname,libm.so.6", name="probe.so")
        return self.elf("extern int probe(void); int Run(void) { return probe(); }", str(lib))

    def test_glibc_limits_and_non_glibc_versions(self):
        strict = (2, 14)
        for version in ("GLIBC_2.2.5", "GLIBC_2.14"):
            meta = build.verify_linux_elf(self.versioned(version), strict_glibc=strict)
            self.assertEqual(meta["max_glibc_version"], version)
        elf = self.versioned("GLIBC_2.28")
        self.assertEqual(build.verify_linux_elf(elf)["glibc_versions"], ["GLIBC_2.28"])
        with self.assertRaisesRegex(ValueError, "exceeds target GLIBC_2.14"):
            build.verify_linux_elf(elf, strict_glibc=strict)
        with self.assertRaisesRegex(ValueError, "requires GLIBC_2.38, exceeds target GLIBC_2.28"):
            build.verify_linux_elf(self.versioned("GLIBC_2.38"), target_glibc=(2, 42))
        with self.assertRaisesRegex(ValueError, "non-GLIBC"):
            build.verify_linux_elf(self.versioned("GLIBCXX_3.4"))

    def test_xlav_disassembly(self):
        for insn in ("vxorps %zmm2,%zmm2,%zmm2", "vpxord %xmm20,%xmm20,%xmm20", "kortestw %k1,%k2"):
            with self.subTest(insn=insn):
                elf = self.elf(f'void Run(void) {{ __asm__("{insn}"); }}', "-mno-avx512f", name="XLAV")
                with self.assertRaisesRegex(ValueError, "AVX-512"):
                    build.verify_linux_elf(elf)
        elf = self.elf('void zmm1(void) { __asm__("vxorps %ymm1,%ymm1,%ymm1"); }', name="XLAV")
        build.verify_linux_elf(elf, {"zmm1"})

    def test_direct_and_block_compiler_policy(self):
        stage, control = self.root / "processor", self.root / "control_src"
        stage.mkdir()
        control.mkdir()
        for header in ("entries.h", "layout.h"):
            (stage / header).write_text("/* fixture */\n")
        (self.root / "probe.c").write_text("void helper(void) {}\n")
        dsp = {"entry": "probe.c", "sources": ["unit.cpp"], "isa_overrides": {"unit.cpp": "avx2"}}
        model = dict(cfg={"dsp": dsp}, repo_dir=self.root, cxx_standard=17, capacity=16, assets={},
                     linux_kernels={"Run": []}, linux_aliases={}, profile_meta={}, xlav=True)
        tools = dict(lin_cc="gcc", lin_cxx="g++")
        for direct, target in product((True, False), (None, "avx2")):
            if target:
                dsp["xlav_isa"] = target
            else:
                dsp.pop("xlav_isa", None)
            dsp["isa_overrides"]["unit.cpp"] = "x86-64" if target else "avx2"
            source = self.root / "unit.cpp" if direct else control / "block_linux_entry.cpp"
            with self.subTest(direct=direct, xlav_isa=target):
                source.write_text(f"""
                    #if defined(__AVX512F__) || defined(__EXCEPTIONS) || defined(__GXX_RTTI)
                    #error unexpected compiler settings
                    #endif
                    extern "C" double pow(double, double);
                    extern "C" __attribute__((visibility("default"))) double Run(double x) {{
                        return pow(x, 1.25);
                    }}
                """)
                with patch.object(build, "_run", wraps=build._run) as run:
                    reports = build._linux_images(dict(model, direct=direct),
                                                  tools, self.root, self.root, (2, 14))
                self.assertEqual(set(reports), {"XLMC", "XLAV"})
                for report in reports.values():
                    self.assertIn("GLIBC_2.2.5", report["glibc_versions"])
                for call in run.call_args_list:
                    args = call.args[0]
                    if "-c" in args or "control_src/block_linux_entry.cpp" in args:
                        # Inspect the compiler's effective feature macros, not the SDK flag constants.
                        mc = "-DWSG_LINUX_XLMC_EXPERIMENTAL" in args if direct else args[-1].endswith("XLMC")
                        isa = dsp["isa_overrides"]["unit.cpp"] if direct and args[0] == "g++" else target or "avx"
                        arch = [a for a in args if a.startswith("-m")]
                        macros = subprocess.check_output([args[0], *arch, "-dM", "-E", "-"], input="", text=True)
                        enabled = {f for f in ("SSE2", "AVX", "AVX2", "FMA", "F16C", "AVX512F") if f"__{f}__" in macros}
                        expected = {"SSE2"}
                        if not mc and isa != "x86-64":
                            expected.add("AVX")
                            if isa == "avx2":
                                expected.update(["AVX2", "FMA", "F16C"])
                        self.assertEqual(enabled, expected, args)
                        self.assertIn("-mno-avx512f", args)
                        self.assertIn("-fno-math-errno", args)
                        self.assertTrue(args[args.index("-include") + 1].endswith("glibc_compat.h"))
                        self.assertIn("-fno-exceptions", args)
                        if args[0] == "g++":
                            self.assertIn("-fno-rtti", args)

    def test_pe_aslr_reloc_per_fourcc_image_base_and_lossless_hex_encode(self):
        import math, shutil, struct
        b_sq4x_c = int(build._image_base("SQ4X", "control"), 16)
        b_sq4x_p = int(build._image_base("SQ4X", "processor"), 16)
        b_dfbx_c = int(build._image_base("DFBX", "control"), 16)
        self.assertEqual(len({b_sq4x_c, b_sq4x_p, b_dfbx_c}), 3)
        for base in (b_sq4x_c, b_sq4x_p, b_dfbx_c):
            self.assertGreaterEqual(base, 0x200000000)
            self.assertEqual(base & 0xFFFF, 0)

        mingw = shutil.which("x86_64-w64-mingw32-gcc")
        if mingw:
            dll = self.root / "probe.dll"
            subprocess.run([mingw, "-std=c11", "-O2", "-shared", "-static", "-s", *build.MINGW_PE_FLAGS,
                            f"-Wl,--image-base,{hex(b_sq4x_c)}", "-x", "c", "-", "-x", "none", "-o", str(dll)],
                           input="__declspec(dllexport) int ProbeFn(int x) { return x + 7; }\n",
                           text=True, check=True)
            exps, _ = build.inspect_pe(dll)
            self.assertEqual(exps, {"ProbeFn"})
            raw = bytearray(dll.read_bytes())
            pe_off, = struct.unpack_from("<I", raw, 0x3C)
            opt_off = pe_off + 24
            # Clearing DYNAMIC_BASE (0x0040) or zeroing DataDirectory[5] (.reloc) must fail closed.
            no_aslr = bytearray(raw)
            dll_chars, = struct.unpack_from("<H", no_aslr, opt_off + 70)
            struct.pack_into("<H", no_aslr, opt_off + 70, dll_chars & ~0x0040)
            bad1 = self.root / "no_aslr.dll"
            bad1.write_bytes(no_aslr)
            with self.assertRaisesRegex(ValueError, "ASLR"):
                build.inspect_pe(bad1)
            no_reloc = bytearray(raw)
            struct.pack_into("<II", no_reloc, opt_off + 112 + 5 * 8, 0, 0)
            bad2 = self.root / "no_reloc.dll"
            bad2.write_bytes(no_reloc)
            with self.assertRaisesRegex(ValueError, r"\.reloc"):
                build.inspect_pe(bad2)

        # Lossless IEEE-754 double roundtrip via float.hex() -> probes/encode.cpp std::strtod.
        (self.root / "parameter_ids.h").write_text("#pragma once\nenum { PARAM_X = 0, PROJECT_PARAMETER_COUNT = 1 };\n")
        (self.root / "layout.h").write_text(
            "#pragma once\n#include <stdint.h>\n"
            "typedef struct { double exact; uint32_t rate, mode; } ProjectCoefficients;\n"
            "static inline int project_encode(ProjectCoefficients *c, uint32_t fs, const double *v, uint32_t n, int m, int b) {\n"
            "    if (n != 1) return 0;\n    c->exact = v[0]; c->rate = fs; c->mode = m ? 2u : b ? 1u : 0u; return 1;\n}\n"
        )
        enc = self.root / "enc"
        sdk_root = Path(__file__).resolve().parents[1]
        subprocess.run(["g++", "-std=c++17", "-O2", f"-I{sdk_root / 'include'}", f"-I{self.root}",
                        "-DWSG_LINUX_XLMC_EXPERIMENTAL", "-DWSG_FIXTURE_RATE=48000",
                        str(sdk_root / "wsg_sdk/probes/encode.cpp"), "-lm", "-o", str(enc)], check=True)
        val = math.pi * 1e-7 + 1.2345678901234567
        pkt = subprocess.check_output([str(enc), "48000", "0", "0", val.hex()])
        decoded, = struct.unpack_from("<d", pkt, 0)
        self.assertEqual(decoded, val)


if __name__ == "__main__":
    unittest.main()
