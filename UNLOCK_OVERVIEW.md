# 解锁说明与风险提示（概览）

本文只说明解锁的作用、风险与公开安装步骤的边界，**不包含原始解锁字节负载、内部操作码序列或私有校验细节**。

## 解锁做什么

- 通过 `R8-ML-Prep-Tools-v0.1.0.zip` 中已验证的 Windows 工具（`bootflag16.exe`）或实验性 macOS 脚本，让 EOS R8 1.6.0 机身允许从带启动标记的 SD 卡加载 `AUTOEXEC.BIN`。
- 这一步是**一次性机身内部设置**：会把 Bootflag / BootDisk 状态写入机身 NVRAM，断电后仍保留，不是临时改动。
- 它不修改相机固件；但它也不是普通的相机菜单设置。

## 必须先读的风险

- **关闭方法未在 R8 上验证。** 本项目没有在 EOS R8 上验证关闭或回滚机身内部 Bootflag 的方法；不要照搬 EOS R6 Mark II（R62）的关闭地址、脚本或固件签名。
- **可能需要维修。** 解锁或后续魔灯测试可能导致相机异常、无法正常启动、需要送修，或带来保修与数据损失风险。
- **仅限 EOS R8 + 固件 1.6.0。** 不要用于 R8 1.5.0、其他固件或其他佳能机型。
- **先备份素材。** 建议使用备用 SD 卡，并提前备份卡上的照片/视频与个人配置。
- **机主必须明确确认。** 如果由 AI 代为安装，AI 必须先把风险提示完整展示给机主，并等待机主明确回复同意后才能运行解锁工具；不能以“之前让我安装”代替确认。没有确认就停止。

## 安装流程（高层概览）

1. 确认相机是 **Canon EOS R8、固件 1.6.0**，并让机主阅读并确认 `INSTALL.md` / `AI_INSTALL.md` 顶部的风险。
2. 下载 `R8-ML-Prep-Tools-v0.1.0.zip` 并校验 SHA256（哈希见 `README.md` 与 `AI_INSTALL.md`）。
3. 按 `INSTALL.md` 第 1 步，用工具包的 Windows 工具（实机验证）或实验性 macOS 脚本开启机身 BootDisk/Bootflag；只有工具打印成功标记才继续。若失败立即停止，不要手工构造命令。
4. 按 `INSTALL.md` 第 2 步在相机内格式化备用 SD 卡，将 `magiclantern-r8-1.6.0-v0.1.0.zip` 解压到卡根目录，再用工具包脚本写入 `EOS_DEVELOP` + `BOOTDISK` 启动标记。
5. 安全弹出后插卡开机，按垃圾桶（删除）键打开魔灯菜单；核对 `ML/LOGS/MODULES.LOG` 等文件。

## 需要更多帮助

- 公开人工步骤见 [INSTALL.md](INSTALL.md)。
- AI 安装规则见 [AI_INSTALL.md](AI_INSTALL.md)。
- 工具源码与代码来源见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) 及工具包 `tools/source/`。
- 如果工具报错、找不到设备、没有打印成功标记，或需要人工协助，请通过项目 Issue 联系维护者；**不要在公开 Issue 上传 ROM dump、机身固件、序列号、照片/视频或卡镜像**。
