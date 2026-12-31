# AGENTS.md — OpenWSG Pure SoundGrid Server WPAPI SDK

1. **Pure Server Architecture**:
   - Linux (`Linux64/XLMC`, `Linux64/XLAV`) is the **only** audio DSP engine. Never add `#ifdef _WIN32` or Windows audio/inference code to any plugin or SDK DSP header.
   - Windows (`Win64/<Plugin>.dll` + SDK's 15-line `runtime/win_stub.c`) is strictly the LV1 Control & UI Shell. Never generate `Win64/AVXProcessor.dll` or `PROJECT_WINDOWS_LIFECYCLE`.
2. **Single-Host Linux Build**:
   - Build and pack exclusively on Linux via `python3 -O -B -m wsg_sdk build` (native Linux `gcc/g++` + MinGW `x86_64-w64-mingw32-gcc/g++` with `.incbin` ELF embedding). Never call `wsl.exe` from Python and never generate decimal ASCII byte arrays for ELF images.
3. **Strict Verification Rules**:
   - Always run Python with `python3 -O -B`. Python `assert` statements are forbidden across the organization.
   - Keep `wsg_sdk/` under 3,000 lines total; all C/C++ unit tests and optional Windows `WavesLib1` control-plane checks belong in `tests/`.
   - Single branch `main` only; strict LF (`\n`) line endings on all text files.
