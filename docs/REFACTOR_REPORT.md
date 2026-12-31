# OpenWSG WPAPI SDK 1.0.0 发行说明

Linux 负责编译、封装和运行 DSP，Windows 只加载控制壳、界面和路由桩。
`wsg_sdk` 使用 `openwsg-pure-server-v1.0` 准入策略。插件使用声明式
`plugin.yaml` 和 `Contents/`，无需自带任何构建脚本。

| 范围 | v1.0.0 能力 |
|---|---|
| 声明与兼容 | 顶层 `compute` 进入处理器契约；`sync` 生成 `openwsg_sync.json`；注册表中的活跃条目必须声明 `topology` 与 `fault_policy`；`--waveslib` 依据已注册的 V17+ Profile 生成控制壳，平台规则抽离至 `profiles/waves_v17.json`。 |
| 控制与界面 | DPI 函数绑定到实例，画布各自缓存版本；拒绝双符号数值、越界 JSON 数字和非法笔画；移除 Windows 本地音频处理器路径。 |
| 控制参数 | Coefs 按版本号与目标版本的无符号差值判断交付顺序，计数器回绕后迟到的旧回调不会覆盖新版本；可选 Live Lock 仅限制面板手势与内部预设加载，宿主写入和场景召回仍可更新参数。 |
| 电表遥测 | 只有最外层调用能发起读取；重定位或重新绑定后丢弃旧请求读数；WSGT 与 WSGC 的序号和代次均匹配才一起提交。 |
| 原生接口 | `wsg_backend_route.h` 提供加载期一次锁死路由状态机；`wsg_compute_abi.h` 提供 Pure-SHM v3（80 槽位、4 KiB/16 KiB 透明载荷、`WSG_BACKEND_AUTO`、`wsg_arena_alive`）；`wsg_accel_engine_abi.h` 提供 Engine ABI v2（CPU/异步批处理 GPU）；`wsg_meter.h` 拆分为 `wsg_meter_math.h`、`wsg_telemetry_wsgt.h`、`wsg_spectrum_wsg2.h` 三个正交头文件与兼容伞头。[T4 示例](../tests/ref_plugins/ref_stream_offload/) 通过 Pure-SHM v3 接入 `acceld`，每跳 192 帧，前瞻 16 帧，预留 64 帧交叉淡化，服务不可用时干声旁通保持 512 样本等延迟。 |
| 工具链 | `--strict-glibc` 将 GLIBC 版本上限收紧至 2.14；回放包纳入 `fixtures_manifest.json` 摘要；自动合成省略的 4 份 Waves V17 默认壳资源（`ProcessXML/1000.xml`、`DAEFlags/1000.xml`、`resource_config.yaml`、`extensions.txt`）；`admit` 通过 26 个钩子检查实时路径，按 3.0 GHz 折算周期判定拓扑预算；`bench` 覆盖固定块和变长块。 |

运行 [README](../README.md) 中的 Linux 全套测试以及可选的 Windows 控制壳和生命周期检查。
参考项目覆盖 `direct`、`block` 和 `waveform_stream`；主机回调模拟不能替代物理服务器验收。
能力矩阵、计时门槛和契约细节见[架构说明](ARCHITECTURE.md)。
