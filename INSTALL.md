# 安装与更新（Canon EOS R8 固件 1.6.0）

> **⚠️ 解锁前必读（请先完整阅读本段）**
>
> 第 1 步会利用相机 USB PTP 调试接口，**持久修改机身内部的 Bootflag / BootDisk 状态（写入 NVRAM）**，不是临时改动。
>
> - 本项目**尚未在 EOS R8 上验证关闭 Bootflag / 回滚该内部状态的方法**；不要照搬 EOS R6 Mark II 的关闭地址、脚本或固件签名。
> - 解锁及后续安装可能导致相机异常、需要维修，或带来保修与数据损失风险；请先备份素材，并确认相机是 **EOS R8、固件 1.6.0**。
> - 只有在机主已完整阅读本风险说明并明确同意承担风险时才可继续；不同意或不确定请立即停止。
> - 公开文档不提供原始解锁字节负载或内部协议细节；需要人工协助请通过项目 Issue 联系维护者，不要自行猜测或拼凑命令。

**仅适用于 Canon EOS R8 + 固件 1.6.0**；1.5.0 或其他机型、其他固件请勿使用。

> 把项目网址发给 AI 安装：请让 AI 先读取 [AI_INSTALL.md](AI_INSTALL.md) 和 [install-manifest.json](install-manifest.json)，按 AI 安装手册执行；本文件面向人工操作。

## 需要准备

- Canon EOS R8，机身固件 **1.6.0**（在相机菜单中确认固件版本，不是 1.6.0 立即停止）。
- 一张备用 SD 卡，建议先在相机内格式化（大于 32GB 的卡会被格式化为 exFAT）。
- Windows 电脑 + 读卡器（推荐）；macOS 可使用工具包内的实验脚本（未在 Mac 真机验证）；Linux 可用于写卡标记。
- 发行包：`magiclantern-r8-1.6.0-v0.1.0.zip`（<https://github.com/su180216/magiclantern-eos-r8/releases/download/v0.1.0/magiclantern-r8-1.6.0-v0.1.0.zip>）。
- 准备工具包：`R8-ML-Prep-Tools-v0.1.0.zip`（<https://github.com/su180216/magiclantern-eos-r8/releases/download/v0.1.0/R8-ML-Prep-Tools-v0.1.0.zip>）。
- 校验值见 [SHA256SUMS.txt](https://github.com/su180216/magiclantern-eos-r8/releases/download/v0.1.0/SHA256SUMS.txt) 与 [RELEASE_NOTES_v0.1.0.md](RELEASE_NOTES_v0.1.0.md)。

> 安装分两步：先一次性开启机身 **BootDisk / Bootflag**，再制作带启动标记的魔灯卡。Bootflag 开启后会保留在机身；只插普通卡不会启动魔灯。

## 第 1 步：一次性开启机身 BootDisk

1. 确认机主已阅读本文顶部的风险提示并明确同意继续。
2. 相机**不插卡**，关机状态下用 USB 连接电脑，然后开机（确保相机被识别为 Canon R8）。
3. 解压 `R8-ML-Prep-Tools-v0.1.0.zip`：
   - **Windows（实机验证，推荐）**：运行 `tools\windows\bootflag16.exe`，按工具提示操作。
   - **macOS（实验性，未在 Mac 真机验证）**：按 `tools/macos/README-macOS.md` 安装依赖并运行实验脚本；如果报错或无法占用 USB 接口，改用 Windows 电脑或 Parallels/VMware 虚拟机（USB 直通）运行 `bootflag16.exe`。
4. 仅当看到成功标记 `RESULT: UNLOCK+EnableBootDisk WORKS`（Windows 版或 macOS 脚本版）后，关闭程序/脚本并断开 USB。
5. 若工具提示找不到设备、机型/固件不符、返回错误或没有出现成功标记，**立即停止操作**，不要继续写卡，也不要反复尝试或改用未知方法。

说明：该工具只负责开启机身 BootDisk，不会修改相机固件。解锁风险与持久化说明见上；原始解锁负载和内部协议细节不在公开文档中提供，如工具失败或需要人工协助，请通过项目 Issue 联系维护者。

## 第 2 步：制作魔灯卡

1. 在相机中格式化 SD 卡，关机后取出，用读卡器连接电脑。
2. 将 `magiclantern-r8-1.6.0-v0.1.0.zip` **解压到卡根目录**。解压后应看到：
   - `AUTOEXEC.BIN`
   - `BEEP71.WAV`
   - `BEEP72.WAV`
   - `ML/`（内含 `MODULES/`、`SETTINGS/`、`ZH/`、`LUT/` 等）
3. 写入卡启动标记 `EOS_DEVELOP` + `BOOTDISK`：
   - **Windows（exFAT，推荐）**：以管理员身份打开命令提示符，进入解压后的 `R8-ML-Prep-Tools-v0.1.0\tools\windows` 目录后执行：
     ```
     python write_exfat_boot_flags.py H C:\ml_backup
     ```
     把 `H` 换成 SD 卡盘符；`C:\ml_backup` 是保存引导扇区备份的目录。脚本需要 Python 3（仅写卡标记需要；`bootflag16.exe` 为独立程序）。
   - **Windows（FAT32，32GB 及以下卡）**：
     ```
     python write_boot_flags.py H C:\ml_backup
     ```
   - **Linux**：卸载分区后执行：
     ```
     sudo python3 edit_card_flags.py --eos-develop --bootdisk /dev/sdX1
     sync
     ```
     把 `/dev/sdX1` 换成 SD 卡第一分区；写错设备会破坏硬盘数据。
   - **macOS（实验性，未在 Mac 真机验证；仅支持 exFAT/FAT32/FAT16）**：`diskutil list` 找到 SD 卡和分区（如 `/dev/disk4s1`），先 `diskutil unmountDisk /dev/disk4`，再执行：
     ```
     sudo python3 tools/macos/edit_card_flags_mac.py /dev/rdisk4s1 --backup-dir ./card_backup
     diskutil eject /dev/disk4
     ```
     脚本只接受 `/dev/diskNsX` 分区切片，写前备份前 24 扇区并回读校验；失败时不要使用该卡，先按提示恢复备份或改用 Windows 脚本。
4. Windows 写 exFAT 标记时脚本会锁卷并卸载；macOS 需先手动卸载整卡并传入分区切片。完成后再检查一遍卡上 `AUTOEXEC.BIN` 和 `ML/` 是否完整，若丢失则重新解压一次。
5. 使用“安全删除硬件”弹出 SD 卡，等待系统确认后再拔出。

## 第 3 步：首次启动与核对

1. 相机**关机**状态下插入魔灯卡。
2. 开机；魔灯自动加载，相机其他功能保持原厂行为。
3. 按相机背面的 **垃圾桶（删除）键** 打开魔灯菜单。首次进入后可正常关机，设置会写入 `ML/SETTINGS/magic.cfg`。
4. 核对：重新把卡插入读卡器时，应能看到 `ML/LOGS/MODULES.LOG` 与 `ML/SETTINGS/magic.cfg`；`ML/LOGS/MODULES.LOG` 中应列出已加载模块。

## 更新版本

1. 先备份卡上 `ML/SETTINGS/`（保存个人设置）。
2. 将新版 zip 中的 `AUTOEXEC.BIN` 和 `ML/` 覆盖到卡根目录；保留自己的 `ML/SETTINGS/*.cfg`。
3. 发行包只包含干净的模块启用标记（`*.en`），不包含个人 `.cfg`、日志或媒体文件。
4. 更新核心后请同时更新 `ML/R8_160.sym` 与 `ML/MODULES/R8_160.sym`（发行包已配对）。
5. 本修订版已彻底移除 `ML/MODULES/LOADING.LCK` 启动锁文件机制：开机始终加载模块，卡上旧版残留的 `ML/MODULES/LOADING.LCK` 可直接删除，新版不会再创建。若某个模块导致开机异常，请关机取卡，在电脑上删除对应的 `ML/MODULES/<模块>.mo` 与其 `.en` 标记。

## 回滚 / 恢复正常

- 关机、取出魔灯卡，再开机即可恢复正常原厂使用；**但已经开启的机身内部 Bootflag 仍会保留**。
- 不建议直接删除带有 `BOOTDISK` 标记卡上的 `AUTOEXEC.BIN`：已开启 Bootflag 的相机遇到带启动标记但没有 `AUTOEXEC.BIN` 的卡可能停在开机阶段。若要清除卡上的启动标记，请用写卡工具恢复备份/清除标记（或重新在相机内格式化该卡）。
- **相机内格式化会清除 SD 卡上的启动标记**，格式化后需要重新执行第 2 步写标记。
- **本项目没有在 R8 上验证关闭机身内部 Bootflag 的方式**；不要照搬 R62 的 `DisableBootDisk` 地址、脚本或固件签名。若解锁后相机出现异常且拔卡无法恢复，请停止自行操作并寻求专业维修。

## 故障排查

- **开机卡住 / 黑屏**：关机拔卡再开机；检查卡上 `AUTOEXEC.BIN` 是否为 R8 1.6.0 版本、`ML/` 是否完整、启动标记是否写入正确。
- **进不去魔灯菜单**：确认 Bootflag 已开启、卡已写入 `EOS_DEVELOP` + `BOOTDISK`、`AUTOEXEC.BIN` 在卡根目录；按垃圾桶键。
- **模块没加载**：先确认已更新到移除 `LOADING.LCK` 机制的新版核心（旧版正常关机也可能残留 `ML/MODULES/LOADING.LCK`，删除后重启即可）；再查看 `ML/LOGS/MODULES.LOG`，确认 `ML/SETTINGS/<模块名>.en` 存在，且两份 `R8_160.sym` 与 `AUTOEXEC.BIN` 为同一版发行包配对文件。
- **菜单显示问号 / 缺字**：确认 `ML/ZH/FONT.BIN` 与 `ML/ZH/I18N.BIN` 均存在且未被旧版覆盖。
- **格式化后无法启动**：重新写启动标记；这是正常现象。
- **提交问题时**：附上 `ML/LOGS/` 相关日志、复现步骤、卡文件系统与版本号；**不要上传 ROM、固件文件、照片、视频或卡镜像**。

## 许可

安装与使用即表示你理解这是非官方实验性项目，风险自负。代码与二进制按 GNU GPL v2 提供，详见 [LICENSE](LICENSE)。

启动标记脚本与 Windows 辅助脚本的部分实现参考 [simoneluconi/magiclantern-eosr](https://github.com/simoneluconi/magiclantern-eosr)（GPL-2.0），详见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。
