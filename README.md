# Canon EOS R8 Magic Lantern（1.6.0 移植版）

面向 **Canon EOS R8 固件 1.6.0** 的非官方 Magic Lantern 移植与扩展，重点在 Open Gate、10-bit 直出、胶片 LUT、画面遮幅、中文菜单与录制辅助功能。

> **实验性项目。** 仅适用于 Canon EOS R8 + 机身固件 **1.6.0**。不要用于 R8 1.5.0、其他固件或其他佳能机型。项目可能导致相机卡死、报错或 SD 卡数据损坏，请使用备用卡并提前备份素材。本项目与 Canon 无关联，不提供任何担保。

## 下载

从 [Releases](../../releases) 下载最新版：

- `magiclantern-r8-1.6.0-v0.1.0.zip`：卡侧运行包（解压到 SD 卡根目录即可）。
- `R8-ML-Prep-Tools-v0.1.0.zip`：Windows 启动解锁工具（实机验证）、macOS 实验解锁/写卡脚本、Windows/Linux 写卡启动标记脚本及源码。
- `UNLOCK_DETAILS.md`：Bootflag/BootDisk 解锁完整细节（R8 三包 `saitamatch` 字节负载、`EnableBootDisk`、卡标记偏移与 R62 对照）。
- `SHA256SUMS.txt`：卡侧运行包内各文件的 SHA256 校验值。

## 主要功能

核心与 17 个默认启用模块：

| 模块 / 功能 | 说明 |
| --- | --- |
| Open Gate（`ogate`） | 4K 3:2 3840×2560 录制，支持 24–30p 与 50/60p，含自动 Canon 参数切换、C-Log、码率档位与 `OG 10-bit QP range`。 |
| 直出 10-bit BT.709（`d10_709`） | 直出 10-bit 4:2:2 BT.709，可叠加内置胶片观感。 |
| Log 实时 LUT（`lvlut`） | `Log实时LUT`（CLog3 实时 LUT）；与直出 709/C-Log 等互斥项会给出中文提示。 |
| 胶片实时 LUT（`filmlut`） | 内置 16 组胶片观感，并动态扫描 `ML/LUT` 下的 `.cube` 文件；带照片胶片滤镜入口。 |
| 胶片后期（`fspost`） | 拍摄后画幅裁切（7 种比例）与胶片颗粒、光晕效果，保留原 JPG/CR3。 |
| XPan 静态照片（`xpan_mmu`） | 原生多画幅 XPan 静态照片，输出已裁切画面。 |
| 画面遮幅（核心内置） | 多比例取景遮幅（2.35:1、2:1、1.85:1、竖屏/方形等），仅预览不写入视频；遮幅画在魔灯自有层，不挤压画面。 |
| 直方图 / 波形图 / 矢量示波器 | 佳能电影机风格叠加显示，支持大小与位置预设；`histkeep` 让原厂直方图录像时保持显示。 |
| RAW / CRM 录制（`mlv_lite`） | R62 风格 CRM/RAW 路线；受 1.6.0 固件限制，50/60p 下 RAW 会被禁止并给出中文提示。 |
| 4K 低码率（`lowbr4k`） | 4K 高码率 / 低码率切换，开机保持上次设置。 |
| 自定义音效（`audiose`） | 直接扫描 `ML/SOUNDS` 中实际 WAV 文件，可替换开机音、快门音、半按快门音；空目录或扫描失败时如实提示。 |
| 录像提示音（`recbeep`） | 录像开始/结束提示音，按键即时触发；不延迟开录，开头可能有少量提示音进入音轨。 |
| 陀螺仪记录（`gyrolite`） | 轻量记录陀螺仪数据并生成 Gyroflow 可读取的 `.gcsv` 侧车文件。 |
| 屏幕温度（`temphud`） | 取景界面常驻温度显示，可调位置。 |
| 过热绕过（`heatbyp`） | 原厂过热保护绕过（内存补丁，重启恢复）。长时间录制请自行监控机身温度。 |
| HDMI 双屏（`hdmidual`） | 相机屏幕 + HDMI 监视器双屏模式下的录像放行。 |
| 菜单与界面 | 双栏滚动菜单、暖银配色细线图标、中文界面、菜单顺序整理（`zzsort`），无逐帧菜单动画。 |

启用模块：`audiose`、`d10_709`、`filmlut`、`fspost`、`gyrolite`、`hdmidual`、`heatbyp`、`histkeep`、`lowbr4k`、`lvlut`、`mlv_lite`、`ogate`、`ogqpmax`、`recbeep`、`temphud`、`xpan_mmu`、`zzsort`。

## 安装

完整步骤见 [INSTALL.md](INSTALL.md)。简要流程：

1. 确认相机为 **EOS R8，固件 1.6.0**。
2. 用 USB PTP 工具一次性开启机身 BootDisk/Bootflag：Windows 运行 `bootflag16.exe`；macOS 可尝试实验脚本 `tools/macos/bootflag_r8_mac.py`（未在 Mac 真机验证），失败则用 Windows/虚拟机。
3. 在相机中格式化 SD 卡，将发行 zip 解压到卡根目录，得到 `AUTOEXEC.BIN`、`BEEP71.WAV`、`BEEP72.WAV` 和 `ML/`。
4. 用写卡启动标记脚本写入 `EOS_DEVELOP` + `BOOTDISK` 标记，安全弹出。
5. 插卡开机，按相机 **垃圾桶（删除）键** 打开魔灯菜单。

更新时用新版 `AUTOEXEC.BIN` 与 `ML/` 覆盖，保留卡上 `ML/SETTINGS` 中自己的 `.cfg` 设置；本发行包只带干净的 `.en` 启用标记，不包含个人配置、日志或媒体文件。

## 从源码构建

源码基于 Magic Lantern 1.6.0 移植树，使用 ARM GNU Toolchain 13.3：

```bash
# 核心
export ARM_BINPATH=/path/to/arm-none-eabi-13.3/bin
make -C platform/R8.160 build/autoexec.bin

# 模块（示例：zzsort）
make -C modules/zzsort
```

注意：整树直接 `make` 可能被未使用的旧模块（如 `dual_iso`）阻断；发布包使用逐模块编译产物。核心改动后应重新生成 `R8_160.sym` 并核对所有模块的未定义符号。

## 文档

- [INSTALL.md](INSTALL.md)：安装、更新、回滚与故障排查。
- [RELEASE_NOTES_v0.1.0.md](RELEASE_NOTES_v0.1.0.md)：首个公开测试版说明。
- [UNLOCK_DETAILS.md](UNLOCK_DETAILS.md)：Bootflag/BootDisk 解锁完整细节（含 R8 PTP 字节负载与 R62 方式对照）。
- [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)：第三方组件与许可说明。

## 问题反馈

提交 Issue 时请说明：相机型号与固件版本、SD 卡文件系统、使用的发行版本、复现步骤、菜单或屏幕现象，以及 `ML/LOGS/` 中相关日志。

**不要上传**：ROM dump、机身固件文件、照片/视频、卡镜像、序列号或任何个人信息。

## 许可证与致谢

本项目基于 [Magic Lantern](https://magiclantern.fm/)（GPL-2.0）及社区 EOS R 移植研究：

- [simoneluconi/magiclantern-eosr](https://github.com/simoneluconi/magiclantern-eosr)（EOS R6 移植、安装流程与发行方式参考）
- [WhiteAvocad0/r-mod](https://github.com/WhiteAvocad0/r-mod)（EOS R5 模块与测试文档组织参考）
- DLT / R6 / R5 / R5 Mark II / R62 / EOS R 等开源魔灯项目的公开研究

代码与二进制按 **GNU GPL v2** 提供，完整条款见 [LICENSE](LICENSE)。Canon、EOS 是 Canon Inc. 的商标；本项目非 Canon 官方项目。
