# Bootflag / BootDisk 解锁细节（完整版）

本文记录两类相机内部 Bootflag 的开启方式，以及 SD 卡启动标记的写入细节，供复现、排障和核对使用。

> **适用范围**：第 1、2、3 节适用于 **Canon EOS R8 + 固件 1.6.0**。第 4 节是 **EOS R6 Mark II（R62）1.6.0** 的公开研究与脚本结构对照，**不是 R8 的操作步骤，R62 的脚本和地址绝对不能用于 R8**。

## 1. 先分清三个东西

| 项目 | 作用 | R8 1.6.0 如何开启 |
| --- | --- | --- |
| 机身内部 Bootflag / BootDisk | 允许相机从带标记的 SD 卡加载 `AUTOEXEC.BIN`；写入机身 NVRAM，断电后仍保留 | Windows 工具 `bootflag16.exe`（实机验证）；macOS 实验脚本 `bootflag_r8_mac.py`，同为 USB PTP 调用 `0x9052 EnableBootDisk` |
| SD 卡启动标记 `EOS_DEVELOP` + `BOOTDISK` | 告诉相机 bootloader“这张卡允许引导” | `write_exfat_boot_flags.py` / `write_boot_flags.py` / `edit_card_flags.py` / macOS 实验脚本 `edit_card_flags_mac.py` |
| `AUTOEXEC.BIN` + `ML/` | 魔灯本体与资源；必须是 R8 1.6.0 对应版本 | 发行 zip 解压到卡根目录 |

三者缺一不可：

- 只开内部 Bootflag、卡上没有 `BOOTDISK` 标记：相机按普通卡启动，魔灯不会加载。
- 卡上有 `BOOTDISK` 标记、内部 Bootflag 没开：bootloader 不执行 `AUTOEXEC.BIN`。
- 内部 Bootflag 已开，但插入一张带 `BOOTDISK` 标记却没有 `AUTOEXEC.BIN` 的卡：可能停在开机阶段。

**内部 Bootflag 不等于固件解锁/解密密钥。** R8 1.6.0 的 USB PTP 解锁链只使用 PTP 操作码与三个匹配口令，不涉及固件包解密密钥，也不改写相机固件。

## 2. R8 1.6.0：USB PTP 完整解锁链

### 2.1 连接条件

- 相机：Canon EOS R8，固件 `1.6.0`（已验证版本字符串 `3-1.6.0`）。
- 相机**不插卡**，关机状态下用 USB 连接 Windows 电脑，再开机。
- USB PTP 设备标识：`VID_04A9&PID_330C`。
- 确认系统能枚举到该设备后再运行 `bootflag16.exe`；找不到设备、机型/PID 不符时立即停止。

### 2.2 操作顺序与返回码

| 步骤 | PTP 操作码 | 参数 | Data-Out 负载 | 长度 | 正常返回 |
| --- | --- | --- | --- | --- | --- |
| 1 | `0x905C` | 空 | `saitamatch` + `gunmafukaya` | 55 字节 | `0x2001` |
| 2 | `0x905C` | 空 | `saitamatch` + `482272` | 50 字节 | `0x2001` |
| 3 | `0x905C` | 空 | `saitamatch` + `1520901` | 51 字节 | `0x2001` |
| 检查 | `0x1001` GetDeviceInfo | 无 | 无 | — | 支持操作列表中出现 `0x9052` |
| 4 | `0x9052` | `[0, 0]` | `EnableBootDisk` | 19 字节 | `0x2001`，`Parameters[0]=0` |
| 收尾 | `0x9051` | 空 | 无 | — | `0x2001` |

关键行为：

- 前三包是**三条独立的 `0x905C` 命令**，不是拼在一个包里的；包与包之间没有分隔符或结束符。每个字符串末尾的 `0x00` 是字符串自带的 NUL 终止符。
- 第 1、2 包发完后 `0x9052` 仍不出现；发完第 3 包 `0x9052` 才出现（R8 1.6.0 实测：前两包后 `0x9052=False`，第三包后 `0x9052=True`）。
- `0x9052` 调用完成后 `0x9051` 收尾；收尾后再次检查为 `0x9052=False`、指令数 152、`0x905C=True`。
- 实测解锁后的只读校验值：`Peek32(0xE0100000)=0xEE0C4809`、`Peek32(0xE0100004)=0xF3BF0F10`（仅用于核对，不属于写操作）。

### 2.3 `saitamatch` 负载的字节结构

每包 Data-Out 负载按以下顺序拼接（全部小端）：

1. ASCII `"saitamatch"` + `0x00`（11 字节）。
2. `uint32` 参数个数 = `1`。
3. 字符串参数描述符：
   - `uint32` 类型 = `4`（字符串）
   - `uint64` 保留值 = `0`
   - `uint32` 字符串序号 = `1`
   - `uint32` 字符串长度（含结尾 `0x00`）
4. `uint32` 字符串个数 = `1`。
5. 字符串表：`uint32` 序号 = `1` + ASCII 口令 + `0x00`。

`EnableBootDisk` 是零参数事件，负载为：ASCII `"EnableBootDisk"` + `0x00`（15 字节）+ `uint32` 参数个数 = `0`（4 字节），合计 19 字节。

### 2.4 四包完整十六进制负载

第 1 包：`saitamatch` + `gunmafukaya`（55 字节）

```hex
73 61 69 74 61 6D 61 74 63 68 00 01 00 00 00 04 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 0C 00 00 00 01 00 00 00 01 00 00 00 67 75 6E 6D 61 66 75 6B 61 79 61 00
```

第 2 包：`saitamatch` + `482272`（50 字节）

```hex
73 61 69 74 61 6D 61 74 63 68 00 01 00 00 00 04 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 07 00 00 00 01 00 00 00 01 00 00 00 34 38 32 32 37 32 00
```

第 3 包：`saitamatch` + `1520901`（51 字节）

```hex
73 61 69 74 61 6D 61 74 63 68 00 01 00 00 00 04 00 00 00 00 00 00 00 00 00 00 00 01 00 00 00 08 00 00 00 01 00 00 00 01 00 00 00 31 35 32 30 39 30 31 00
```

第 4 包：`EnableBootDisk`（19 字节）

```hex
45 6E 61 62 6C 65 42 6F 6F 74 44 69 73 6B 00 00 00 00 00
```

### 2.5 参考实现

```python
import struct

def frame(name: str, *args):
    out = bytearray()
    out += (name + "\0").encode("ascii")
    out += struct.pack("<I", len(args))
    strings = []
    for a in args:
        if isinstance(a, str):
            text = (a + "\0").encode("ascii")
            strings.append(text)
            out += struct.pack("<I", 4)      # type = string
            out += struct.pack("<Q", 0)
            out += struct.pack("<I", len(strings))
            out += struct.pack("<I", len(text))
        else:
            out += struct.pack("<I", 2)      # type = integer
            out += struct.pack("<Q", int(a))
            out += struct.pack("<I", 0)
            out += struct.pack("<I", 0)
    if args:
        out += struct.pack("<I", len(strings))
        for i, text in enumerate(strings, 1):
            out += struct.pack("<I", i)
            out += text
    return bytes(out)

payloads = [
    frame("saitamatch", "gunmafukaya"),
    frame("saitamatch", "482272"),
    frame("saitamatch", "1520901"),
]
enable_payload = frame("EnableBootDisk")   # 19 bytes
```

Windows WPD/PTP 调用形态：

```csharp
dev.Execute(0x905C, new uint[0], frame("saitamatch", key), false);
// 检查 0x1001 GetDeviceInfo 的支持操作列表里是否出现 0x9052
dev.Execute(0x9052, new uint[] { 0, 0 }, frame("EnableBootDisk"), false);
dev.Execute(0x9051, new uint[0], null, false);
```

### 2.6 `bootflag16.exe` 的行为与异常处理

- `bootflag16.exe` 是 R8 1.6.0 实机验证过的 `test16.exe` 改名版本；`tools/source/` 内是它的 C# 源码（`Test16.cs` 为入口，`WpdPtp.cs`、`WpdInterop.cs`、`MtpTransfer.cs` 为 WPD/PTP 辅助类）。
- 它枚举 `VID_04A9&PID_330C`，依次发送上面的三包 `saitamatch`，确认 `0x9052` 出现后调用 `EnableBootDisk`，最后发 `0x9051`。
- 成功时打印 `RESULT: UNLOCK+EnableBootDisk WORKS on this firmware`。
- 之前旧版 `bootflag.exe` 在 1.6.0 上被拦，原因只是源码里有硬编码的 `fw.Contains("1.5.0")` 版本检查；放开版本限制后同一套三包参数在 1.5.0 和 1.6.0 上均可用，**1.6.0 并未修改这套 ROM/解锁链**。
- 出现以下任一情况必须停止，不要继续写卡：找不到设备、PID 不符、前三包任一返回不是 `0x2001`、第三包后仍看不到 `0x9052`、`0x9052 EnableBootDisk` 返回不是 `0x2001` 或 `Parameters[0]` 非 0。

### 2.7 持久化、回滚与注意点

- 内部 Bootflag 写到机身 NVRAM，开启后在普通卡上开机仍保持原厂行为；断开 USB 或重启不会自动关闭。
- 发行包只提供已验证的开启步骤，没有验证过 R8 的 `DisableBootDisk` 调用，**不要自行猜测操作码或在 R8 上照搬 R62 的地址**。
- 不要在一张开机后会插入相机的 SD 卡上留下 `BOOTDISK` 标记却没有 `AUTOEXEC.BIN`；要取消卡的启动标记，可在相机内格式化该卡（会清除卡上的 `EOS_DEVELOP`/`BOOTDISK` 标记，但不会清除机身内部 Bootflag），或用写卡工具还原/清除标记。
- 相机内格式化后如果还要用魔灯卡，需要重新解压发行包并重新写卡标记。

### 2.8 macOS 实验脚本（未在 Mac 真机验证）

`tools/macos/bootflag_r8_mac.py` 使用 Python + pyusb + libusb 直接与相机通信，发送与 `bootflag16.exe` 完全相同的三包 `saitamatch`、`0x9052 EnableBootDisk` 和 `0x9051` 收尾，流程同样检查 `0x2001` 和 `0x9052` 是否出现。

- 依赖：`python3 -m pip install pyusb libusb-package`（或 `brew install libusb`）；建议用独立 venv。
- 运行前先执行 `python3 tools/macos/bootflag_r8_mac.py --self-test`，确认三包长度分别为 55/50/51 字节、`EnableBootDisk` 为 19 字节，且十六进制与 2.4 节一致。
- macOS 的 `ptpcamerad` 会自动占用 PTP 接口；脚本会在 darwin 上尝试 `killall ptpcamerad` / `killall PTPCamera`，如果仍无法占用接口，需退出“照片”“图像捕捉”并手动执行 `killall ptpcamerad`。
- 成功输出：`RESULT: UNLOCK+EnableBootDisk WORKS on this firmware (macOS/Linux libusb PTP script)`；返回码与异常判断与 2.2 节相同。
- **重要：** macOS 路径仅做了离线自检（负载长度、十六进制、协议代码），尚未在 Mac 实机连接 R8 验证；如果报错、找不到设备或 `RESULT` 不匹配，停止操作，改用 Windows 电脑 / Parallels/VMware 虚拟机（USB 直通）运行 `bootflag16.exe`。

## 3. R8 1.6.0：SD 卡启动标记写入细节

| 标记 | FAT32 偏移 | exFAT 偏移 | 说明 |
| --- | --- | --- | --- |
| `EOS_DEVELOP` | `0x47` | `0x82` | 魔灯卡标志 |
| `BOOTDISK` | `0x5C` | `0x7A` | 启动盘标志 |

Windows（管理员命令提示符，`H` 换成 SD 卡盘符，`C:\ml_backup` 为引导扇区备份目录）：

```
python write_exfat_boot_flags.py H C:\ml_backup
python write_boot_flags.py H C:\ml_backup
```

- exFAT 卡用 `write_exfat_boot_flags.py`；脚本会锁卷并卸载，写完会回读校验，完成后再检查 `AUTOEXEC.BIN` 和 `ML/` 是否完整，若丢失则重新解压发行包。
- FAT32 卡（32GB 及以下）用 `write_boot_flags.py`。
- Linux 卸载分区后：`sudo python3 edit_card_flags.py --eos-develop --bootdisk /dev/sdX1`，随后 `sync`；写错设备会破坏硬盘数据。
- macOS 卸载整卡后：`diskutil unmountDisk /dev/diskN`，再用 `sudo python3 tools/macos/edit_card_flags_mac.py /dev/rdiskNsX --backup-dir ./card_backup` 写入（实验性，未在 Mac 实机验证）；脚本只接受分区切片、写前备份前 24 扇区并回读校验，exFAT 会同时写主/备引导区并重算校验和。
- exFAT 主/备引导区都要写入并重算校验和（校验和计算跳过字节 106、107、112）；任一步失败都按脚本提示停止，不要手工用十六进制编辑器改引导扇区。

## 4. R62（EOS R6 Mark II）1.6.0 的解锁方式（仅资料对照，不用于 R8）

> **R62 的地址、固件签名和脚本与 R8 完全不同。以下只说明公开项目中的机制，不得把 R62 的脚本、函数地址或签名套到 R8 上。**

### 4.1 公开项目实际提供到哪一步

R62 的公开仓库（`frankzhajitui/r6m2-magic-lantern`）README 只写了三步：把 `autoexec.bin` 和 `ML/` 复制到卡根目录、在卡上开启 `BOOTDISK`、插卡开机。它**没有在公开说明里提供机身内部 Bootflag 的开启步骤，也没有随公开卡包发布开启/关闭脚本**；其研究记录中生成的 R62 `bootflag-enable/extend.m`、`bootflag-disable/extend.m` 明确标注为“仅离线备查，勿上机”。

### 4.2 R62 的 Canon Basic 脚本机制（研究记录）

R62 使用 Canon Basic 脚本（`extend.m` + `script.req` 流程）调用机身 `EnableBootDisk()`，脚本结构如下：

1. 先在 `B:/BOOTFLAG.TXT` 写文件（若连该文件都没有，说明脚本根本没执行）。
2. 计算固件签名：从 `0xE0100000` 开始，对 65536 个 32 位字（`sigLen = 0x10000`）求和。
3. 只有签名匹配才调用 `EnableBootDisk()` 并在 `BOOTFLAG.TXT` 写入调用记录；不匹配只写入签名不匹配，不改变 Bootflag。
4. 关闭脚本只调用 `DisableBootDisk()`。

固件签名对照：

| 机型 / 固件 | 签名值 |
| --- | --- |
| EOS R6 1.9.0（参考项目 `extend.m` 的 `expectedSig`） | `0xE95FEB0E` |
| **EOS R6 Mark II 1.6.0（R62）** | **`0x829A29EC`** |

Canon Basic 通道限制：

- 只能用 **SDHC（32GB 及以下）、FAT32**；exFAT 不支持 `SCRIPT` 标记。
- 脚本放 **slot 2**；FAT32 卡在偏移 `0x1F0` 写 `SCRIPT` 标记；通过回放 + SET 触发。
- R62 的卡标记位置与 R8 相同：`EOS_DEVELOP` 在 FAT32 `0x47` / exFAT `0x82`，`BOOTDISK` 在 FAT32 `0x5C` / exFAT `0x7A`。
- R62 研究记录列出的 R62 专用函数地址：`EnableBootDisk` = `0xE0A4E8DF`、`DisableBootDisk` = `0xE0A4E8F1`。**这些是 R62 地址，不能用于 R8。**

### 4.3 R62 方式的风险与未验证项

- 开启内部 Bootflag 是对机身 NVRAM 的持久改动；开启后带入 `BOOTDISK` 但没有 `AUTOEXEC.BIN` 的卡可能开机挂死。
- R62 研究记录明确写着这些脚本“仅离线备查，勿上机”；没有证据表明 R62 公开卡包已经验证过一键开启流程。
- 本项目（R8）没有在 R8 上验证 R62 的 Canon Basic 脚本；R8 1.6.0 的可用路径是第 2 节的 Windows `bootflag16.exe` USB PTP 链，而不是 Canon Basic。

### 4.4 R8 与 R62 解锁方式对照

| 项目 | EOS R8 1.6.0（本项目） | EOS R6 Mark II 1.6.0（R62，参考） |
| --- | --- | --- |
| 内部 Bootflag 通道 | USB PTP（Windows `bootflag16.exe`） | Canon Basic 脚本（需 FAT32 SDHC ≤32GB、slot 2、`SCRIPT` 标记） |
| 前置校验 | 发三包 `saitamatch`，检查 `0x9052` 出现 | 对 `0xE0100000` 起 65536 个 u32 求和，必须等于 `0x829A29EC` |
| 开启调用 | `0x9052` + 参数 `[0,0]` + `EnableBootDisk` 负载 | 脚本 `EnableBootDisk()` |
| 关闭调用 | 未在 R8 验证，发布包不提供 | 脚本 `DisableBootDisk()` |
| 是否随本项目发布工具 | 是（`tools/windows/bootflag16.exe` 及源码） | 否；仅本文对照，不提供可执行脚本 |

## 5. 最小核对清单

- [ ] 机型是 EOS R8，固件是 1.6.0；不是 R8 1.5.0，也不是 R62。
- [ ] USB PTP 设备为 `VID_04A9&PID_330C`，相机未插卡。
- [ ] `bootflag16.exe` 输出 `RESULT: UNLOCK+EnableBootDisk WORKS on this firmware`。
- [ ] 卡根目录有 `AUTOEXEC.BIN`、`BEEP71.WAV`、`BEEP72.WAV`、`ML/`，且带 `EOS_DEVELOP` + `BOOTDISK` 标记。
- [ ] 写卡标记后再次确认 `AUTOEXEC.BIN` 和 `ML/` 没被脚本卸载/锁定过程弄丢。
- [ ] 不把 R62 的 `extend.m`、R62 地址或 R62 固件签名用于 R8。
