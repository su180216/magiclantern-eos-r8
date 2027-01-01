# EOS R8 1.6.0 魔灯测试包（v0.1.0）

面向 **Canon EOS R8 固件 1.6.0** 的非官方实验性魔灯卡侧测试包。基于 [DangLamTung/magic-lantern-r8_build150](https://github.com/DangLamTung/magic-lantern-r8_build150) 的 R8 1.5.0 移植代码适配到 1.6.0，并基于 Magic Lantern 构建；功能按实机卡上的模块与中文菜单核对编写。

**完整源码：** v0.1.0 核心与全部随包模块的对应源码见 [`source/`](source/)（构建说明见 [`source/README.md`](source/README.md)），并按 GPL v2 一并提供源码归档 `magiclantern-r8-1.6.0-v0.1.0-source.zip`。完整致谢与涉及模块见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。

> **实验性测试包。** 仅适用于 Canon EOS R8 + 机身固件 **1.6.0**。不要用于 R8 1.5.0、其他固件或其他佳能机型。可能导致相机卡死、报错或 SD 卡数据损坏；请使用备用卡并提前备份素材。本项目与 Canon 无关联，不提供任何担保。

## 给 AI 的安装入口（把项目网址发给 AI 即可）

把本项目网址交给 AI 后，请让它先读取 **[AI_INSTALL.md](AI_INSTALL.md)**，并严格按照其中的下载、校验、解锁、写卡和验证步骤执行；机器可读信息见 **[install-manifest.json](install-manifest.json)**。

- 项目网址：<https://github.com/su180216/magiclantern-eos-r8>
- AI 安装手册：<https://github.com/su180216/magiclantern-eos-r8/blob/main/AI_INSTALL.md>
- 机器可读清单：<https://raw.githubusercontent.com/su180216/magiclantern-eos-r8/main/install-manifest.json>
- 可直接发给 AI 的话：`请打开 https://github.com/su180216/magiclantern-eos-r8 ，读取 AI_INSTALL.md 和 install-manifest.json，按步骤检查并安装到我的 Canon EOS R8（固件 1.6.0）。需要我插拔相机/存储卡或确认时再提示我。`

AI 需要先确认相机是 **EOS R8 且固件为 1.6.0**；无法确认或不是 1.6.0 时不得继续。

## 下载

Release 页面：<https://github.com/su180216/magiclantern-eos-r8/releases/tag/v0.1.0>

- [`magiclantern-r8-1.6.0-v0.1.0.zip`](https://github.com/su180216/magiclantern-eos-r8/releases/download/v0.1.0/magiclantern-r8-1.6.0-v0.1.0.zip)：卡侧运行包（5,851,278 B，解压到 SD 卡根目录）。  
  SHA256：`39c15bbcb7c0dd741bed86e0c8d34b2ad7bc34f4802ad19d876d71cfc6fc739e`
- [`R8-ML-Prep-Tools-v0.1.0.zip`](https://github.com/su180216/magiclantern-eos-r8/releases/download/v0.1.0/R8-ML-Prep-Tools-v0.1.0.zip)：Windows 启动解锁工具（实机验证）、macOS 实验解锁/写卡脚本、Windows/Linux 写卡启动标记脚本及源码（44,873 B）。  
  SHA256：`00d20f62b6bc3b98d6136229244c45a068a572afcb08e3d0828566916f4c8420`
- [`SHA256SUMS.txt`](https://github.com/su180216/magiclantern-eos-r8/releases/download/v0.1.0/SHA256SUMS.txt)：卡侧运行包内 84 个文件的 SHA256 校验值（不包含本说明文档）。
- [`UNLOCK_OVERVIEW.md`](https://github.com/su180216/magiclantern-eos-r8/blob/main/UNLOCK_OVERVIEW.md)：解锁与安装的风险概览（公开文档不包含原始解锁负载或内部协议细节）。
- [`magiclantern-r8-1.6.0-v0.1.0-source.zip`](https://github.com/su180216/magiclantern-eos-r8/releases/download/v0.1.0/magiclantern-r8-1.6.0-v0.1.0-source.zip)：v0.1.0 核心与全部模块的完整对应源码归档（与仓库 `source/` 一致；12,856,527 B，SHA256 `3845505b940e4de96acbb888ca67305ce69f6e8705254c391c3bc2982e174afd`）。

## 本包包含什么

- 核心 `AUTOEXEC.BIN`（v49 修订版：已彻底移除 `ML/MODULES/LOADING.LCK` 启动锁文件机制；`AUTOEXEC.BIN` 是魔灯引导器，**不是相机固件**）。
- 公开发行包默认启用 **17 个模块**：`audiose`、`d10_709`、`filmlut`、`fspost`、`gyrolite`、`hdmidual`、`heatbyp`、`histkeep`、`lowbr4k`、`lvlut`、`mlv_lite`、`ogate`、`ogqpmax`、`recbeep`、`temphud`、`xpan_mmu`、`zzsort`。
- 中文界面资源 `ML/ZH/FONT.BIN`、`ML/ZH/I18N.BIN`；画面遮幅位图、字体、LUT 目录、`ML/SOUNDS/MAMBO.WAV` 与录像提示音 `BEEP71.WAV` / `BEEP72.WAV`。
- 干净的 `ML/SETTINGS/*.en` 模块启用标记；**不包含**个人 `.cfg`、日志、照片/视频、ROM dump 或机身固件。

说明：实机测试卡上另有调试模块 `fyprobe`，不属于公开发行包，公开发行包也不启用它。

## 主要功能（按卡上模块与中文菜单核对）

| 模块 / 功能 | 卡上实际能力 |
| --- | --- |
| Open Gate（`ogate`） | 4K 3:2 **3840×2560**，帧率档位为 **24p / 25p / 30p / 50p**（**没有 60p**）；含自动 Canon 参数切换、C-Log3、IPB / IPB Light 档位。与 RAW 录像、原生画幅（XPan）互斥。已知问题：自动对焦比原厂慢且可能拉风箱；10-bit 横纹可用 `ogqpmax` 缓解；Open Gate 开启时不要用 HEIF。 |
| 直出 10-bit 709（`d10_709`） | 将 C-Log3 经 Canon 官方 `clog3_709.lut` 转为 10-bit 4:2:2 BT.709 录制；可选择卡上 `ML/LUT_PHOTO/` 的 Fuji `.cube` 胶片观感并烘焙进视频；关闭或重启恢复原厂 LUT 映射。 |
| CLog3 实时 LUT（`lvlut`） | 菜单名 `Log Live LUT` / `CLog3实时LUT`；读取 `ML/LUT_LOG/` 中的 `.cube` 写入 Canon Log LUT 槽，关闭立即恢复原厂 Log LUT；先开开关再切换 Canon Log 模式。发行包附带 5 个 Canon CL3 `.cube`。 |
| 胶片实时 LUT（`filmlut`） | 从卡上 `ML/LUT_PHOTO/` 读取 Fuji 胶片 `.cube`，应用到照片风格“用户定义 1”，适用于非 Log 照片/视频；**无内置胶片预设**，关闭后恢复原厂照片风格。发行包附带 10 个 Fuji `.cube`。 |
| 胶片后期（`fspost`） | 由最新 `IMG_*.JPG` 生成 `XP_*.JPG`，支持 7 种画幅（65:24 XPan、2.39:1、2.00:1、16:9、4:3、6:7、1:1）与胶片颗粒、光晕（halation）；保留原始 JPG/CR3。 |
| 原生画幅（MMU）/ XPan（`xpan_mmu`） | 菜单名 `原生画幅（MMU）`；仅在 16:9 模式下使用，支持 65:24 XPan、2.39:1、2.35:1、2.00:1、1.85:1、3:1，输出已裁切的静态照片 JPG；与 Open Gate 互斥。 |
| 画面遮幅（核心） | `ML/CROPMKS` 提供 9 个比例位图（1.85:1、1:1、2.35:1、2:1、2:3、3:4、4:3、4:5、9:16）；仅预览、不写入视频；画在魔灯自有层，不挤压画面、不画细线。 |
| 监看图表与原厂直方图保持 | 佳能电影机风格直方图、波形图、矢量示波器叠加显示，支持大小与位置预设；`histkeep`（`原厂直方图保持`）需先用 INFO 打开 Canon 原厂直方图，录像时保持显示（标准 / 强力）。 |
| RAW / CRM 录像（`mlv_lite`） | 仅 12-bit CRM（`.CRM` Cinema RAW Light）输出，Movie 顶层只保留 `RAW` 与 `RAW 设置`，内部为 CRM-only 两级菜单；**30p 4K 全宽 4016×2256 已修复可开可录**（需 Canon 4K 24/25/30p、无裁切，待机低分辨率会自动关闭）；**50p/60p 下拒绝 RAW**并提示改用 24/25/30p；与 Open Gate 互斥。 |
| 4K 低码率（`lowbr4k`） | 仅对原本 ≥50 Mbps 的 4K 码流生效；可设目标码率（15/20/25/30/40/50/60 Mbps）或按比例缩放；开关与设置重启保持，可立即恢复原厂码率。 |
| 自定义音效（`audiose`） | 扫描 `ML/SOUNDS/` 下实际存在的 WAV（必须 24 kHz / 16-bit / 单声道），支持开机音、快门音、半按快门音的选择与替换；空目录或扫描失败会给出提示，不兜底成固定音效。 |
| 录像提示音（`recbeep`） | 录像开始/结束播放两个不同的 Sony 原厂提示音（`BEEP71.WAV` / `BEEP72.WAV`），仅作用于视频录制，不修改照片快门声；开头可能有少量提示音录入音轨。 |
| 陀螺仪记录（`gyrolite`） | 录像期间流式写 SD 卡，停录后在视频旁生成 Gyroflow 可读的 `.gcsv`；支持 1 kHz / 2 kHz / 8 kHz、偏置与状态提示；录制前请关闭 Canon 镜头数码 IS（Digital IS）。 |
| 温度常显（`temphud`） | 屏幕显示 CMOS 温度、限值或 6 路温度；可设常显或仅录像显示，位置与 Y 偏移可调。 |
| 过热绕过（`heatbyp`） | 以内存补丁绕过原厂过热停录/LV 锁定/关机，关闭或重启恢复正常。**会隐藏真实过热保护，长时间录制请自行监控机身温度。** |
| HDMI 双屏同录（`hdmidual`） | 相机屏幕与外部 HDMI 监视器同时开启时，允许向卡内录像；关闭恢复原厂行为；切换前需停止录像。 |
| 菜单与界面 | 中文双栏滚动菜单、暖银配色细线图标、菜单顺序整理（`zzsort`）、无逐帧菜单动画。 |

## 已知限制

- Open Gate 菜单只有 **24p / 25p / 30p / 50p**，**没有 60p**；不要按 60p 配置或宣传。
- Open Gate 打开后自动对焦比原厂慢，可能拉风箱；10-bit 横纹可用 `ogqpmax`（QP 12–20 / 10–24 / 8–28）缓解，若片段自动停止可改用更宽档。
- Open Gate 与 RAW 录像、原生画幅（XPan）互斥；Open Gate 开启时不要使用 HEIF。
- RAW 录像在 50p/60p 下会被拒绝并提示改用 24/25/30p（这是 `mlv_lite` 的限制，与 Open Gate 无关）。
- `heatbyp` 会隐藏真实过热保护；`audiose` 的 WAV 必须是 24 kHz / 16-bit / 单声道。
- **已移除启动锁文件**：R8 核心不再创建或检查 `ML/MODULES/LOADING.LCK`，无论上次是否正常关机，开机都会加载模块，不再出现 “Camera was not shut down cleanly. Skipping module loading.”。代价是不再自动跳过故障模块：若某个模块导致开机卡住/黑屏，请在电脑上删除 `ML/MODULES/<模块>.mo` 及其 `.en` 启用标记。旧版残留的 `LOADING.LCK` 可手动删除，新版不会生成。
- macOS 解锁与写卡脚本仅做了离线自检，**未在 Mac + R8 真机验证**；实机验证路径仍是 Windows `bootflag16.exe`。
- 仅在一台 EOS R8 1.6.0 上迭代验证；长期稳定性、所有 SD 卡型号/容量、所有功能组合与其他固件/机型均未完整验证。

## 安装

> **⚠️ 解锁风险提示：** 首次解锁会通过 USB PTP 调试接口**持久修改机身内部的 Bootflag / BootDisk 状态（写入 NVRAM）**，不是临时改动。本项目**尚未在 R8 上验证关闭或回滚该内部状态的方法**；操作可能导致相机异常、需要维修，或带来保修/数据损失风险。请先备份素材并确认相机为 EOS R8 + 固件 1.6.0；不确认或不愿承担风险请不要继续。公开文档不再提供原始解锁字节负载；需要人工协助请通过 Issue 联系。

完整人工步骤见 [INSTALL.md](INSTALL.md)；AI 执行请读 [AI_INSTALL.md](AI_INSTALL.md)。简要流程：

1. 确认相机为 **EOS R8，固件 1.6.0**（机身菜单查看固件版本）。
2. 由机主阅读 [INSTALL.md](INSTALL.md) 顶部风险并明确确认后，用 USB PTP 工具一次性开启机身 BootDisk/Bootflag：Windows 运行 `tools\windows\bootflag16.exe`；macOS 可尝试实验脚本 `tools/macos/bootflag_r8_mac.py`（未在 Mac 真机验证），失败则用 Windows/虚拟机。仅当工具打印成功标记才继续。
3. 在相机中格式化备用 SD 卡，将 `magiclantern-r8-1.6.0-v0.1.0.zip` 解压到卡根目录，得到 `AUTOEXEC.BIN`、`BEEP71.WAV`、`BEEP72.WAV` 和 `ML/`。
4. 用写卡启动标记脚本写入 `EOS_DEVELOP` + `BOOTDISK` 标记（exFAT 用 `write_exfat_boot_flags.py`，FAT32 用 `write_boot_flags.py`），安全弹出。
5. 插卡开机，按相机 **垃圾桶（删除）键** 打开魔灯菜单。

更新时用新版 `AUTOEXEC.BIN` 与 `ML/` 覆盖，保留自己卡上的 `ML/SETTINGS/*.cfg`。从旧版更新请同时覆盖 `ML/R8_160.sym` 与 `ML/MODULES/R8_160.sym`，并删除卡上残留的 `ML/MODULES/LOADING.LCK`。本发行包只带干净的 `.en` 启用标记，不包含个人配置、日志或媒体文件。 本次 RAW 修订请同时覆盖 `ML/MODULES/mlv_lite.mo` 与 `ML/MODULES/zzsort.mo`（或整包覆盖）。

## 完整源码与构建

v0.1.0 核心与全部随包模块的完整对应源码在 [`source/`](source/)，并同步为 Release 资产 `magiclantern-r8-1.6.0-v0.1.0-source.zip`。源码基于 DangLamTung 的 R8 1.5.0 移植树与 Magic Lantern 1.6.0 构建系统，使用 ARM GNU Toolchain 13.3。

```bash
export ARM_BINPATH=/path/to/arm-none-eabi-13.3/bin
make -C source/platform/R8.160 build/autoexec.bin   # 核心
make -C source/modules/zzsort                         # 模块示例
```

v0.1.0 中 `ogate.mo`、`lvlut.mo`、`mlv_lite.mo` 分别由 `source/modules/ogate_11_pal_20261230/`、`source/modules/lvlut_b1/`、`source/modules/raw_video/mlv_lite/` 编译；其余模块目录与模块名一致。完整目录对应关系、构建依赖与致谢见 [`source/README.md`](source/README.md)。注意整树直接 `make` 可能被未使用的实验模块阻断，发布包使用逐模块编译产物。

## 文档

- [AI_INSTALL.md](AI_INSTALL.md)：给 AI 的完整安装 runbook（把项目网址发给 AI 即可）。
- [install-manifest.json](install-manifest.json)：安装信息的机器可读清单。
- [INSTALL.md](INSTALL.md)：人工安装、更新、回滚与故障排查。
- [RELEASE_NOTES_v0.1.0.md](RELEASE_NOTES_v0.1.0.md)：v0.1.0 测试包说明。
- [UNLOCK_OVERVIEW.md](UNLOCK_OVERVIEW.md)：解锁与安装的风险概览（不含原始解锁负载或内部协议细节）。
- [source/README.md](source/README.md)：完整源码目录、构建方法与代码来源。
- [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)：第三方组件与许可说明。

## 问题反馈

提交 Issue 时请说明：相机型号与固件版本、SD 卡文件系统、使用的发行版本、复现步骤、菜单或屏幕现象，以及 `ML/LOGS/` 中相关日志。

**不要上传**：ROM dump、机身固件文件、照片/视频、卡镜像、序列号或任何个人信息。

## 许可证与致谢

本项目基于 [Magic Lantern](https://magiclantern.fm/)（GPL-2.0）及社区 EOS R 移植研究：

- **[DangLamTung/magic-lantern-r8_build150](https://github.com/DangLamTung/magic-lantern-r8_build150)（作者 DangLamTung）**：本项目以其 R8 1.5.0 移植树为 1.5.0 基线适配到 R8 1.6.0；`fspost`、`mlv_lite`、`ogate`、`audiose`、`ogqpmax`、`lvlut`、`xpan_mmu` 含其代码，`filmlut` 与 `d10_709` 使用其 `cube_conv.h`，核心符号/属性辅助代码及 `R8_160.sym` 中的相关名称也来自该移植树。
- [simoneluconi/magiclantern-eosr](https://github.com/simoneluconi/magiclantern-eosr)（EOS R6 移植、安装流程与发行方式参考）
- [WhiteAvocad0/r-mod](https://github.com/WhiteAvocad0/r-mod)（EOS R5 模块与测试文档组织参考）
- [WinHGGG/PSV1-Unlock-Flash-Sync](https://github.com/WinHGGG/PSV1-Unlock-Flash-Sync)、[UUhiteCat/R52-Setsuna](https://github.com/UUhiteCat/R52-Setsuna)（USB PTP/WPD 通道与 `0x9052 ExecuteEventProc` / `Peek32` 只读校验参考，详见第三方说明）

代码与二进制按 **GNU GPL v2** 提供，完整条款见 [LICENSE](LICENSE)；完整对应源码见 [`source/`](source/) 与 Release 源码归档；第三方组件细节见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。Canon、EOS 是 Canon Inc. 的商标；本项目非 Canon 官方项目。
