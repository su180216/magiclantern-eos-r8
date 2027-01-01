# EOS R8 1.6.0 魔灯测试包 v0.1.0

面向 Canon EOS R8 **固件 1.6.0** 的非官方实验性卡侧测试包，基于 DangLamTung 的 R8 1.5.0 移植树适配到 1.6.0，并使用 Magic Lantern 构建系统。功能说明按实机测试卡上的模块二进制与中文菜单核对。

**实验性 / Pre-release：** 仅在一台 EOS R8 1.6.0 上迭代验证；可能卡死、报错或造成 SD 卡数据损坏，请使用备用卡并备份素材。不要用于 R8 1.5.0 或其他机型/固件。

## 2027-01-02 合规、署名与文档修订

- **补充完整对应源码**：在仓库新增 `source/` 目录并上传 Release 资产 `magiclantern-r8-1.6.0-v0.1.0-source.zip`，包含 v0.1.0 核心与全部随包模块的完整对应源码（GPL-2.0），构建说明见 `source/README.md`。
- **补充署名与来源**：在 `README.md`、`source/README.md` 与 `THIRD_PARTY_NOTICES.md` 中明确署名 **DangLamTung** 并链接 <https://github.com/DangLamTung/magic-lantern-r8_build150>，列出含其代码/辅助代码的模块与核心；补充 USB PTP/WPD 解锁工具与只读 `Peek32` 校验代码的参考来源（`WinHGGG/PSV1-Unlock-Flash-Sync`、`UUhiteCat/R52-Setsuna`）。
- **调整解锁文档**：移除公开文档中的完整原始解锁字节负载/内部协议细节，以 `UNLOCK_OVERVIEW.md` 替代 `UNLOCK_DETAILS.md`；重建 `R8-ML-Prep-Tools-v0.1.0.zip`，移除其中的 `UNLOCK_DETAILS.md` 并加入风险提示。
- **风险与 AI 确认**：`INSTALL.md` 顶部加入醒目风险警告（解锁持久修改机身 NVRAM、R8 关闭/回滚方法未验证）；`AI_INSTALL.md` 要求 AI 在执行解锁前必须完整展示风险并取得机主明确确认，未确认立即停止。
- 修正 `AI_INSTALL.md` 中旧版卡侧包与校验清单的大小/哈希，使其与当前 Release 资产一致。

## 2027-01-01 修订（重要）

- **彻底移除 `ML/MODULES/LOADING.LCK` 启动锁文件机制**：R8 核心不再创建、检查或依赖该文件，加载失败/关机路径也不再处理该锁文件。无论上次是否正常关机，开机都会正常加载模块，不再出现 “Camera was not shut down cleanly. Skipping module loading.”。
- 代价：不再自动跳过疑似崩溃的模块。如果某个模块导致开机卡住、黑屏或反复报错，请关机取出 SD 卡，在电脑上删除 `ML/MODULES/<该模块>.mo`（以及 `ML/SETTINGS/<该模块>.en`）后再试。
- 旧版用户：请用本修订包覆盖 `AUTOEXEC.BIN`、`ML/R8_160.sym`、`ML/MODULES/R8_160.sym`；卡上残留的 `ML/MODULES/LOADING.LCK` 可直接删除，新版不会再生成。

## 2027-01-01 RAW / CRM 与菜单修订（补充）

- `mlv_lite.mo` 改为 CRM-only 两级菜单：Movie 顶层只有 `RAW`（总开关）与 `RAW 设置`；`RAW 设置` 内只有 `CRM 设置`、`RAW 录制设置`、`H.264 代理`、`内存`、`RAW 调试`，不再暴露 MLV/CRX/数据格式选项。
- 修复 30p 4K 全宽 RAW（4016×2256 12-bit CRM）打开或录制时报 Err70/无法启动：4K 全宽补丁改为开机模块初始化阶段一次完成，RAW 关闭且处于短片实时取景时自动关闭 Canon 待机低分辨率；RAW 调试里的 `Standby low res` 菜单改为同步并回读 Canon 实际状态；就绪前会提示真实原因而不是反复要求重启相机。
- 修复中文 `RAW 设置` 未命中 `zzsort` 规则而被排到菜单最下方的问题，恢复 `RAW 设置` 紧跟在 `RAW` 下方。
- 更新时请覆盖 `ML/MODULES/mlv_lite.mo` 与 `ML/MODULES/zzsort.mo`（或解压整包覆盖）；本次不改变核心 `AUTOEXEC.BIN`、其他模块和用户 `ML/SETTINGS/*.cfg`。

## 本版内容

- 核心 `AUTOEXEC.BIN`（v49 修订版；已移除 `LOADING.LCK` 启动锁文件机制；魔灯引导器，不是相机固件；暖银细线菜单、双栏滚动菜单、中文显示）。
- 默认启用 17 个模块：`audiose`、`d10_709`、`filmlut`、`fspost`、`gyrolite`、`hdmidual`、`heatbyp`、`histkeep`、`lowbr4k`、`lvlut`、`mlv_lite`、`ogate`、`ogqpmax`、`recbeep`、`temphud`、`xpan_mmu`、`zzsort`。
- 中文界面资源 `ML/ZH/FONT.BIN`、`ML/ZH/I18N.BIN`。
- LUT 目录（`ML/LUT/`、`ML/LUT_LOG/` 5 个 Canon CL3 `.cube`、`ML/LUT_PHOTO/` 10 个 Fuji `.cube`）、9 个画面遮幅位图、字体文件、`ML/SOUNDS/MAMBO.WAV` 与录像提示音 `BEEP71.WAV` / `BEEP72.WAV`。
- 干净的 `ML/SETTINGS/*.en` 模块启用标记；不包含个人 `.cfg`、`MENUS.CFG`、日志或媒体文件。实机测试卡上的调试模块 `fyprobe` 不属于公开发行包。
- 随附文档：`README.md`、`AI_INSTALL.md`、`install-manifest.json`、`INSTALL.md`、`UNLOCK_OVERVIEW.md`、`RELEASE_NOTES_v0.1.0.md`、`THIRD_PARTY_NOTICES.md`、`LICENSE`、`SHA256SUMS.txt`、`source/README.md`。公开文档只提供解锁风险概览，不包含原始解锁字节负载或内部协议细节。
- 工具包含 Windows 实机验证的 `bootflag16.exe`，以及 macOS 实验脚本 `tools/macos/bootflag_r8_mac.py`、`tools/macos/edit_card_flags_mac.py`、工具源码 `tools/source/` 和带风险提示的说明文档（不再包含 `UNLOCK_DETAILS.md`）。macOS 脚本仅做离线自检，**尚未在 Mac + R8 真机验证**。

## 主要功能

- **Open Gate**：4K 3:2 3840×2560，帧率档位 **24p / 25p / 30p / 50p（没有 60p）**；含自动 Canon 参数切换、C-Log3、IPB / IPB Light 档位与 `OG 10-bit QP range`。与 RAW、原生画幅（XPan）互斥；AF 比原厂慢且可能拉风箱，10-bit 横纹可用 `ogqpmax` 缓解，开启时不要用 HEIF。
- **直出 10-bit 709（`d10_709`）**：C-Log3 经 Canon 官方 `clog3_709.lut` 直出 10-bit 4:2:2 BT.709；可从卡上 `ML/LUT_PHOTO/` 选择 Fuji `.cube` 胶片观感并烘焙进视频；关闭或重启恢复原厂 LUT 映射。
- **CLog3 实时 LUT（`lvlut`）**：读取 `ML/LUT_LOG/` 的 `.cube` 写入 Canon Log LUT 槽，关闭立即恢复原厂 Log LUT。
- **胶片实时 LUT（`filmlut`）**：从 `ML/LUT_PHOTO/` 读取 Fuji `.cube` 应用到照片风格“用户定义 1”；**无内置预设**，关闭恢复原厂照片风格。
- **胶片后期（`fspost`）**：由最新 `IMG_*.JPG` 生成 `XP_*.JPG`，支持 7 种画幅（65:24 XPan、2.39:1、2.00:1、16:9、4:3、6:7、1:1）与胶片颗粒、光晕，保留原 JPG/CR3。
- **原生画幅（MMU）/ XPan（`xpan_mmu`）**：仅在 16:9 模式下使用，支持 65:24 XPan、2.39:1、2.35:1、2.00:1、1.85:1、3:1，输出已裁切 JPG；与 Open Gate 互斥。
- **画面遮幅（核心）**：`ML/CROPMKS` 9 个比例位图（1.85:1、1:1、2.35:1、2:1、2:3、3:4、4:3、4:5、9:16）；仅预览不写入视频；画在魔灯自有层，不挤压画面、不画细线。
- **监看与菜单**：佳能电影机风格直方图/波形图/矢量示波器（大小与位置预设）；`histkeep` 在先用 INFO 打开原厂直方图后于录像时保持显示（标准/强力）；双栏滚动菜单、暖银配色细线图标、最外层开关状态统一为 `开` / `关`、菜单顺序整理（`zzsort`）、无逐帧菜单动画。
- **音频**：`audiose` 扫描 `ML/SOUNDS/` 实际 WAV（24 kHz/16-bit/单声道），支持开机音/快门音/半按快门音，空目录或扫描失败会提示；`recbeep` 用 `BEEP71.WAV` / `BEEP72.WAV` 播放录像开始/结束 Sony 原厂提示音（仅视频，不改照片快门声，开头可能有少量提示音入轨）。
- **RAW/CRM（`mlv_lite`）**：仅 12-bit CRM（`.CRM`）输出，Movie 顶层只保留 `RAW` 与 `RAW 设置`（CRM-only 两级菜单）；**30p 4K 全宽 4016×2256 已修复可打开并录制**，待机低分辨率会自动关闭并同步实际状态；**50p/60p 下 RAW 会被拒绝**并提示改用 24/25/30p（这是 RAW 模块限制，与 Open Gate 无关）。
- **其他辅助**：`lowbr4k` 4K 低码率（仅对原本 ≥50 Mbps 码流生效，15–60 Mbps 目标或比例缩放，设置重启保持）；`temphud` 温度常显；`heatbyp` 过热绕过（会隐藏真实过热保护，慎用）；`hdmidual` HDMI 双屏同录放行；`gyrolite` Gyroflow `.gcsv` 侧车记录；`zzsort` 菜单排序。

## 安装

AI 安装请读仓库 `AI_INSTALL.md`（把项目网址发给 AI 即可）；人工步骤见 `INSTALL.md`：

1. 确认相机为 EOS R8，固件 1.6.0。
2. 机主阅读 `INSTALL.md` 顶部风险并明确确认后，用 `bootflag16.exe`（Windows，实机验证）一次性开启机身 BootDisk；macOS 可尝试实验脚本 `tools/macos/bootflag_r8_mac.py`，失败则改用 Windows 或 Windows 虚拟机（USB 直通）。解锁会持久修改机身 NVRAM，R8 关闭/回滚方法未验证。
3. 在相机内格式化备用 SD 卡，将 `magiclantern-r8-1.6.0-v0.1.0.zip` 解压到卡根目录。
4. 用 `write_exfat_boot_flags.py`（exFAT）或 `write_boot_flags.py`（FAT32）写入 `EOS_DEVELOP` + `BOOTDISK`；Linux 用 `edit_card_flags.py --eos-develop --bootdisk`；macOS 可尝试 `tools/macos/edit_card_flags_mac.py`（实验性）。
5. 安全弹出后插卡开机，按垃圾桶（删除）键打开魔灯菜单。

更新时覆盖 `AUTOEXEC.BIN` 和 `ML/`，保留自己的 `ML/SETTINGS/*.cfg`。

## 已验证范围与限制

- **已实机验证**：R8 固件 1.6.0（单台测试机）的核心启动、菜单、Open Gate 50p 打开/录制、自动 Canon 参数切换、模块加载与多项功能迭代。
- **未完整验证**：长期稳定性、所有 SD 卡型号/容量、不同菜单语言、所有功能组合、其他 R8 固件或其他 EOS R 机型；macOS 解锁/写卡脚本未在 Mac 真机验证。
- **已知限制**：Open Gate 最高 50p，无 60p；Open Gate AF 比原厂慢且可能拉风箱，10-bit 横纹可用 `ogqpmax` 缓解；Open Gate 与 RAW / 原生画幅互斥；RAW 在 50p/60p 下被禁止；录像提示音开头可能有少量进入音轨；`heatbyp` 长时间录制需自行监控温度。
- **不要上传**：ROM dump、机身固件文件、照片/视频、卡镜像、序列号或其他个人信息。

## 校验值

- `magiclantern-r8-1.6.0-v0.1.0.zip`（5,851,278 B）  
  `SHA256: 39c15bbcb7c0dd741bed86e0c8d34b2ad7bc34f4802ad19d876d71cfc6fc739e`
- `R8-ML-Prep-Tools-v0.1.0.zip`（44,873 B）  
  `SHA256: 00d20f62b6bc3b98d6136229244c45a068a572afcb08e3d0828566916f4c8420`
- `magiclantern-r8-1.6.0-v0.1.0-source.zip`（12,856,527 B）  
  `SHA256: 3845505b940e4de96acbb888ca67305ce69f6e8705254c391c3bc2982e174afd`
- `AUTOEXEC.BIN`（353,408 B）  
  `SHA256: b88235fc384b1b5f87b9c8c08b3b2587cbddf97551d93f20bd882490c31a00f3`
- `ML/R8_160.sym`（`ML/MODULES/R8_160.sym` 同内容）  
  `SHA256: 7b095b72d575866d4b154274d738a7fad46207453ded9573d55fbd556224c3b3`
- `ML/MODULES/zzsort.mo`  
  `SHA256: 4dd91b62dbd6dc10fb1ce3391014a289e7384ec9b1f5dff72cb23dfa92de0dcf`
- `ML/MODULES/mlv_lite.mo`  
  `SHA256: 48c8c843607effb61fceddf8e4e7f9e401d51d789140f876e43048d3f91effb6`
- `ML/ZH/I18N.BIN`  
  `SHA256: 4549860820b6506c580b3a80fe207ada19727e0c464ab2e33facf0f86560bc2e`

其余卡侧文件校验值见 Release 资产 `SHA256SUMS.txt`。

## 许可证与致谢

GPL-2.0。本项目以 **DangLamTung** 的 [magic-lantern-r8_build150](https://github.com/DangLamTung/magic-lantern-r8_build150) R8 1.5.0 移植为基线适配到 1.6.0；`fspost`、`mlv_lite`、`ogate`、`audiose`、`ogqpmax`、`lvlut`、`xpan_mmu` 及使用 `cube_conv.h` 的 `filmlut`、`d10_709` 等含其代码，核心符号与属性辅助也来自该移植树。完整来源、USB PTP/WPD 解锁与 `Peek32` 校验代码来源见 `THIRD_PARTY_NOTICES.md`。Magic Lantern 上游及 [simoneluconi/magiclantern-eosr](https://github.com/simoneluconi/magiclantern-eosr)、[WhiteAvocad0/r-mod](https://github.com/WhiteAvocad0/r-mod) 等公开研究项目为本移植提供基础与参考。Canon、EOS 是 Canon Inc. 的商标；本项目非 Canon 官方项目，不提供任何担保。
