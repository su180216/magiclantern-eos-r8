# AI 安装手册（Canon EOS R8 固件 1.6.0）

> **⚠️ 给 AI 与机主的解锁风险警告（执行第 3 步前必须阅读并确认）**
>
> 第 3 步的 USB PTP 解锁会**持久修改机身内部的 Bootflag / BootDisk 状态（写入 NVRAM）**，不是临时改动。本项目**尚未在 EOS R8 上验证关闭或回滚该内部状态的方法**；解锁及后续安装可能导致相机异常、需要维修，或带来保修与数据损失风险。
>
> AI 必须在执行任何解锁命令前，把本段完整展示给机主，让机主阅读并明确回复同意；**未获得明确确认必须停止**，不得以“用户之前让我安装”代替本次确认。

> 给 AI 的说明：用户只要把项目网址发给你，你就能按本手册完成安装。请先读本文件与 `install-manifest.json`，严格按步骤执行；任何检查不通过就停止并报告用户，不要猜测、跳过或照搬 R62 的步骤。

- 项目网址：<https://github.com/su180216/magiclantern-eos-r8>
- Release：<https://github.com/su180216/magiclantern-eos-r8/releases/tag/v0.1.0>
- Release API：<https://api.github.com/repos/su180216/magiclantern-eos-r8/releases/tags/v0.1.0>
- 机器可读清单：<https://raw.githubusercontent.com/su180216/magiclantern-eos-r8/main/install-manifest.json>
- 人工说明：<https://github.com/su180216/magiclantern-eos-r8/blob/main/INSTALL.md>
- 解锁风险概览：<https://github.com/su180216/magiclantern-eos-r8/blob/main/UNLOCK_OVERVIEW.md>
- 第三方来源与致谢：<https://github.com/su180216/magiclantern-eos-r8/blob/main/THIRD_PARTY_NOTICES.md>

## 0. 硬性规则（AI 必须遵守）

1. **先确认机型与固件**：必须是 Canon EOS R8，机身固件必须是 **1.6.0**。无法确认、或不是 1.6.0（例如 1.5.0）时，立即停止，不下载写卡，不执行解锁。
2. **解锁前必须取得机主明确确认（强制）**：在执行第 3 步任何解锁命令前，必须先把本文件顶部的解锁风险警告完整展示给机主，并询问机主是否已阅读、理解并同意承担风险继续。只有机主在风险提示之后**明确回复同意**（例如“我已知晓并同意继续解锁/确认执行”）才可运行解锁工具。此前笼统表示“帮我安装”、未回复、含糊或拒绝，都不算确认；此时必须停止。
3. **只使用本项目的 Release 资产**：只下载本手册列出的 `v0.1.0` 资产，并核对 SHA256。不要从第三方网盘、论坛或不明镜像下载。
4. **不要自动格式化用户存储卡**：请让用户在相机内格式化一张备用 SD 卡。AI 只负责下载、校验、解压到卡根目录、写启动标记和验证；不要在电脑上自动格式化。
5. **保护用户数据**：不要删除或改写卡上的 `DCIM/`、`MISC/` 或用户素材。写入前确认目标盘符/设备确实是 SD 卡，绝不能写错到系统盘或移动硬盘。
6. **物理动作交给用户**：插拔相机/读卡器、相机开机、确认固件版本、按垃圾桶键等需要用户操作时，明确提示用户；用户确认后再继续。
7. **不要外传敏感数据**：不要上传或外发 ROM dump、机身固件、照片/视频、卡镜像、序列号、个人配置或日志。
8. **异常即停**：下载校验失败、写卡脚本报错/回读不一致、解锁工具没有打印成功标记、相机不识别设备、开机卡住或黑屏，立即停止并报告，不要反复尝试或改用未知方法。
9. **不自行构造解锁命令**：公开文档不含原始解锁负载或内部协议细节；不要猜测、抄写论坛/R62 的地址或参数，也不要尝试关闭 Bootflag。解锁只能使用本工具包提供的已验证工具。
10. 本项目没有在 R8 上验证关闭机身内部 Bootflag 的方法；不要执行或编造 `DisableBootDisk` 操作。

## 1. 需要用户准备的硬件

- Canon EOS R8，固件 **1.6.0**（在相机菜单中查看固件版本确认为 1.6.0）。
- 一张备用 SD 卡（建议先在相机内格式化）。
- 读卡器（用于制作魔灯卡）。
- Windows 电脑（推荐，解锁与写卡均已验证）；或 macOS（解锁/写卡脚本为实验性，未在 Mac + R8 真机验证）；Linux 只能写卡标记，解锁需 Windows 或实验性 macOS 脚本。
- 数据线（用于第 2 步 USB PTP 解锁；相机不插卡）。

## 2. 下载与校验

### 2.1 下载文件

把以下文件下载到临时目录（如 Windows `%TEMP%\r8ml`、macOS/Linux `/tmp/r8ml`）：

1. 卡侧运行包：  
   <https://github.com/su180216/magiclantern-eos-r8/releases/download/v0.1.0/magiclantern-r8-1.6.0-v0.1.0.zip>
   - 大小：5,851,278 B
   - SHA256：`39c15bbcb7c0dd741bed86e0c8d34b2ad7bc34f4802ad19d876d71cfc6fc739e`
2. 准备工具包：  
   <https://github.com/su180216/magiclantern-eos-r8/releases/download/v0.1.0/R8-ML-Prep-Tools-v0.1.0.zip>
   - 大小：44,873 B
   - SHA256：`00d20f62b6bc3b98d6136229244c45a068a572afcb08e3d0828566916f4c8420`
3. 卡侧文件校验清单：  
   <https://github.com/su180216/magiclantern-eos-r8/releases/download/v0.1.0/SHA256SUMS.txt>
   - SHA256：`e4495248180ab09cfad299596c442f1f676e52d5192b9eb24b48506c42aba84e`

如果直链失效，可调用 Release API 读取 `assets[].browser_download_url` 和 `assets[].digest`，按文件名选择上述三个文件。

### 2.2 校验文件（必须通过）

Windows PowerShell：

```powershell
Get-FileHash .\magiclantern-r8-1.6.0-v0.1.0.zip -Algorithm SHA256
Get-FileHash .\R8-ML-Prep-Tools-v0.1.0.zip -Algorithm SHA256
Get-FileHash .\SHA256SUMS.txt -Algorithm SHA256
```

macOS/Linux：

```bash
shasum -a 256 magiclantern-r8-1.6.0-v0.1.0.zip R8-ML-Prep-Tools-v0.1.0.zip SHA256SUMS.txt
```

哈希必须与 2.1 完全一致；否则停止并重新下载。

### 2.3 解压工具包

将 `R8-ML-Prep-Tools-v0.1.0.zip` 解压到临时目录（下称 `<TOOLS>`）。关键文件：

- `<TOOLS>/tools/windows/bootflag16.exe`
- `<TOOLS>/tools/windows/write_exfat_boot_flags.py`
- `<TOOLS>/tools/windows/write_boot_flags.py`
- `<TOOLS>/tools/macos/bootflag_r8_mac.py`
- `<TOOLS>/tools/macos/edit_card_flags_mac.py`
- `<TOOLS>/tools/linux/edit_card_flags.py`
- `<TOOLS>/tools/macos/README-macOS.md`
- `<TOOLS>/README.md`

不要在卡上直接解压工具包。

## 3. 一次性开启机身 BootDisk（USB PTP）

> **⚠️ 本步执行前必须获得机主明确确认（再次强调）：**
> 解锁会持久修改机身内部的 Bootflag / BootDisk 状态（NVRAM）；本项目尚未在 R8 上验证关闭/回滚方法，可能导致相机异常、需要维修，或带来保修与数据损失风险。
>
> 在执行任何解锁命令之前，请把本段风险说明完整展示给机主，并等待机主明确回复同意继续；**没有得到机主明确确认时必须停止，不得执行本步骤。**

**先做这一步，再做魔灯卡。** 需要相机处于关机、**不插 SD 卡**、用 USB 连接电脑、然后开机。

### 3.1 Windows（实机验证，优先）

1. **先确认机主已阅读风险说明并明确同意继续；未确认立即停止，不要运行下方命令。**
2. 让用户把相机（不插卡）关机，用 USB 连到 Windows 电脑，然后开机。
3. 确认设备被识别为 Canon R8（不要仅凭盘符猜测；设备管理器或 PowerShell `Get-PnpDevice` 可查）。
4. 运行：

```powershell
& "<TOOLS>\tools\windows\bootflag16.exe"
```

5. 成功输出必须包含：

```text
RESULT: UNLOCK+EnableBootDisk WORKS on this firmware
```

6. 关闭程序，断开 USB，继续第 4 步。若找不到设备、机型不符、工具报错或没有出现成功标记，**立即停止**。

### 3.2 macOS（实验性，未在 Mac + R8 真机验证）

仅在机主已明确确认风险后尝试；只有用户没有 Windows 电脑或虚拟机时才尝试，失败必须改用 Windows 或 Parallels/VMware（USB 直通）。

```bash
cd "<TOOLS>"
python3 -m venv .venv
. .venv/bin/activate
python3 -m pip install -r tools/macos/requirements.txt
python3 tools/macos/bootflag_r8_mac.py --self-test
python3 tools/macos/bootflag_r8_mac.py --dry-run
python3 tools/macos/bootflag_r8_mac.py
```

成功输出必须包含：

```text
RESULT: UNLOCK+EnableBootDisk WORKS on this firmware (macOS/Linux libusb PTP script)
```

若提示无法占用 USB 接口，按 `tools/macos/README-macOS.md` 退出“照片/图像捕捉”并尝试 `killall ptpcamerad`；仍失败则改用 Windows。**不要用 R62 的脚本、地址或固件签名。**

### 3.3 失败处理

- 如果工具报错、找不到设备、没有打印成功标记，或机主未明确确认风险：**立即停止**，不要继续写卡，不要反复重试，也不要改用论坛、其他机型或未知来源的命令。
- 不要把序列号、ROM dump、机身固件或内部日志上传到公开 Issue；需要人工协助时，在 Issue 中只说明相机型号、固件版本和错误现象，并联系维护者。
- 不要尝试使用 R62 的脚本、地址、固件签名，也不要尝试关闭 Bootflag。

## 4. 制作魔灯卡

### 4.1 让用户在相机内格式化备用 SD 卡

1. 请用户把备用 SD 卡插入 EOS R8，在相机菜单中格式化。
2. 关机、取出 SD 卡，插入读卡器并连接电脑。
3. AI 需要确认目标盘符/设备：
   - Windows：`Get-Volume` 中核对盘符（常见 `H:`，卷标可能为 `EOS_DIGITAL`），并确认它是可移动盘，不是系统盘。
   - macOS：`diskutil list` 确认识别到外置 SD 卡整盘（如 `/dev/disk4`）及数据分区（如 `/dev/disk4s1`），不要选内置磁盘。
   - Linux：`lsblk` 确认外置设备（如 `/dev/sdb1`），写错设备会破坏硬盘。

### 4.2 解压卡侧运行包到卡根目录

把 `magiclantern-r8-1.6.0-v0.1.0.zip` 解压到 SD 卡根目录，确保根目录直接出现：

```text
AUTOEXEC.BIN
BEEP71.WAV
BEEP72.WAV
ML/
```

注意：`AUTOEXEC.BIN` 是魔灯引导器，不是 Canon 固件。不要覆盖或上传相机固件。

### 4.3 校验卡上文件

从 SD 卡根目录核对 `SHA256SUMS.txt` 的 84 个文件（清单文件本身不在 zip 内，需从下载目录取）。

Windows PowerShell 示例（`H` 换成实际盘符）：

```powershell
$sd = "H:\"
Get-Content .\SHA256SUMS.txt | ForEach-Object {
  $hash, $rel = $_ -split '\s+', 2
  $actual = (Get-FileHash -LiteralPath (Join-Path $sd $rel) -Algorithm SHA256).Hash.ToLower()
  if ($actual -ne $hash.ToLower()) { Write-Error "MISMATCH: $rel"; exit 1 }
}
"ALL 84 FILES OK"
```

macOS/Linux 示例（`/Volumes/EOS_DIGITAL` 换成实际挂载点）：

```bash
cd "/Volumes/EOS_DIGITAL"
shasum -a 256 -c SHA256SUMS.txt
```

所有文件必须显示 OK；任何不匹配都不要继续。

### 4.4 写入卡启动标记 `EOS_DEVELOP` + `BOOTDISK`

先确认卡文件系统：大于 32GB 的卡通常为 exFAT；32GB 及以下通常为 FAT32。

**Windows（推荐；必须“以管理员身份”运行命令提示符/PowerShell）**

- exFAT：

```powershell
cd "<TOOLS>\tools\windows"
python .\write_exfat_boot_flags.py H C:\ml_backup
```

- FAT32：

```powershell
cd "<TOOLS>\tools\windows"
python .\write_boot_flags.py H C:\ml_backup
```

把 `H` 换成 SD 卡盘符。脚本会拒绝在找不到 `autoexec.bin` 的卷上写入；若提示缺少 `AUTOEXEC.BIN`，回到 4.2 重新解压。脚本需要 Python 3（仅写卡需要）。

**macOS（实验性，未在 Mac + R8 真机验证）**

```bash
cd "<TOOLS>"
diskutil list
# 示例：disk4 是 SD 卡，数据分区是 disk4s1
diskutil unmountDisk /dev/disk4
python3 tools/macos/edit_card_flags_mac.py --self-test
sudo python3 tools/macos/edit_card_flags_mac.py /dev/rdisk4s1 --backup-dir ./card_backup
diskutil eject /dev/disk4
```

只接受 `/dev/diskNsX` 分区切片；备份目录必须在 Mac 本机，不要指向 SD 卡。若回读不一致或报错，停止使用该卡并按输出恢复，不要继续。

**Linux（仅写卡标记）**

```bash
# 先卸载 SD 卡第一分区；把 /dev/sdX1 换成实际分区
sudo python3 tools/linux/edit_card_flags.py --eos-develop --bootdisk /dev/sdX1
sync
```

写错设备会破坏硬盘数据。Linux 没有本项目的已验证 USB 解锁流程；解锁仍需 Windows 或实验性 macOS 脚本。

### 4.5 写后检查与弹出

1. 再次检查卡根目录 `AUTOEXEC.BIN`、`BEEP71.WAV`、`BEEP72.WAV`、`ML/` 是否仍存在（写标记脚本可能锁卷/卸载）。
2. 若丢失，重新解压卡侧运行包并再次写入标记。
3. 安全弹出 SD 卡：Windows“安全删除硬件”；macOS `diskutil eject /dev/diskN`；Linux `sync` 后再弹出。

## 5. 首次启动与验证

1. 请用户确认相机处于关机状态，插入魔灯 SD 卡，再开机。
2. 请用户按相机背面 **垃圾桶（删除）键** 打开魔灯菜单；应能看到中文魔灯菜单。
3. 请用户关机、取出卡并连到读卡器，检查以下文件/目录存在：
   - `ML/SETTINGS/magic.cfg`
   - `ML/LOGS/`
   - `ML/LOGS/MODULES.LOG`（其中应列出已加载模块）
   - 确认 `ML/MODULES/LOADING.LCK` **不存在**（本修订版已彻底移除该锁文件机制，正常或异常关机都不会生成）
4. 可让用户进入魔灯菜单检查 `Open Gate` 的帧率选项：应为 **24p / 25p / 30p / 50p**，**没有 60p**。
5. 若开机卡住/黑屏：关机、拔卡后再开机应恢复原厂；然后回到第 4 步检查文件与启动标记，不要反复盲目插卡。

## 6. 更新、回滚与清理

- 更新：先备份卡上 `ML/SETTINGS/`，用新版 zip 的 `AUTOEXEC.BIN` 与 `ML/` 覆盖，保留用户自己的 `ML/SETTINGS/*.cfg`；同时更新 `ML/R8_160.sym` 与 `ML/MODULES/R8_160.sym`，并删除旧版可能残留的 `ML/MODULES/LOADING.LCK`。
- 回滚：关机取出魔灯卡，再开机即可正常使用相机。
- 不要直接删除带 `BOOTDISK` 标记卡上的 `AUTOEXEC.BIN`：已开 Bootflag 的相机会可能停在开机阶段。要清除卡标记，可在相机内格式化该卡（会清除卡上 `EOS_DEVELOP`/`BOOTDISK` 标记，但不会清除机身内部 Bootflag），或用写卡工具还原备份。
- 相机内格式化后，若还要用魔灯卡，必须重新解压发行包并重新写卡标记。
- 安装完成后可删除临时目录中的下载包与 `<TOOLS>`，但不要删除用户的卡备份、日志或素材。

## 7. 最终报告（给用户）

安装结束时，向用户简要报告：

- 相机型号与固件确认结果（EOS R8 / 1.6.0）。
- 机主确认情况（是否在执行前已明确阅读风险并同意）。
- BootDisk 解锁结果（是否出现成功标记）。
- SD 卡盘符/设备、文件系统、84 个文件校验结果。
- 卡启动标记写入结果；是否安全弹出。
- 首次启动结果（魔灯菜单是否打开；Open Gate 帧率选项是否存在 24/25/30/50p 且无 60p）。
- 任何警告或未验证项（尤其是 macOS 脚本仅为实验性、`heatbyp` 会隐藏真实过热保护、Open Gate 已知 AF/横纹限制）。
