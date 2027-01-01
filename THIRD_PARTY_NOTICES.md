# 第三方组件与许可说明

本项目整体按 **GNU General Public License v2.0**（见 [LICENSE](LICENSE)）发布。以下列出主要上游项目与第三方组件；完整条款以各项目原始许可证为准。

## Magic Lantern

- 项目：Magic Lantern
- 许可：GPL-2.0
- 说明：本项目核心、模块接口、构建系统与大部分模块代码派生自 Magic Lantern 及 EOS R 系列社区移植。

## EOS R 社区移植项目

- [simoneluconi/magiclantern-eosr](https://github.com/simoneluconi/magiclantern-eosr)（EOS R6，GPL-2.0）
  - 参考内容：EOS R 系列魔灯移植结构、安装流程、发行包组织方式；`R8-ML-Prep-Tools` 中的 Windows/FAT32/exFAT 写卡标记辅助脚本来自该项目 `tools/r6/`，按 GPL-2.0 使用并署名。
- [WhiteAvocad0/r-mod](https://github.com/WhiteAvocad0/r-mod)（EOS R5，GPL-2.0-or-later）
  - 参考内容：EOS R 系统模块组织、测试记录与发布说明格式。
- DLT、R6、R5、R5 Mark II、R62、EOS R 等公开魔灯/固件研究项目
  - 参考内容：公开技术思路、接口与兼容性研究；不包含其整份仓库。

## 图标

- [Lucide](https://lucide.dev/) 图标
- 许可：ISC License
- 说明：菜单左栏图标基于 Lucide 线性图标调整描边后内嵌到核心。

ISC 许可要点：允许为任何目的使用、复制、修改和/或分发本软件，前提是保留版权声明与许可声明；软件按“原样”提供，不附带任何明示或暗示担保。

## 音频与 LUT 素材

- `ML/LUT/`、`ML/LUT_LOG/`、`ML/LUT_PHOTO/` 中的 LUT 文件来自项目自带素材与公开胶片模拟资料，仅随魔灯包提供。
- `ML/SOUNDS/MAMBO.WAV`、`BEEP71.WAV`、`BEEP72.WAV` 为项目自用音效素材；如用于再分发请自行确认素材来源与适用性。

## macOS 工具依赖（未随包分发）

- `tools/macos/bootflag_r8_mac.py` 运行时需要 Python 包 `pyusb`（BSD-3-Clause）与 `libusb-package`（内含 libusb，LGPL-2.1）；由用户自行通过 pip 安装，不随本工具包分发。
- `tools/macos/edit_card_flags_mac.py` 的标记偏移与 exFAT 校验和算法参考 Magic Lantern `tools/card-flags/edit_card_flags.py`（WTFPL）和 `simoneluconi/magiclantern-eosr` 的写卡脚本（GPL-2.0）。

## 商标声明

Canon、EOS 是 Canon Inc. 的商标。本项目为个人/社区非官方项目，与 Canon Inc. 无任何关联、赞助或认可关系，不提供任何明示或暗示担保。
