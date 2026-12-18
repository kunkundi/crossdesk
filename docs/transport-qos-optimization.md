# CrossDesk & MiniRTC 网络传输路径审阅报告与优化方案

> 状态说明（2026-12-18）：本文是阶段一评审/方案，行号基于改动前代码。
> 实际落地的传输层补丁与双机实测见 `docs/qos-optimization-report.md`。

> 审阅分支：`dev`（CrossDesk + `deps/submodules/minirtc`）  
> 核心目标：定位局域网/高带宽直连场景下「画质优先」与「平衡模式」严重卡顿、带宽利用不足的根因，并将传输策略统一重构为 **Direct（直连）vs Relay（中继）** 两态自适应模型。

---

## 一、背景与核心结论

### 1.1 问题现象
在本地局域网测试两台机器时，CrossDesk 的**画质优先（`MaintainResolution`）**和**平衡模式（`Balanced`）**均出现严重卡顿、掉帧，无法充分利用局域网高带宽；而同等环境下 UU 远程画面清晰且流畅度极高。

### 1.2 核心根因
CrossDesk 桌面端本身**未**引入局域网码率上限或单窗渲染阻塞（UDP Socket 缓冲区已设为 4MB，RTP 重传缓存 10001 包，FEC 零丢包时冗余为 0，均非瓶颈）。

卡顿与带宽利用不足由 **MiniRTC 内部三条机制叠加形成的负反馈死循环** 导致：

1. **BWE 爬坡极慢 + Pacing 多层硬限速**：初始码率仅 `2.5 Mbps`，直连探测（Probe）被大幅节流；同时 `LanLowLatencyPolicy` 极易因单包丢失或短暂抖动退出并进入 2 秒冷却，退出后 `DeliveryRateLimiter` 将 Pacing 速率硬帽压到 **`6 Mbps`**。
2. **Pacer 关闭大队列排空 + 80ms 严苛准入丢帧**：屏幕共享模式关闭了 `drain_large_queues`，且只要 Pacer 预期排队时间 `>= 80 ms` 即直接丢弃新采集帧。Pacing 被限速后，高画质大帧（I 帧 / 大 P 帧）瞬间打爆队列，导致连续丢帧。
3. **编码器对画质优先/平衡模式的激进跳帧与限帧**：当 BWE 长期卡在低位（2.5~15 Mbps）时，编码器为保单帧画质主动触发**内部跳帧**、**压低帧率上限**甚至**重建编码会话插入新 IDR**，而新 IDR 进一步打爆 Pacer 队列，形成卡顿死循环。

---

## 二、各模块审阅详情

### 2.1 CrossDesk 桌面端（配置与桥接）
- **配置透传**：桌面端不按画质模式硬编码码率阶梯，而是直接将 `video_quality`、`video_frame_rate`、`video_degradation_preference` 透传给 MiniRTC。
  - `apps/desktop/src/gui/runtime/gui_runtime.cpp:598-610`
  - `apps/desktop/src/gui/runtime/lan_runtime.cpp:104-114`
  - `apps/desktop/src/gui/runtime/peer_data_callbacks.cpp:412-439`
- **默认起始码率偏低**：`apps/desktop/src/config_center/config_center.h:278-281` 中 `direct_start_bitrate_bps` 默认 `2.5 Mbps`（`relay_start_bitrate_bps` 默认 `1.5 Mbps`），局域网直连沿用同一默认值。
- **采集与渲染路径**：普通单窗远控下采集发送（`apps/desktop/src/gui/features/devices/session_device_manager.cpp:346-418`）与原生渲染回调（`apps/desktop/src/gui/runtime/peer_media_callbacks.cpp:36-190`）无明显阻塞或锁竞争（仅开启设备墙缩略图 `preview_width > 0` 时会在解码线程同步执行 GPU->CPU 回读与缩放）。

### 2.2 MiniRTC 拥塞控制（BWE）与探测（Probe）
- **直连模式禁用第二级指数探测，爬坡极慢**：
  - `deps/submodules/minirtc/src/qos/probe_controller.cc:136-142`：`second_exponential_probe_scale = 6.0` 仅对 `relay_path_` 生效，直连模式启动只发一次 `3x` 探测（`2.5 -> 7.5 Mbps`）。
  - `deps/submodules/minirtc/src/qos/probe_controller.cc:389-405`：继续倍增探测要求 `settled_lost_ == 0`、非 ALR、且普通媒体流量必须跑满 `estimated_bitrate_ * settle * 0.25`（桌面画面相对静止时直接停止倍增，长期卡在 ~7.5 Mbps）。
  - `deps/submodules/minirtc/src/qos/probe_controller.cc:647-665`：`direct_recovery` 探测上限被锁在 `start_bitrate_ * 6.0 = 15 Mbps`，超过 15 Mbps 后只能靠极慢的 AIMD 或每 5 秒一次的 ALR Probe 缓慢爬升。
- **启动期 Pacing 硬锁死在 `2.5 Mbps`**：
  - `deps/submodules/minirtc/src/qos/congestion_control.cpp:290, 1077-1078`：直连屏幕共享启动时 `startup_pacing_limit_ = starting_rate_`（2.5 Mbps），直接覆盖 `ComputePacingRate` 的 2.5x 倍数和 LAN 100 Mbps 下限；需等满 `500 ms` 或首探成功才解除。若首帧 IDR 超过 `31 KB`，Pacer 队列立即超过 `100 ms` 并触发丢帧。

### 2.3 MiniRTC Pacing、LAN 策略与帧准入控制
- **`LanLowLatencyPolicy` 判定脆弱且退出冷却长达 2 秒**：
  - `deps/submodules/minirtc/src/qos/lan_low_latency_policy.h:21-33, 64-115` & `src/transport/ice_transport.cpp:652-658`：必须同时满足 `HOST + UDP + IsLanAddressPair + IsOnLinkIceRoute`（跨网段/VLAN/VPN/虚拟网卡直接失效），且要求 `wire_rtt <= 10ms`（进入）/ `<= 15ms`（维持）、`fraction_loss == 0`、`recent_settled_lost == 0`、`!overusing`。
  - 局域网哪怕出现**单包丢失**或一次 Delay Overuse 误判，策略立即退出并进入 **`2 秒` 冷却期**，Pacing 速率瞬间从 100 Mbps 跌落。
- **`DeliveryRateLimiter` 将非激活态 Pacing 硬帽锁死在 `6 Mbps`**：
  - `deps/submodules/minirtc/src/qos/delivery_rate_limiter.h:24-50, 305-307`：`InitialLimit(target) = min(target * 1.25, 6000 kbps)`。
  - 每当发送关键帧（`congestion_control.cpp:324-327`，`refresh_until_ = +350ms`）或从空闲/ALR 恢复（`+800ms`），只要 `LanLowLatencyPolicy` 未激活，Pacing 即被强行压回 `<= 6 Mbps`，与高画质编码码率（10~30+ Mbps）严重倒挂。
- **关闭大队列排空 + 80ms 准入直接丢帧**：
  - `deps/submodules/minirtc/src/transport/paced_sender/paced_sender.cpp:26`：屏幕共享模式下 `drain_large_queues = false`。
  - `deps/submodules/minirtc/src/transport/ice_transport_controller.cpp:38-39, 955-975`：`kDesktopFrameAdmissionQueueMs = 80ms`、`kDesktopPacerQueueLimitMs = 100ms`，超限直接丢弃新帧。

### 2.4 视频编码器（画质优先 / 平衡 vs 流畅模式差异）
由于 BWE 长期卡在低位，三大编码器在 `MaintainResolution` / `Balanced` 下的保守策略被频繁触发：
- **OpenH264**（`src/media/video/encode/openh264/openh264_encoder.cpp:110-117`）：非流畅模式开启 `bEnableFrameSkip = true` 且 `iMaxQp = 34` 锁死。高分辨率桌面在低码率下无法通过提高 QP 完成编码，只能**连续跳帧**。
- **Windows WMF / QuickSync**（`src/media/video/encode/wmf/wmf_video_encoder.cpp:513-524, 1145-1164`）：`QualityVsSpeed` 拉满至 `100`（画质优先）/ `75`（平衡 H.265），拉高单帧编码耗时；`FrameRateForBitrate()` 在码率未达单帧像素预算时主动压低帧率上限至 15~30fps，并在只读 MFT 上频繁重启插入新 IDR。
- **macOS VideoToolbox**（`src/media/video/encode/video_toolbox/video_toolbox_encoder.mm:207-209, 757-765`）：画质优先/平衡关闭 `PrioritizeEncodingSpeedOverQuality`；HEVC 画质优先在低码率且大 IDR 时触发 `ResetEncodeResolution()` 重建整个 `VTCompressionSession`，造成瞬时停顿。

### 2.5 接收端组帧与丢包恢复
- `deps/submodules/minirtc/src/qos/video_recovery_timing.h:54-60` & `src/transport/channel/rtp_video_receiver.cpp:1260-1388`：
  - 接收端严格按序输出（队头阻塞），`HardFrameRecoveryDeadlineMs(rtt) = clamp(5 * rtt + 80, 350, 1000)`。
  - 在 1~5ms RTT 的低延迟直连下，单包重传失败仍固定等待 **350ms** 才放弃残缺帧并请求 FIR（冷却 300ms），导致明显画面定格。

---

## 三、架构决策：统一为「直连（Direct）vs 中继（Relay）」两态模型

不再区分“局域网模式（LAN）”与“广域网直连（WAN Direct）”，原因如下：
- 依赖 `IsLanAddressPair`、`IsOnLinkIceRoute` 等启发式规则判定 LAN 极易在跨子网、VLAN、VPN、企业内网、千兆光纤/IPv6 直连等场景下误判，导致行为割裂。
- 物理与成本上真正需要区分的只有 **Direct（点对点直连）** 与 **Relay（中继转发）** 两种路径。
- 在 **Direct** 路径下，无论是 1ms 千兆局域网还是 20ms 千兆广域网直连，都应统一由**实时测量的网络指标（RTT、丢包率、排队延迟梯度/Overuse、实际送达率）**驱动带宽探测、Pacing 与丢包恢复。

---

## 四、分阶段优化方案

### 阶段 1：统一路径状态与解除直连 Pacing / BWE 枷锁（P0）

1. **移除 `host_direct_path` 与 `LanLowLatencyPolicy` 特判**
   - 涉及文件：
     - `deps/submodules/minirtc/src/qos/lan_low_latency_policy.h`
     - `deps/submodules/minirtc/src/qos/congestion_control.h` / `.cpp`
     - `deps/submodules/minirtc/src/transport/ice_transport.cpp`
     - `deps/submodules/minirtc/src/transport/ice_transport_controller.h` / `.cpp`
   - 将 `SetRelayPath(relay_path, host_direct_path, route_changed)` 简化为仅区分 `relay_path`（Direct / Relay），消除因 LAN 策略频繁退出与 2 秒冷却导致的速率断崖。

2. **重构直连路径的 Pacing 与 `DeliveryRateLimiter`**
   - 取消直连启动期 `startup_pacing_limit_ = starting_rate_`（2.5 Mbps）硬锁，统一按 `pacing_rate = max(target_bitrate * 2.5, kMinDirectPacingRate)` 发送；仅在检测到真实拥塞（Overuse / 持续丢包）时平滑收敛。
   - 移除 `DeliveryRateLimiter::InitialLimit` 在直连路径下的 `6 Mbps` 固定硬帽（`src/qos/delivery_rate_limiter.h`），改为基于实际观测送达率与 `target_bitrate * 2.0~2.5` 的动态上限。

3. **加速直连路径的带宽探测（Probe）**
   - 在 `src/qos/probe_controller.cc` 中为直连路径放开多级指数探测（如 `3x -> 6x` 连续探测，放宽 `startup_ceiling`），不再对直连做比中继更保守的探测节流。
   - 解除“桌面静止（ALR）或未跑满 25% 媒体流量即停止探测”的死锁，使高带宽直连链路在 1~2 秒内即可探测到真实可用带宽。

### 阶段 2：消除 Pacer 与编码器的负反馈循环（P1）

4. **优化直连 Pacer 队列排空与突发预算**
   - 在直连路径下恢复受控的 `drain_large_queues`（或适当放宽 `max_burst_size` 与 `PacerBurstInterval`），避免高画质单个大 IDR 触发 80ms 准入丢帧。

5. **修正编码器在画质优先 / 平衡模式下的极端行为**
   - **OpenH264**（`openh264_encoder.cpp`）：将 `iMaxQp` 从 `34` 放宽至 `42~46`，减少码率短暂波动时触发 `bEnableFrameSkip` 连续跳帧。
   - **WMF / QuickSync**（`wmf_video_encoder.cpp`）：将 `QualityVsSpeed` 控制在实时安全区间（避免 `100` 拉爆单帧编码耗时），减少 `FrameRateForBitrate` 频繁重建 MFT 插入 IDR。
   - **VideoToolbox**（`video_toolbox_encoder.mm`）：画质优先/平衡模式保持实时低延迟编码属性，避免运行中因单次 IDR 偏大重建 `VTCompressionSession`。

### 阶段 3：低 RTT 丢包恢复自适应（P2）

6. **按实测 RTT 自适应组帧硬超时**
   - 在 `deps/submodules/minirtc/src/qos/video_recovery_timing.h` 中，将 `HardFrameRecoveryDeadlineMs` 下限从 `350 ms` 降至 `80~120 ms`（完全基于实测 RTT 计算，不依赖 LAN 判定），同步优化低 RTT 下的 FIR 冷却时间，减少单包丢失引起的长时间画面定格。

---

## 五、验证指标建议

后续实施改造后，建议在**局域网直连**、**广域网高带宽直连**、**弱网/限速直连（如 5Mbps + 1% 丢包）**、**中继（Relay）** 四类环境下对比以下指标：
- 连接建立后 BWE 爬升到目标码率（如 20~50 Mbps）所需时间；
- `IceTransportController` 准入丢帧计数（`ExpectedQueueTime >= 80ms`）与 Pacer 最大排队延迟；
- 编码器实际输出帧率、跳帧次数、IDR 触发频率；
- 接收端渲染帧率（FPS）、端到端延迟与画质主观流畅度。
