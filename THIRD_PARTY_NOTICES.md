# 第三方组件、代码来源与许可说明

本项目整体按 **GNU General Public License v2.0**（见 [LICENSE](LICENSE)）发布。v0.1.0 核心与全部随包模块的完整对应源码见仓库 [`source/`](source/) 目录及 Release 资产 `magiclantern-r8-1.6.0-v0.1.0-source.zip`。以下按组件列出主要来源；完整条款以各项目原始许可证为准。

## 主要上游：DangLamTung 的 EOS R8 1.5.0 移植

- **作者 / 维护者：** DangLamTung
- **项目：** <https://github.com/DangLamTung/magic-lantern-r8_build150>
- **许可：** GPL-2.0
- **关系：** 本项目的 R8 1.6.0 移植以该仓库的 EOS R8 1.5.0 移植树为基线，大量核心代码、模块代码、符号表与构建配置在此基础上适配到 R8 1.6.0。
- **v0.1.0 中直接包含或使用其代码的模块：**
  - `fspost`（胶片后期 / 画幅裁切 / 颗粒与光晕）
  - `mlv_lite`（RAW/CRM 录像；`mlv_lite` 原本也是 Magic Lantern 上游模块，其中约 44% 的匹配代码来自 DangLamTung 的 R8 移植）
  - `ogate`（Open Gate 3:2 / 宽银幕，含其 R8 1.5.0 作者标记与核心参数）
  - `audiose`（自定义音效，含其 R8 移植中的音频菜单与帮助文本来源）
  - `ogqpmax`（Open Gate 10-bit QP 范围，三档 QP 范围与作者标记来自其移植）
  - `lvlut`（实时 LUT，使用其机内 `.cube` 转换器源码 `cube_conv.h`）
  - `xpan_mmu`（原生画幅 / XPan，含其 R8 移植的函数与接口）
  - `filmlut`、`d10_709`（使用其 `cube_conv.h` 中的机内 `.cube` 转换代码）
- **核心：** `AUTOEXEC.BIN` 对应的 `src/`、`platform/R8.160/` 以及符号文件 `R8_160.sym` 中有源自其 R8 1.5.0 移植的核心符号、属性辅助函数与名称，例如 `r8_batt_check`、`r8_flavor1_hdr`、`prop_request_change_unfiltered` 等；本项目将其适配到 1.6.0 固件。
- **对应源码：** 以上代码均包含在仓库 `source/` 中；其中 v0.1.0 的 `lvlut.mo` 由 `source/modules/lvlut_b1/` 编译，`ogate.mo` 由 `source/modules/ogate_11_pal_20261230/` 编译，具体对应关系见 [source/README.md](source/README.md)。

DangLamTung 指出 v0.1.0 的 `gyrolite`、`hdmidual`、`heatbyp`、`histkeep`、`lowbr4k`、`recbeep`、`temphud`、`zzsort` 未发现与其代码有实质匹配；本项目尊重并保留这一说明，同时继续按 GPL v2 公开整棵对应源码树以便核查。

## Magic Lantern 与 EOS R 社区项目

- **Magic Lantern** — <https://magiclantern.fm/>，GPL-2.0。本项目核心、模块接口、构建系统与大量模块代码派生自 Magic Lantern 及 EOS R 系列社区移植。
- **[simoneluconi/magiclantern-eosr](https://github.com/simoneluconi/magiclantern-eosr)**（EOS R6，GPL-2.0）
  - 参考内容：EOS R 系列魔灯移植结构、安装流程、发行包组织方式；`R8-ML-Prep-Tools` 中的 Windows/FAT32/exFAT 写卡标记辅助脚本来自该项目 `tools/r6/`，按 GPL-2.0 使用并署名。
- **[WhiteAvocad0/r-mod](https://github.com/WhiteAvocad0/r-mod)**（EOS R5，GPL-2.0-or-later）
  - 参考内容：EOS R 系统模块组织、测试记录与发布说明格式。
- **[DangLamTung/qemu-canon-r8](https://github.com/DangLamTung/qemu-canon-r8)**（R8 研究/安装指南）
  - 参考内容：R8 真机安装流程、启动文件组织与验证记录。
- **[petabyt/mlinstall](https://github.com/petabyt/mlinstall)**、R5 / R62 / EOS R 等公开魔灯项目
  - 参考内容：公开接口、兼容性研究与社区资料。

## USB PTP 解锁、WPD 通道与只读 `Peek32` 校验代码来源

本项目的 USB 解锁与写卡工具源码随 `R8-ML-Prep-Tools-v0.1.0.zip` 的 `tools/source/` 及 macOS/Linux 脚本一并提供。其来源如下：

- **WPD/PTP 通信封装：** `bootflag16.exe` 的 C# WPD/PTP 辅助类（`WpdPtp.cs`、`WpdInterop.cs`、`MtpTransfer.cs`）与命令行框架参考了 **[WinHGGG/PSV1-Unlock-Flash-Sync](https://github.com/WinHGGG/PSV1-Unlock-Flash-Sync)** 的 Windows WPD 通道写法，并由本项目为 R8 1.6.0 重新编译、增加机型/固件校验、停止条件和成功标记。
- **`0x9052 ExecuteEventProc` 与 `Peek32` 只读内存校验：** 通过 `0x9052` 调用 `Peek32` 校验 ROM/内存的公开做法与协议结构参考了 **[UUhiteCat/R52-Setsuna](https://github.com/UUhiteCat/R52-Setsuna)**（EOS R5 Mark II 1.3.2 的 `tools/camera/boot_native.py`、`test_boot_native.py` 与只读后端）。本项目只将该思路用于 R8 1.6.0 的只读核对和 BootDisk 开启验证，**没有使用 R5 Mark II 或 R62 的固件地址、签名或脚本**。
- **R8 1.6.0 适配与实测：** R8 1.5.0/1.6.0 的 USB PTP 解锁参数、`EnableBootDisk` 开启、返回码判断、卡启动标记与 `AUTOEXEC.BIN` 引导链由本项目在真机 R8 1.6.0 上验证并适配；`tools/macos/bootflag_r8_mac.py` 与 `tools/macos/edit_card_flags_mac.py` 为参考相同协议自行编写的实验性脚本（尚未在 Mac 真机验证）。
- 公开文档（README / INSTALL / AI_INSTALL / UNLOCK_OVERVIEW）不再逐字列出原始解锁负载或内部协议细节；工具源码作为 GPL 对应源码保留在工具包内。由此带来的不便请以项目 Issue 联系维护者。

## 图标与素材

- **[Lucide](https://lucide.dev/)** 图标 — ISC License。菜单左栏图标基于 Lucide 线性图标调整描边后内嵌到核心；ISC 允许为任何目的使用、复制、修改和/或分发，前提是保留版权声明与许可声明，软件按“原样”提供。
- **音频与 LUT 素材：** `ML/LUT/`、`ML/LUT_LOG/`、`ML/LUT_PHOTO/` 中的 LUT 文件来自项目自带素材与公开胶片模拟资料；`ML/SOUNDS/MAMBO.WAV`、`BEEP71.WAV`、`BEEP72.WAV` 为项目自用音效素材，如再分发请自行确认适用性。

## macOS 工具依赖（未随包分发）

- `tools/macos/bootflag_r8_mac.py` 运行时需要 Python 包 `pyusb`（BSD-3-Clause）与 `libusb-package`（内含 libusb，LGPL-2.1），由用户自行通过 pip 安装，不随工具包分发。
- `tools/macos/edit_card_flags_mac.py` 的标记偏移与 exFAT 校验和算法参考 Magic Lantern `tools/card-flags/edit_card_flags.py`（WTFPL）和 `simoneluconi/magiclantern-eosr` 的写卡脚本（GPL-2.0）。
- `tools/linux/edit_card_flags.py` 来自 Magic Lantern `tools/card-flags`，保留其版权与 WTFPL 声明。

## 商标声明

Canon、EOS 是 Canon Inc. 的商标。本项目为个人/社区非官方项目，与 Canon Inc. 无任何关联、赞助或认可关系，不提供任何明示或暗示担保。
