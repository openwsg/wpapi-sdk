# OpenWSG WPAPI SDK（`v1.0.0`）

[English](README.md) | 简体中文

OpenWSG WPAPI SDK 是一套面向 **Waves SoundGrid V17+** Linux 服务器与 **Waves eMotion LV1 / SuperRack** 宿主的开源 C11/C++20 插件开发套件、Linux 单主机交叉构建工具链与实时音频验收测试引擎。

它用于帮助音频开发者完成从插件编写、声明式参数/界面配置、单机一键编出 Linux 算子与 Windows 控制壳，到上线前实时安全性（零分配、零锁、硬件周期上限）自动化验证的完整链路。

> **当前状态：** 早期版本（`v1.0.0`），仍在持续开发中，接口、ABI 与工具链尚未稳定，暂不建议直接用于关键现场演出。欢迎提交 PR、反馈问题，尤其需要更多型号 SoundGrid 服务器、LV1 / SuperRack 版本与不同主机环境的实机测试。
>
> **范围声明：** 本仓库仅包含插件 SDK、构建与验证工具链及公开 ABI 头文件，**不包含**任何绕过、破解或规避 Waves / eMotion LV1 授权验证、激活或 DRM 的代码或工具。在 Waves 官方宿主中加载插件需要用户自行持有合法的官方授权。

## 架构设计

SoundGrid 本身将控制面与音频计算面分开：Windows 宿主负责界面交互、预设与自动化控制，Linux SoundGrid 服务器负责硬实时音频处理。本 SDK 在构建期和运行期都严格落实这一分层：

```text
Windows x64 宿主（eMotion LV1 / SuperRack）
  ├── Win64/<Plugin>.dll                 LV1 矢量界面、Coefs 参数编码、遥测显示、下发 ELF 镜像
  └── Win64/GenericMultiCoreProcessor.dll  SDK 共享 15 行路由哑桩（Windows 端零音频 DSP 运算）
                │
                │  Coefs / States / 遥测数据 / 内嵌 Linux ELF 镜像
                ▼
Linux x86-64 SoundGrid 服务器（SCHED_FIFO 硬实时音频线程）
  └── Linux64/XLMC（及可选 XLAV）        100% 纯 Linux x86-64 编译运行的插件 DSP 算子
                │
                │  可选：Pure-SHM v3（/dev/shm/openwsg_accel_v3）
                ▼
openwsg-acceld（可选外部算力守护进程，见 openwsg/wsg-firmware）
  └── 独立隔离物理 CPU 核或异步 GPU 引擎，承接重型 DSP / AI 推理
```

几个核心设计边界：

- **DSP 只面向 Linux**：插件音频代码 100% 在 Linux x86-64 下编译与运行（`Linux64/XLMC` 基础镜像及可选 `Linux64/XLAV` AVX2/FMA 镜像），不编译 Windows 音频处理器（无 `Win64/AVXProcessor.dll`），算子源码严禁出现 `#ifdef _WIN32` 分支。
- **Linux 单主机一键出包**：在单台 Linux 主机（原生或 WSL2）上即可通过原生 GCC 编译 Linux ELF 算子、通过 MinGW-w64 交叉编译 Windows x64 控制壳与路由哑桩、用 `.incbin` 嵌入 ELF 镜像、生成二进制 `Coefs` 测试包、封存 Git 溯源并输出确定性无源码 `-release.zip`。
- **兼容原厂服务器，按需扩展外部算力**：纯本地 DSP 插件可直接运行在未修改的原厂 SoundGrid V17+ 服务器上；重型算法或神经网络插件可通过 Pure-SHM v3 卸载到 `openwsg-acceld`，且后端选择在加载期一次性锁死（`wsg_backend_route.h`），演出期间绝不跨后端热切换。
- **业务插件仓零构建脚本**：插件仓库不需要维护自己的 Python/Shell 构建胶水，只需声明 `plugin.yaml` 与 Waves `Contents/` XML，构建、打包、卫生检查和准入验收统一委托 `python3 -O -B -m wsg_sdk`。

## 主要功能

### 实时 Linux DSP 运行时（`include/native/`、`include/sfwp/`）
- **两种 DSP 编写模式**：
  - `block` 模式（`sfwp/block.hpp`、`sfwp/dsp.hpp`）：基于 `sfwp::AudioView` 实现 C++ `process_block(...)`，内置参数访问与平滑斜坡，适合 EQ、滤波器、动态处理等常规效果器。
  - `direct` 模式（`native/wsg_process.h`）：直接实现 C11 `WsgProcess` 入口及自定义 `Coefs`/`States` 内存布局，适合底层极致优化、自定义状态结构或异步算力卸载。
- **严格 ELF 隔离**：强制开启 `-Wl,-Bsymbolic`、静态链接 C++ 运行时，动态依赖仅限 `libc.so.6` 与 `libm.so.6`，`GLIBC` 上限锁定 `2.28`（`--strict-glibc` 可收紧至 `2.14`）以适配原厂 V17 服务器环境。
- **硬实时安全原语**：作用域级 MXCSR FTZ/DAZ 保护（`wsg_rt_guard.h`）、多格式（`fmt=1/3/4`）缓冲区步长与边界校验（`wsg_buffer_checks.h`）、非法参数或采样率下的 Fail-Silent 静音保护、等延迟旁通环（`wsg_bypass.h`）以及因果窗口微切片步进器（`wsg_stepper.h`）。

### Windows LV1 / SuperRack 控制与界面外壳（`runtime/control/`、`include/gui/`）
- **声明式 Waves V17 资源解析**：解析 `Info.xml`、`AlgXML`、`ParamXML`、`GUIXML`、`ProcessXML`、`Presets`、`PageTable`、`ToolbarXML`，自动合成缺省壳资源，减少手工维护样板 XML。
- **HiDPI 矢量界面**：内置 `GraphicStream` 绘图流（`sfwp/graphic_stream.hpp`）与矢量控件库（`gui/control_renderer.hpp`、`gui/viewport_transform.hpp`），不依赖第三方 GUI 库即可原生支持 LV1 100% / 200% 缩放。
- **场景预设与 API3 通信**：支持 `SETUP_A`/`SETUP_B` 双库 `XPst` XML 场景编解码与 Schema 校验、支持计数器回绕安全的 `Coefs` 交付、可选 Live Lock 以及 64 字节 `Wp17Api3Call` JSON-RPC（`sfwp/mini_json.hpp`）。
- **多版本 `WavesLib` 适配**：宿主版本元信息全部抽离在声明式配置表（`docs/waves_profiles.json` 与 `profiles/waves_v17.json`）中，通过 `--waveslib X.Y.Z` 即可无源码修改地重定位至 Waves V17.1.42–17.4.67（以及后续 V18+ 配置）。

### 远程遥测、表头与 Cue Link 监听
- **无锁 DMA 遥测回传**：基于 Seqlock + CRC32 帧结构，提供峰值/RMS/削波/增益衰减/RTA 遥测（`wsg_telemetry_wsgt.h`）、频谱帧（`wsg_spectrum_wsg2.h`）以及算力后端状态与负载遥测（`wsg_compute_telemetry.h`）。
- **Cue Link 监听总线**（`wsg_cue_link.h`、`sfwp/cue_link.hpp`）：会话级共享内存耳机监听总线，支持单段 Solo / 侧链试听，天然与主扩（PA）及双机热备参数同步表（`openwsg_sync.json`）隔离。

### 可选异步算力卸载（Pure-SHM v3）
- **跨进程传输 ABI**（`wsg_compute_abi.h`）：80 槽位、64 字节对齐的 POSIX 共享内存区，提供 4 KiB 请求 / 16 KiB 回复透明业务载荷、带代际隔离的无锁 SPSC 邮箱以及 `WSG_BACKEND_AUTO` GPU 优先路由。
- **加载期路由锁死**（`wsg_backend_route.h`）：实例在准备期一次性锁定 `ACCELD`、`LOCAL`、`BYPASS_OFFLINE` 或 `NO_QUOTA`，运行期绝不切换后端。
- **可加载引擎 ABI v2**（`wsg_accel_engine_abi.h`）：插件无关的外部算力引擎接口，支持 CPU 批处理与异步 GPU（`submit_batch` / `poll_completed`）引擎接入 `openwsg/wsg-firmware`。

### 单机工具链与 6 门禁独立验收（`wsg_sdk`）
- **`build` 与 `pack`**：单机完成 Linux ELF + MinGW Win64 交叉编译、原生二进制 `Coefs` 夹具生成、Git 溯源封存、去源码确定性 `-release.zip` 打包及负向篡改自检（`--verify-negatives`）。
- **`admit`**：非短路执行 6 项独立门禁并绑定 12 项密码学溯源字段——无源码 ZIP 检查、溯源摘要绑定、注册表与不可变台账策略、XML 与夹具一致性、ELF64/PE32+ 静态审计（105 项 `WP_*` 导出与 `.incbin` ELF 逐字节校验），以及在 26 个 `LD_PRELOAD` 实时拦截钩子下执行 48/96 kHz（`fmt=1/4`）实速回放（零堆分配/锁/文件 I/O/休眠/C++ 异常）、`EAGAIN` 线程创建阻塞免疫、0 Hz 毒化输入 Fail-Silent、MXCSR 还原、非正规数稳定性（`< 1.25`）与 3.0 GHz 硬件周期红线校验。
- **`bench`、`hygiene`、`locate`**：固定 8 样本与变长块（`1, 7, 8, 31, 32, 64, 193`）3.0 GHz 性能基准、零 `assert`/纯 LF/禁 WIN32 DSP 仓库卫生检查，以及 `sdk_lock.json` 版本锁核验。

## 内置参考插件与 LV1 实机界面

仓库在 [tests/ref_plugins](tests/ref_plugins) 下自带 3 款通过 CI 全量验证的参考插件：

- [`ref_block`](tests/ref_plugins/ref_block)（`OpenWSG Mini Filter`，`block` 模式）：2 阶状态变量滤波器（LP/HP/BP），带 EQ 曲线回读（`project_eq.hpp`）与 Freq/Q 交互式 XY 面板。
- [`ref_direct`](tests/ref_plugins/ref_direct)（`OpenWSG Native Gain`，`direct` 模式）：最小 C11 `WsgProcess` 增益算子与自定义 `layout.h`。
- [`ref_stream_offload`](tests/ref_plugins/ref_stream_offload)（`StreamOffload`，`direct` 模式）：基于 Pure-SHM v3 的 Mode-B 异步波形卸载示例（192 帧跳长、支持最高 120 帧回调、512 样本等延迟干声自动旁通）。

`OpenWSG Mini Filter`（`tests/ref_plugins/ref_block`）在 Waves eMotion LV1 中的实际运行界面：

![OpenWSG Mini Filter 在 Waves eMotion LV1 中运行](docs/lv1_mini_filter.png)

## 环境要求

构建主机（Linux x86-64 或 WSL2）：

- Python 3.11+ 与 `PyYAML`
- `gcc` / `g++`（建议 11+）
- `x86_64-w64-mingw32-gcc` / `x86_64-w64-mingw32-g++`（`mingw-w64`）
- `binutils`（`readelf`、`objdump`）

```sh
sudo apt-get install -y build-essential mingw-w64 binutils python3 python3-yaml
```

目标运行环境：

- **SoundGrid Linux 服务器**：x86-64 ELF64，`GLIBC <= 2.28`（`--strict-glibc` 可收紧至 `<= 2.14`），`DT_SYMBOLIC`，动态依赖仅限 `libc.so.6` 与 `libm.so.6`。
- **控制宿主**：Windows x64 Waves V17+（[docs/waves_profiles.json](docs/waves_profiles.json) 已注册 17.1.42–17.4.67）。

## 快速开始

```sh
git clone https://github.com/openwsg/wpapi-sdk.git
cd wpapi-sdk
export WPAPI_SDK="$PWD"

# 1. 运行仓库卫生检查与全部 60 项测试（包含所有参考插件构建与验包）
python3 -O -B -m wsg_sdk hygiene --repo . --tracked-only
python3 -O -B -m unittest discover -s tests -v

# 2. 编译、测速并验收内置 block 模式参考插件
python3 -O -B -m wsg_sdk build tests/ref_plugins/ref_block \
  --out /tmp/ref_block_out --strict-glibc --pack-zip

python3 -O -B -m wsg_sdk bench /tmp/ref_block_out/OpenWSG-Mini-Filter-release.zip

# 完整 6 门禁发布验收（传入包含 SFFL 的注册表，如 openwsg/wpapi-marketplace）：
python3 -O -B -m wsg_sdk admit /tmp/ref_block_out/OpenWSG-Mini-Filter-release.zip \
  --provenance /tmp/ref_block_out/provenance.json \
  --registry /path/to/wpapi-marketplace/registry/registry.json --strict-glibc
```

## 插件目录结构与 `plugin.yaml`

业务插件仓库仅需声明式配置、Waves `Contents/` 描述文件、纯 Linux DSP 源码与可选 UI 头文件：

```text
my-plugin/
├── plugin.yaml
├── sdk_lock.json
├── Contents/          # Info.xml、manifest.yaml、Resources/（AlgXML、ParamXML、ProcessXML、GUIXML、Presets）
├── src/               # 纯 Linux x86-64 DSP（禁止 #ifdef _WIN32）
└── ui/                # 可选矢量界面（project_view.hpp / project_panel.hpp）
```

最小 `plugin.yaml` 示例（`block` 模式）：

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

## CLI 命令

所有工具通过 `python3 -O -B -m wsg_sdk` 调用，输出结构化 JSON：

```sh
python3 -O -B -m wsg_sdk build [repo] --out DIR [--waveslib X.Y.Z] [--strict-glibc] [--pack-zip]
python3 -O -B -m wsg_sdk pack [repo] --release-dir DIR
python3 -O -B -m wsg_sdk admit <zip> --provenance FILE [--registry FILE] [--ledger FILE] [--strict-glibc]
python3 -O -B -m wsg_sdk bench <bundle_or_zip>
python3 -O -B -m wsg_sdk hygiene --repo DIR [--tracked-only]
python3 -O -B -m wsg_sdk locate [--sdk DIR] [--lock FILE]
```

可选 Windows `WavesLib1` 控制壳与句柄泄漏真机校验（需本机安装 Waves V17+）：

```powershell
$env:OPENWSG_WAVES_PLUGINS_DIR = "C:\Program Files (x86)\Waves\Plug-Ins V17"
py -3 -O -B tests/waveslib_host/check_control_shell.py --require-waveslib path\to\plugin-release.zip
py -3 -O -B tests/waveslib_host/check_control_lifecycle.py path\to\Plugin.bundle --cycles 128
```

## 目录结构与配套仓库

- `include/` — 公开 C11/C++20 头文件（`native/`、`sfwp/`、`gui/`）。
- `runtime/` — 静态 C++17 Win64 控制壳、Linux `block` 入口封装、`glibc` 垫片及 15 行 `win_stub.c`。
- `wsg_sdk/` — Python 构建、打包、验收、基准与卫生检查工具链及 C11 `probes/` 拦截探针。
- `profiles/` 与 `docs/` — 平台 ABI 配置表与详细架构文档（[docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)）。
- `tests/` — C11/C++20 头文件与实时单测、参考插件及 Windows `WavesLib1` 控制壳验证脚本。

OpenWSG 配套开源仓库（`v1.0.0`，`GPL-3.0-or-later`）：

- **`openwsg/wpapi-plugin-template`** — 可直接作为起点的最小插件工程模板（`StarterGain`）。
- **`openwsg/wpapi-marketplace`** — 插件身份注册表、能力策略与不可变发布台账。
- **`openwsg/wsg-firmware`** — 外部 Linux 算力守护进程（`openwsg-acceld`），用于 Pure-SHM v3 CPU/GPU 算力卸载。

## 参与贡献与硬件测试

项目目前仍处于早期迭代阶段，缺乏足够多样的真实设备验证。非常欢迎提交代码、报告 Bug，或补充不同型号 SoundGrid 服务器、不同 `WavesLib` / LV1 / SuperRack 版本下的实测报告。提交 PR 前请先通过 `python3 -O -B -m wsg_sdk hygiene --repo . --tracked-only` 与 `python3 -O -B -m unittest discover -s tests`。

## 许可证

采用 **GPL-3.0-or-later** 开源协议，完整条款见 [LICENSE](LICENSE)。

*Waves*、*SoundGrid*、*eMotion LV1* 与 *SuperRack* 为 Waves Audio Ltd. 的商标。本项目为独立开源项目，与 Waves Audio Ltd. 无关联或背书关系。
