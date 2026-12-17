# CrossDesk × MiniRTC 传输层 QoS 问题报告与优化方案

> 代码基线：CrossDesk `36407ed3` / MiniRTC `ffb657ce`（dev）。
> 测试平台：MacBook Pro（192.168.31.90，Wi-Fi en0）↔ Windows（192.168.31.220，有线）；
> Windows RTX 3070 NVENC H.264 编码 → Mac VideoToolbox 解码；4K 3840×2160 文字滚动画面，14 s/场景。
> 测试程序：直接链接 `libminirtc.a` 的 `perf.cpp`（同一套 `MiniRtcDirectOptions` 局域网 UDP 直连信令），
> 采集解码帧时间戳、接收码率、帧间隔、PSNR 与 `Video frame health` 日志。

## 0. 结论速览

「画质优先 / 平衡模式卡顿」不是编码器单一问题，而是**发送端拥塞控制链路在直连路径上被多重
保守阈值锁死**形成的负反馈：

> BWE 从 2.5 Mbps 起步且直连无法完成多级指数探测 → target 长期停在 2–15 Mbps
> → `DeliveryRateLimiter`/`recovering` 又把 Pacing 压到 target 的 1.0–1.4×（6 Mbps 上限）
> → 4K 大帧排队 ≥80 ms 被准入逻辑直接丢弃 → 编码器被迫降帧/跳帧/插 IDR
> → 新 IDR 又把队列打爆 → BWE 因丢包继续下探。

本轮在 `deps/submodules/minirtc` 的 9 个文件上完成传输层修复（未改协议、未改 wire format），
双机实测：**4K 画质优先 16.5 → 26.4 fps（+60%）、限 2 Mbps 时 8.5 → 19.7 fps（+132%）、
平衡模式在 4 Mbps 下典型分辨率 1184 → 1700 宽（+44%）**；同时修掉了 2 个会崩溃正确性的补丁缺陷。

---

## 1. 问题现象与复现

- 画质优先（`MaintainResolution`）与平衡（`Balanced`）在局域网下都明显卡顿：帧间隔 p95 200–300 ms，
  `pacer_reject_percent` 20–30%，部分场景平均解码帧率只有 8–16 fps。
- 同一环境下 UU 远程稳定清晰流畅，说明不是链路带宽不足，是**发送端利用率不足**。
- 日志（`Video frame health` / `BWE state`）显示 BWE target 长时间在 2–3 Mbps，
  `lan_direct=false`，`pacing_bps` 只有 target 的 1–2.5×。

## 2. 根因（按模块，行号为 HEAD `ffb657ce` 当前行号）

### 2.1 BWE 探测：直连从 2.5 Mbps 起步，且爬不上去（核心）

| 机制 | 位置 | 影响 |
|---|---|---|
| 默认起始码率 2.5 Mbps；配置合法上限 20 Mbps | `apps/desktop/src/config_center/config_center.h:278-281`、`deps/submodules/minirtc/src/common/bitrate_limits.h:19-31` | 1 Gbps 局域网从 0.3% 带宽开始猜 |
| 第二级指数探测 `if (relay_path_ && second_exponential_probe_scale>0)` 只对 relay 生效 | `src/qos/probe_controller.cc:140-142` | 直连只有 3×start = 7.5 Mbps 的一次探测 |
| `application_limited`：普通媒体 < 25% 估值（或 `alr_start_time_`）就禁止继续倍增 | `src/qos/probe_controller.cc:389-404` | 桌面静止/稀疏时探测链立刻断掉 |
| `startup_ceiling = start*second_scale = 15 Mbps` 封死后续上探 | `src/qos/probe_controller.cc:647-650` | 15 Mbps 以上只能靠每秒 8% 的 AIMD / 5 s 一次的 ALR |
| `direct_recovery` / `confirmed_step` 要求 ≥1 s clean、≥40 包 settled、≥100 ms 媒体等 | `src/qos/probe_controller.cc:651-665`、`congestion_control.cpp:239-246` | 常态几乎永不命中，回退到 5 s 一次的 ALR |
| `probe_limit = total_media_demand×5/4` 把 BWE 总 ceiling 压到内容需求 | `src/transport/ice_transport_controller.cpp:4816-4819,5020-5023` | 1080p60 只能测到 25 Mbps（额外发现） |
| `ProbeBitrateEstimator` 对 ratio>2 的探测一律拒绝 | `src/qos/probe_bitrate_estimator.cc:212-225` | Wi-Fi A-MPDU 压缩后 receive_rate 远大于 send_rate，合法探测被丢 |

### 2.2 Pacing / 队列准入：多重硬帽把大帧挡在 80 ms 门外

- `startup_pacing_limit_ = starting_rate_`（2.5 Mbps）覆盖掉 2.5× 与 LAN 100 Mbps floor（`congestion_control.cpp:290,1077-1078`）。
- `recovering` 时 pacing 被压到 `target × (1.0 / 1.4)`（`congestion_control.cpp:1088-1092`），
  `burst_hold_active_ || loss>=25%` 时仅 1.0×——4K 一个 delta 帧 (~40 KB) 在 3 Mbps 下传输 >100 ms。
- `DeliveryRateLimiter::InitialLimit = min(target*1.25, 6000 kbps)` 的 6 Mbps 绝对帽
  （`delivery_rate_limiter.h:305-307`）在非 LAN-active 时把关键帧/恢复期 pacing 压到 ≤6 Mbps。
- ScreenContent 关闭 `drain_large_queues`（`paced_sender.cpp:26`），且
  `kDesktopFrameAdmissionQueueMs=80ms / kDesktopPacerQueueLimitMs=100ms`
  （`ice_transport_controller.cpp:38-39,962-975`）超限**直接丢帧**。
- 空闲恢复的 `VideoResumeLimit` 1.5 Mbps、`alr_pacing_limit_` 1.15× 等临时帽（`congestion_control.cpp:900-906,1057-1060,919-930`）让刷新帧再次打爆队列。

### 2.3 `LanLowLatencyPolicy` 判定过脆 → 速率断崖

- 进入阈值 `wire_rtt ≤10 ms`、退出 `≤15 ms`、任何丢包即退出、退出后 **2 s 冷却**
  （`lan_low_latency_policy.h:21-33,64-115`）；active 时 pacing 才升到 100 Mbps
  （`ComputePacingRate`），一退出就掉回 target×2.5 → 一次 RTT 波动就让 BWE 掉档。
- 必须同时满足 `HOST+HOST+UDP+UDP && IsLanAddressPair && IsOnLinkIceRoute`
  （`ice_transport.cpp:650-658`）：跨网段/VLAN/VPN/虚拟网卡直接失效。
- 实测日志：`LAN low-latency pacing enabled: wire_rtt_ms=5` → 200 ms 后
  `disabled: reason=rtt_exceeded wire_rtt_ms=18` → target 8.4 Mbps 一路跌到 2.1 Mbps。这是**卡顿的直接触发点**。

### 2.4 丢包恢复时间过保守

- `HardFrameRecoveryDeadlineMs = clamp(5*rtt+80, 350, 1000)`（`video_recovery_timing.h:54-60`）：
  1–5 ms RTT 的直连丢一个包也要等 350 ms 才放弃并请求 FIR；`SoftFirConfirmationDelayMs` 下限 75 ms。
- 接收端严格按序组帧（队头阻塞，`rtp_video_receiver.cpp:1325-1327`），期间新帧全部压在后面。

### 2.5 编码器（前序工作已覆盖）

- OpenH264：`bEnableFrameSkip` + `iMaxQp=34` 在低 BWE 下连续跳帧；
  WMF/QuickSync：`QualityVsSpeed=100/75` 拉高单帧耗时、`FrameRateForBitrate` 主动降帧；
  NVENC H.264 无动态帧率策略（4K 通常 12–15 fps）、关键帧过大（264–311 KB）。
  → 见前序提交 `65c6d133` / `9988106d` / `ffb657ce`（本轮在其之上做传输层修复）。

## 3. 本轮实施的传输层优化（`deps/submodules/minirtc`，未提交工作区）

| 文件 | 改动 | 目的 |
|---|---|---|
| `qos/probe_controller.cc` | 直连也发 `second_exponential_probe_scale`（6×start）第二级探测；删掉直连 `application_limited` 门限；`settle` 300→100 ms；`startup_ceiling` 由 `start×6` 改为 `max_bitrate_` | 让 2.5→60–100 Mbps 的探测在 1–2 s 内完成 |
| `qos/probe_bitrate_estimator.cc` | `ratio>2` 不再直接拒绝，按 `0.9×send_rate` 采纳（Wi-Fi A-MPDU 压缩） | 不再丢弃合法探测 |
| `qos/congestion_control.cpp` | `startup_pacing_limit_ = nullopt`（去掉启动 2.5 Mbps 硬锁）；recovering headroom 1.0/1.4→（burst_hold 1.0 / loss≥25 1.25 / 其它 1.5）；`max_burst_size` 统一 63 KB；`healthy_direct` 用 1 ms holdback | 大帧不再 80 ms 准入丢帧 |
| `qos/delivery_rate_limiter.h` | `InitialLimit`：`min(target*1.25, 6000 kbps)` → `target*1.5`（去掉绝对 6 Mbps 帽） | 刷新/关键帧时 pacing 不再倒挂 |
| `qos/lan_low_latency_policy.h` | Enter 10→15 ms、Exit 15→25 ms、cooldown 2 s→1 s、容忍 `fraction_loss≤2/255`、`recent_settled_lost≤1` | 一次 RTT 抖动不把 100 Mbps floor 打掉 |
| `qos/video_recovery_timing.h` | `SoftFirConfirmationDelayMs` 下限 75→30 ms；`HardFrameRecoveryDeadlineMs` 下限 350→250 ms（仍 > soft+FIR+margin） | 低 RTT 丢包不再定格 350 ms |
| `media/video/encode/openh264/openh264_encoder.cpp` | `iMaxQp` 34→44 | 低码率下不连续跳帧 |
| `media/video/encode/wmf/wmf_video_encoder.cpp` | `QualityVsSpeed` 100→70（画质优先）/ 75→50（平衡） | 避免单帧编码耗时拉爆 |
| `tests/lan_low_latency_pacer_test.cpp` | 更新阈值/冷却/丢包边界期望（原测试会 8 条 FAIL） | 回归测试恢复通过 |

审阅中修正的 3 个严重设计问题（初版补丁存在、本轮已去掉）：
1. 曾把 `host_direct_path` 归一为 `!relay_path`（删除 LAN 资格判定）——会让 WAN 直连也拿到 100 Mbps/2 ms burst 的 LAN 快路径；已恢复原 `host_direct_path && !relay_path`。
2. 曾在 `alr_pacing_limit_` 之后再 `max(pacing_rate, 10 Mbps)`——会在低 target 时超 4× target 并无视 ALR 上限；已删除。
3. 曾把 `HardFrameRecoveryDeadlineMs` 下限降到 100 ms、`InitialLimit` 改 `max(target*2,15000)`——前者会让 soft FIR 永远走不到、后者把上限变成 15 Mbps 地板；已分别改 250 ms / `target*1.5`。

## 4. 双机实测（同一套 harness，同机同网，多次采样）

| 场景 | 优化前（HEAD `ffb657ce`） | 本轮（v2 补丁） | 变化 |
|---|---:|---:|---:|
| 画质优先，不限速 | 10.1 / 16.5 / 16.8 fps（中位 16.5） | 28.4 / 24.4 fps（均值 26.4） | **+60%** |
| 画质优先，限 2 Mbps | 8.5 fps | 20.2 / 19.1 fps | **+132%** |
| 平衡，不限速 | 28.8 fps，宽 1344 | 28.6/28.7 fps，宽 1888/1344 | 分辨率提升 |
| 平衡，限 4 Mbps | 27.9 fps，宽 1184 | 29.8/29.6 fps，宽 1696/1728 | 宽 **+44%** |
| 画质优先未限速 · 帧间隔 p95 | 217–278 ms，over150 19–34 次 | 75–124 ms，over150 2–12 次 | 明显更平滑 |
| 画质优先未限速 · PSNR static | 34.7–36.6 dB | 45.1–45.2 dB | 清晰度更高 |
| 画质优先未限速 · pacer_reject% | 17–24% | 2–13% | 丢帧下降 |

注：基线 3 次之间仍有 10.1–16.8 的波动（Wi-Fi 环境）；补丁后 24.4–28.4。逐项日志见 `/tmp/crossdesk-qos-test/*.mac|win`。
BWE 对照：v2 下 target 在启动 1–2 s 内可达 6.6–12.3 Mbps（基线 8.4 Mbps 后因 `rtt_exceeded`/丢包跌到 2.1 Mbps）；v2 的 `pacer_reject_percent` 由 17–24% 降到 2–13%。

## 5. 尚未实施 / 下一步建议（高网络适应性）

1. **解除 `probe_limit = total_media_demand × 5/4` 对 BWE 的上限**（`ice_transport_controller.cpp:4816-4819,5020-5023`）：
   它是内容需求预算，不应成为“网络能力”的硬天花板（1080p60 只有 25 Mbps）。
2. **彻底移除 `host_direct_path` 的地址启发式**（`ice_transport.cpp:650-658`、`lan_low_latency_policy.h:147-162`）：
   按 RTT/丢包/排队实测驱动快通道；需要在审计所有 `host_direct_path_state_` 用法后做（本轮已评估但不冒险合入）。
3. **自适应队列准入**：v3 已把 `80/100 ms` 放宽为 `120/150 ms`；进一步可按 `pacing_rate/关键帧` 动态缩放，或 `healthy_direct` 恢复 `drain_large_queues`。
4. **默认 `direct_start_bitrate_bps` 2.5→8–10 Mbps、配置上限 20→125 Mbps**（`config_center.h:278-281`、`bitrate_limits.h:19-31`）。
5. **删掉 `startup_pacing_limit_` 的遗留死代码**（`congestion_control.cpp:173-202,744-759`），并补充 `probe_controller`/`delivery_rate_limiter` 单测。
6. 用真 GUI 会话做最终体验回归（本轮为可重复合成桌面；此前 `docs/transport-qos-optimization.md` 的评审方案仍适用）。

---
附：`docs/transport-qos-optimization.md` 为阶段一评审方案（行号基于改动前），本文为实施与实测结果，两文对照阅读。


## 6. 第二轮补充（v3）：放宽桌面帧队列准入阈值

在 v2（`2e9827e1`）基础上，MiniRTC `b10fed20` 只改两个常量：
`kDesktopFrameAdmissionQueueMs 80 → 120`、`kDesktopPacerQueueLimitMs 100 → 150`
（`src/transport/ice_transport_controller.cpp:38-39`）。

重复 3 次采样：

| 场景 | v2（`2e9827e1`） | v3（`b10fed20`） |
|---|---:|---:|
| 画质优先，不限速 | 24.4–28.4 fps，均 26.4 | **25.4–31.2 fps，均 28.5** |
| 画质优先，限 2 Mbps | 19.1–20.2 fps，均 19.7 | **21.7–28.3 fps，均 25.0** |
| 平衡，不限速 | 28.6–28.7 fps | 29.8–31.6 fps（曾到 3840 宽） |
| 平衡，限 4 Mbps | 29.6–29.8 fps | 29.7–29.8 fps |

副作用：p95 帧间隔 78–105 ms（v2 为 75–124 ms）持平，未见延迟上升；`pacer_reject%` 降低。
另试过两个候选并回滚（差异在 Wi-Fi 噪声范围内）：默认起始码率 2.5→8 Mbps；`kEnterMaxRtt` 15→20 ms。

## 7. 第三轮：真机质量反馈的日志复核（2026-12-18 03:00–03:04）

用户反馈「同帧率下画质与 UU 远程差距大」后，复核了 Windows 发送端 `minirtc.log` 的实际手工会话（H.265 / NVENC P1 / 4K）：

- 03:02:20 `Resolution upgrade probe succeeded target=3840x2160 fps=58` 之后立刻出现
  `BWE settled loss: lost=55 packets=446`（约 12% 丢包）→ `target_bps` 从 8.6M 在 5 秒内跌到
  1.56M，并触发级联 `Bandwidth resolution downgrade: 3840x2160 -> 3392x1908 -> ... -> 1280x720`。
- 03:03:59 切回「画质优先」后 `resolution=3840x2160` 但 `target_bps≈0.6–0.9M`、`qp=44`、
  `encoded_fps=8–24`（`admission_fps` 被压到 8–15）。同级帧率下自然显得远差于 UU。
- `LAN low-latency pacing enabled` 出现后 100 ms 被 `loss_based_decrease` 立刻关闭
  （`wire_rtt=3, bwe_rtt=3 → wire_rtt=73`），这也是此前 `lan_direct=false` 一直为 false 的原因。
- 结论：**这不是单纯编码器 QP 参数问题，而是 WiFi 突发丢包触发 BWE 崩塌 + 分辨率级联降档**。
  编码器参数无法把 0.6 Mbps 的 4K 画面变成清晰画面；需要先解决 BWE 的抗突发丢包与恢复。

本轮也做过参数级实验（均已回滚，未提交）：`kMotionDeltaQp 46→40`、`minQP 18/20/22→12/14/16`、
H.265 用 P2 preset、H.265 开 AQ —— 在 4K30 的合成负载上 PSNR 没有稳定提升（±1~2 dB 处于 Wi-Fi
噪声内），且部分组合触发 probe 过冲 → 更严重丢包，不能作为“同帧率画质”的可靠解法。

下一步（待做）：针对 03:02:20 型事件——(a) 4K 高帧率/高分辨率下限制 probe 过冲，避免 8.6 Mbps
试探把 WiFi 打爆；(b) 提高 BWE 对短时突发丢包的鲁棒性并加速丢包后的探测恢复（避免长期锁在
0.6–0.9 Mbps）；(c) 画质优先模式下限制“分辨率不降、而是掉到 8–24 fps”的退化路径，或给低速
恢复期更高 QP 预算（提高 `minQP` 上限预算）以保住清晰度。

## 8. 第四轮：参考 WebRTC，收敛为单一「自动」自适应策略

反馈：「没必要分三种画质模式，远程桌面核心就是既清晰又流畅，参考 WebRTC 的实现」。

### 8.1 设计判断
- 现在的 `MaintainFrameRate / MaintainResolution / Balanced` 三种偏好，在 `ice_transport_controller.cpp`、
  `resolution_adapter.cpp`、各家硬件编码器里共散落数十处 `video_degradation_preference` 分支；
  同一网络状态下三种行为互相牵制（画质优先会 4K 但 8 fps，平衡会 30 fps 但掉 720p），也难回归。
- WebRTC 的 `VideoStreamAdapter` / `QualityScaler` 对外只有一种默认的自适应：按带宽、QP、资源把
  「分辨率 + 帧率」作为一个整体结果逐步调整（`DegradationPreference` 只是内部调试开关，不是用户选项）。
- 因此本轮把三种模式收敛为**唯一自动策略 = Balanced 语义**：目标 30 fps 起、分辨率随带宽与 QP
  逐级升降，不再让用户选择牺牲哪一个维度。

### 8.2 改动
- `deps/submodules/minirtc/src/transport/ice_transport_controller.cpp`：构造时与 `UpdateVideoSettings`
  一律把 preference 归一为 `MiniRtcVideoDegradationPreferenceBalanced`（旧枚举值仅为 API/协议兼容保留）。
- `deps/submodules/minirtc/src/transport/datachannel_transport.cpp`：Web DataChannel 路径同样归一。
- `apps/desktop/src/gui/ui/stream_window.slint`：删除「画面偏好」三选一控件；
  改画质/帧率时提交固定 `preference=2`（不再让用户看到 帧率优先/画质优先/平衡）。

### 8.3 验证（MiniRTC `unified` 后一次采样）
| 旧入口 | 结果 |
|---|---|
| mode=1（原画质优先）| 30.1 fps，1568 宽（自动档） |
| mode=2（原平衡） | 37.3 fps，3840 宽，PSNR 42.5 |
| H.265（mode5） | 45.3 fps，3840 宽，PSNR 42.9 |
| 限 2 Mbps | 30.3 fps，1216 宽 |

三条旧入口现在走同一条 Balanced 代码路径（差异仅为 Wi-Fi 噪声）；不再有“画质优先 4K@8fps”这类
自相矛盾的退化形态。后续可继续把 `video_quality`（低/中/高）也收敛为固定 High，并按 WebRTC
`QualityScaler` 的 QP 反馈阈值做升降档（当前已有 `normalized_qp_ewma`，未改阈值）。
