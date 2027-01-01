# EOS R8 1.6.0 魔灯 v0.1.0 对应源码

本目录是 `magiclantern-r8-1.6.0-v0.1.0.zip` 中核心 `AUTOEXEC.BIN` 与全部随包模块的完整对应源码，按 **GNU GPL v2** 提供（完整条款见仓库根目录 `LICENSE`）。

## 代码来源与致谢

本移植以 **DangLamTung** 的 EOS R8 1.5.0 移植项目为基线适配到 R8 1.6.0：

- 项目：<https://github.com/DangLamTung/magic-lantern-r8_build150>
- 作者：DangLamTung
- 许可：GPL-2.0

包含其代码的 v0.1.0 模块：`fspost`、`mlv_lite`、`ogate`、`audiose`、`ogqpmax`、`lvlut`、`xpan_mmu`；`filmlut` 与 `d10_709` 使用了其 `cube_conv.h` 中的机内 `.cube` 转换代码。核心代码与符号表（如 `r8_batt_check`、`r8_flavor1_hdr`、`prop_request_change_unfiltered` 等）也来自该 1.5.0 移植树并适配到 1.6.0。完整第三方说明见仓库根目录 `THIRD_PARTY_NOTICES.md`。

## v0.1.0 实际编译目录对应关系

发布包使用逐模块编译产物；其中三个模块的目录名与最终 `.mo` 文件名不同：

| 发布包模块 | 源码目录 | 说明 |
| --- | --- | --- |
| 核心 `AUTOEXEC.BIN` | `platform/R8.160/`、`src/`、`include/` | `platform/R8.160/build/autoexec.bin` |
| `ogate.mo` | `modules/ogate_11_pal_20261230/` | 1.6.0 使用的 Open Gate 版本；`modules/ogate/` 为早期 1.5.0 移植目录，保留作参考 |
| `lvlut.mo` | `modules/lvlut_b1/` | v0.1.0 随包版本；`modules/lvlut/` 为另一实验分支，保留作参考 |
| `mlv_lite.mo` | `modules/raw_video/mlv_lite/` | RAW/CRM 模块 |

其余随包模块均在 `modules/<同名模块>/`：`audiose`、`d10_709`、`filmlut`、`fspost`、`gyrolite`、`hdmidual`、`heatbyp`、`histkeep`、`lowbr4k`、`ogqpmax`、`recbeep`、`temphud`、`xpan_mmu`、`zzsort`。

其余目录（如 `tcc/`、`tools/`、`data/`、`zh_assets/`、`build_tools/`、`build_shim/`）为 Magic Lantern 构建系统、工具链辅助、运行时资源源文件及中文资源源文件。已移除编译产物（`build/`、`.o`、`.mo`、`.sym` 等）、历史备份文件与个人/临时文件。

## 构建环境

- ARM GNU Toolchain **13.3.rel1**（`arm-none-eabi-gcc` 等）
- GNU make、Python 3、宿主机 `gcc`（用于编译 `build_tools/xor_chk.c`）
- 在 macOS 上构建时，仓库的 `build_shim/` 提供兼容 `stat -c` 的包装脚本；Linux 可直接使用系统 `stat`。

以下命令使用源码目录作为当前目录：

```bash
export ARM_BINPATH=/path/to/arm-none-eabi-13.3/bin
export PATH="$PWD/build_shim:$PATH"   # 仅 macOS/BSD 需要；Linux 可省略

# 核心
make -C platform/R8.160 build/autoexec.bin
# 产物：platform/R8.160/build/autoexec.bin 与 build/R8_160.sym

# v0.1.0 随包模块（目录名对应 `lvlut`、`ogate`、`mlv_lite` 的实际源码见上表）
for m in audiose d10_709 filmlut fspost gyrolite hdmidual heatbyp histkeep lowbr4k \
         lvlut_b1 ogate_11_pal_20261230 ogqpmax recbeep temphud xpan_mmu zzsort; do
  make -C modules/$m
done
make -C modules/raw_video/mlv_lite
```

产物分别位于各模块的 `build/<模块名>.mo`。若使用不同日期重新编译核心，构建系统会把日期写入版本字符串，因此 `AUTOEXEC.BIN` 的哈希可能与 v0.1.0 发布包不同；模块源码与发布包 `.mo` 的对应关系不变。

注意：整树直接 `make` 可能被未使用的实验模块阻断，请按上面的逐模块方式编译。
