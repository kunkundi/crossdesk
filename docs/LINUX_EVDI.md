# 在当前 Linux X11 桌面使用 EVDI

CrossDesk 可以把当前 X11 桌面临时切到 [EVDI](https://github.com/DisplayLink/evdi) 虚拟输出。已经打开的应用保留在同一个登录会话中。**切换后本机内置屏会暂时熄灭**，桌面环境可能重新排列窗口。只想使用实体屏已有分辨率时，可在被控端启动 CrossDesk 前设置 `CROSSDESK_EVDI=0`。

## 准备被控端

需要本地 Xorg、RandR 1.4 或更高版本、可用的 PRIME 输出提供方、libevdi 1.14 或更新的 1.x 版本及一块空闲的 EVDI 设备。支持单个活动显示器，位置为左上角，无镜像、旋转、平移和自定义变换。Wayland、XWayland、登录欢迎界面、没有 PRIME 提供方的 XRDP 会话不使用此功能。

普通版和虚拟桌面版的 `.deb` 都推荐安装 `libevdi1`（1.14 或更高版本），并将 `evdi-dkms` 列为建议包。在 Ubuntu 24.04 上，启用 Universe 软件源并保留 APT 默认推荐依赖设置时，通过 APT 安装或应用内升级通常会一并安装 `libevdi1` 和它推荐的 `evdi-dkms`。其他发行版可能需要单独安装驱动。使用 `dpkg -i` 或 `--no-install-recommends` 时请自行检查依赖。缺少 EVDI 时仍可使用原有的分辨率匹配功能。

只需在被控端配置虚拟屏。安装包不会修改内核模块的启动参数。若系统已有 DisplayLink 驱动，先检查是否已有空闲设备和模块参数，避免覆盖现有设置。在 Ubuntu 24.04 上，可用以下命令补齐当前内核的头文件和 EVDI 依赖。

```bash
sudo apt install "linux-headers-$(uname -r)" evdi-dkms libevdi1
modprobe --showconfig | grep -E '^(options|softdep) evdi '
```

若未配置过 EVDI，按[驱动说明](https://github.com/DisplayLink/evdi/blob/main/module/README.md)预留一个设备，并让物理显卡驱动先加载。下面的预加载顺序适用于使用 NVIDIA 和 AMD 双显卡的机器，其他机器应使用实际的显卡驱动模块。

```bash
printf '%s\n' 'options evdi initial_device_count=1' 'softdep evdi pre: nvidia_drm amdgpu' | sudo tee /etc/modprobe.d/crossdesk-evdi.conf
printf '%s\n' evdi | sudo tee /etc/modules-load.d/crossdesk-evdi.conf
```

如果当前 Xorg 已识别预留的 EVDI 设备，可以直接使用。否则，保存工作后重启系统，登录 Xorg 桌面。启用 Secure Boot 的机器可能需要按发行版提示完成 DKMS 模块签名和密钥登记。CrossDesk 不会在运行中的 Xorg 会话里加载内核模块或动态添加显卡。虚拟屏接入和释放只操作预留设备。

在**被控端实际运行 CrossDesk 的会话**执行以下检查。SSH 或 XRDP 中的 `DISPLAY` 可能指向另一个桌面。

```bash
echo "$XDG_SESSION_TYPE $DISPLAY"
cat /sys/devices/evdi/count
ldconfig -p | grep libevdi.so.1
xrandr --listproviders
xrandr --query
```

确认 EVDI 设备数量至少为 1，当前桌面用户有权读写对应的 `/dev/dri/cardN`，并且 Xorg 能看到提供 `Sink Output` 的虚拟显卡。它可能与其他显卡同名，不能仅按名称认定设备。CrossDesk 通过 EDID 确认输出归属，不会向实体显示器添加自定义时序。

## 连接和恢复

1. 两端使用支持窗口跟随的桌面版本。在控制端选择「画面设置 → 分辨率 → 跟随控制窗口」，只保留一个控制端和一个会话窗口。
2. 先测试一个实体屏没有的尺寸，例如 1366 × 758。匹配的是扣除标题栏后视频区域的逻辑宽高，按偶数对齐。临时模式使用约 60 Hz，单边范围为 320–4094，且详细时序必须能由 EDID 表示。驱动和 Xorg 可能有更低的上限。
3. 未开启隐私屏时，首次匹配优先使用尺寸完全一致的已有模式。需要自定义尺寸，或已开启隐私屏且需要改变尺寸时，守护进程在原桌面启用 EVDI 后停用实体屏。后续调整复用同一输出。守护进程通过独立线程完成 EVDI 帧更新。确认虚拟屏已交付目标尺寸的画面、RandR 布局稳定且 X11 采集帧尺寸匹配后，控制端才收到成功回复。
4. 隐私屏仍由 Linux 隐私守护进程负责。开启隐私屏时可调整 EVDI 输出，禁止通过选择实体屏档位重新点亮本地屏幕。要返回实体屏，先关闭隐私屏再选择固定分辨率，或断开最后一个控制端。
5. 失去连接、程序异常退出或心跳超时会触发恢复。守护进程会在虚拟屏断开后复查主屏、分辨率、缩放和桌面尺寸，处理桌面环境延迟修改布局的情况。原显示器被拔掉、显示服务退出或驱动失败时，恢复可能无法完成。多屏布局或后端不可用时保留原有匹配策略。

在 `~/.cache/CrossDesk/logs/crossdesk.log` 查看 `X11 resolution matching`、`EVDI:` 和 `Display resolution:`。能力日志中的 `EVDI=true` 表示满足初步探测条件，最终应看到目标尺寸、`accepted=true` 以及断开后的 `restored=true`。若桌面环境在调整尺寸后短暂改回旧模式，守护进程会重新应用目标尺寸。若目标尺寸无法稳定生效，日志中的 `kept previous virtual mode` 表示已恢复到上一个可用的虚拟屏尺寸。此时可能暂时有黑边，下一次改变窗口大小会继续尝试精确匹配。若虚拟屏接入失败或无法继续使用，本次连接将停止反复尝试虚拟屏。此时可检查 Xorg 的 PRIME 关联、内核模块和 DRM 设备访问权限。

### GNOME 下文字或图标偏大

GNOME 在热插拔后可能保留 2 倍的 X11 应用缩放，即使虚拟屏分辨率已经匹配。守护进程会在切换和调整尺寸后检查 GNOME 的显示器缩放与 X11 应用缩放。确认唯一活动输出为当前 CrossDesk 虚拟屏且尺寸正确后，如有需要，会用 Mutter 的临时配置将该输出校正到 100%，并复查结果。此操作保留用户的文字缩放偏好，不写入永久显示配置。无法访问 Mutter 接口时，分辨率跟随仍可工作。

日志中的 `applied temporary GNOME UI scale=1` 表示已确认校正生效。可在被控端同一 X11 会话中运行 `xrdb -query | grep Xft.dpi` 检查应用接收的 DPI。默认文字缩放下，100% 通常对应 96 DPI。

## 开发验证

```bash
xmake build linux_evdi_test
xmake run linux_evdi_test
xmake build linux_x11_capture_recovery_test
xvfb-run -a -s "-screen 0 800x600x24" xmake run linux_x11_capture_recovery_test
```

在专用的 Xorg dummy 测试服务器中，主输出为 DUMMY0、DUMMY1 空闲时可额外运行 `xmake run linux_evdi_test --dummy-layout`。该测试在 DUMMY1 上模拟 EDID 热插拔，检查连续改尺寸、延迟回跳、改尺寸失败后继续跟随、首帧超时、热插拔后主屏被改写、正常退出及父进程异常退出后的恢复。测试不能替代真实 EVDI 设备和显卡驱动验证。

在相同的 dummy 环境中运行 `/usr/bin/python3 apps/desktop/tests/linux_evdi_scale_test.py build/linux/x86_64/release/linux_evdi_test` 可通过独立的 D-Bus 模拟 GNOME 缩放回跳、延迟应答、其他活动显示器和设备身份不匹配。按实际构建目录替换程序路径，测试脚本依赖 Python 的 `dbus` 和 `gi` 模块。
