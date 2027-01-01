# R8 1.6.0 魔灯 v0.1.0（首个公开测试版）

首个面向 Canon EOS R8 **固件 1.6.0** 的公开测试发行包。基于 Magic Lantern 1.6.0 移植树，包含 Open Gate、10-bit 直出与实时 LUT、胶片后期、XPan 静态照片、画面遮幅、中文双栏菜单与录制辅助模块。

**Pre-release / 实验性：** 仅在一台 EOS R8 1.6.0 上实机迭代验证；可能卡死、报错或造成 SD 卡数据损坏，请使用备用卡并备份素材。不要用于 R8 1.5.0 或其他机型/固件。

## 本版内容

- 核心 `AUTOEXEC.BIN`（v49，石墨琥珀/暖银菜单 UI、双栏滚动菜单、中文显示）。
- 默认启用 17 个模块：
  `audiose`、`d10_709`、`filmlut`、`fspost`、`gyrolite`、`hdmidual`、`heatbyp`、`histkeep`、`lowbr4k`、`lvlut`、`mlv_lite`、`ogate`、`ogqpmax`、`recbeep`、`temphud`、`xpan_mmu`、`zzsort`。
- 中文界面资源 `ML/ZH/FONT.BIN`、`ML/ZH/I18N.BIN`。
- 内置 LUT、Log/照片 LUT 目录、画面遮幅位图、字体文件、曼波音效 `ML/SOUNDS/MAMBO.WAV` 与录像提示音 `BEEP71.WAV` / `BEEP72.WAV`。
- 干净的 `.en` 模块启用标记；不含个人 `.cfg`、`MENUS.CFG`、日志或媒体文件。
- 随附文档：`README.md`、`INSTALL.md`、`UNLOCK_DETAILS.md`、`RELEASE_NOTES_v0.1.0.md`、`THIRD_PARTY_NOTICES.md`、`LICENSE`、`SHA256SUMS.txt`。其中 `UNLOCK_DETAILS.md` 补齐了 R8 1.6.0 解锁的完整字节负载、返回码与校验方式，并附 R62（EOS R6 Mark II）解锁方式对照（仅资料参考，不用于 R8）。
- 工具包新增 macOS 实验支持：`tools/macos/bootflag_r8_mac.py`（pyusb/libusb USB PTP 解锁）、`tools/macos/edit_card_flags_mac.py`（FAT16/FAT32/exFAT 写卡标记）和 `tools/macos/README-macOS.md`。macOS 脚本只做了离线自检，**尚未在 Mac + R8 真机验证**；实机验证路径仍是 Windows `bootflag16.exe`。

## 主要功能

- **Open Gate**：4K 3:2 3840×2560，24–30p 与 50/60p；恢复自动 Canon 参数切换；含 C-Log、码率档位与 `OG 10-bit QP range`。
- **直出 10-bit 709 + 胶片观感**：`d10_709` 直出 10-bit 4:2:2 BT.709；`filmlut` 内置 16 组胶片观感并扫描 `ML/LUT` 的 `.cube`；`lvlut` 提供 CLog3 实时 LUT。
- **胶片后期**：`fspost` 拍摄后画幅裁切（7 比例）+ 胶片颗粒/光晕，保留原 JPG/CR3。
- **XPan 静态照片**：`xpan_mmu` 原生多画幅 XPan 静态照片，输出已裁切画面。
- **画面遮幅**：2.35:1、2:1、1.85:1、竖屏/方形等预设；仅预览不写入视频；画在魔灯自有层，不挤压画面、不画细线。
- **监看与菜单**：佳能电影机风格直方图/波形图/矢量示波器（大小与位置预设）；双栏滚动菜单、左栏图标、右侧滚动条；统一最外层开关状态显示为 `开` / `关`；菜单顺序已按拍摄/录像/音频等需求重排。
- **音频**：`audiose` 扫描 `ML/SOUNDS` 实际 WAV 文件自定义开机音/快门音/半按快门音，空目录如实提示；`recbeep` 提供录像开始/结束提示音。
- **RAW/CRM**：`mlv_lite` 走 CRM/RAW 路线；4K50/60p RAW 受 1.6.0 固件限制会被禁止并给出中文提示。
- **其他辅助**：`lowbr4k` 4K 低码率、`histkeep` 录像保留原厂直方图、`temphud` 温度 HUD、`heatbyp` 过热绕过、`hdmidual` HDMI 双屏录像放行、`gyrolite` Gyroflow 侧车记录、`zzsort` 菜单排序。

## 安装

完整步骤见仓库 `INSTALL.md`：

1. 用 `bootflag16.exe`（Windows，实机验证）一次性开启机身 BootDisk/Bootflag；macOS 可尝试实验脚本 `tools/macos/bootflag_r8_mac.py`，失败则改用 Windows 或 Windows 虚拟机（USB 直通）。
2. 在相机内格式化 SD 卡，将 `magiclantern-r8-1.6.0-v0.1.0.zip` 解压到卡根目录。
3. 用 `write_exfat_boot_flags.py`（exFAT）或 `write_boot_flags.py`（FAT32）写入 `EOS_DEVELOP` + `BOOTDISK`；Linux 用 `edit_card_flags.py --eos-develop --bootdisk`；macOS 可尝试 `tools/macos/edit_card_flags_mac.py`（实验性）。
4. 安全弹出后插卡开机，按垃圾桶键打开魔灯菜单。

更新时覆盖 `AUTOEXEC.BIN` 和 `ML/`，保留自己的 `ML/SETTINGS/*.cfg`。

## 已验证范围与限制

- **已实机验证**：R8 固件 1.6.0（单台测试机）的核心启动、菜单、Open Gate 50p 打开/录制、自动 Canon 参数切换、模块加载与多项功能迭代。
- **未完整验证**：长期稳定性、所有 SD 卡型号/容量、不同菜单语言、所有功能组合、其他 R8 固件或其他 EOS R 机型；macOS 解锁/写卡脚本未在 Mac 真机验证。
- **已知限制**：RAW 在 50/60p 下被禁止；录像提示音开头可能有少量进入音轨；`heatbyp` 长时间录制需自行监控温度；1.6.0 的部分功能仍属实验性。
- **不要上传**：ROM dump、机身固件文件、照片/视频、卡镜像、序列号或其他个人信息。

## 校验值

- `magiclantern-r8-1.6.0-v0.1.0.zip`（5,838,892 B）  
  `SHA256: d544ece9e720c7f333dd636681c9511eb99b8c3b1c2c35c5e557aa69531083a3`
- `R8-ML-Prep-Tools-v0.1.0.zip`（50,175 B）  
  `SHA256: 3e4db2c4fa9ccd8ee50acb4ba0b2a04924c40c4fc6ea37af472d469f8843afd0`
- `AUTOEXEC.BIN`（353,728 B）  
  `SHA256: 1b35bfaca24386215a1cff06e1d1081f9a236e8a615896866fbb7b8e1f822ca2`
- `ML/R8_160.sym`  
  `SHA256: a9c53dad0ca928b45dccf58776f6582e85a88f83b8e2b56dee15c72a59984d99`
- `ML/MODULES/zzsort.mo`  
  `SHA256: 9c48ee86f86c7ea1e37ba6194897ba735b22407d7baaf56b2613e1847b744b3e`
- `ML/ZH/I18N.BIN`  
  `SHA256: 4549860820b6506c580b3a80fe207ada19727e0c464ab2e33facf0f86560bc2e`

其余文件校验值见 Release 资产 `SHA256SUMS.txt`。

## 许可证与致谢

GPL-2.0。Magic Lantern 上游及 [simoneluconi/magiclantern-eosr](https://github.com/simoneluconi/magiclantern-eosr)、[WhiteAvocad0/r-mod](https://github.com/WhiteAvocad0/r-mod) 等公开研究项目为本移植提供基础与参考。Canon、EOS 是 Canon Inc. 的商标；本项目非 Canon 官方项目，不提供任何担保。
