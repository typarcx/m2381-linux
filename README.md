# linux-meizu-m2381

Linux kernel source tree for **Meizu 20 (m2381)** — Qualcomm SM8550 (kalama).

本项目是面向 **魅族 20（m2381）** 的独立主线内核源码仓库。基于 Linux 7.3.0-rc6
基线，包含该机型的设备树、面板/相机/音频/闪光灯等驱动移植与内核修复。

| 项目 | 值 |
|---|---|
| 设备 | Meizu 20 (`m2381`) |
| SoC | Qualcomm SM8550 / kalama |
| 内核版本 | `7.3.0` (`v7.3.0_rc6-r184-4-g143ba7858f82`) |
| 设备树 | `arch/arm64/boot/dts/qcom/sm8550-meizu-m2381.dts` |
| 默认配置 | `.config`（本地持有，未入库） |
| 构建 | `ARCH=arm64 LLVM=1` (LLVM/clang + Kbuild) |
| 许可证 | GPL-2.0（按各文件 SPDX 标头） |

---

## 内核改动范围

树内相对主线基线的设备相关代码主要集中在：

- **设备树**：`arch/arm64/boot/dts/qcom/sm8550-meizu-m2381.dts`（板型 ID、内存、
  显示、UFS、 regulator、相机、音频、触控等节点）
- **显示**：`drm/panel` 下的 `boe-b5011a05` 面板驱动（60/90/120/144 Hz、
  DSI HS 1094 Mbps/lane、背光与冷启动修复）
- **相机 / CAMSS**：CSID/CSIPHY C-PHY 支持，S5KGN5、S5KGD2、S5K3P9SX 传感器驱动
- **音频**：lpass VA/TX macro PDM DMIC 麦克风采集相关修复
- **闪光灯 / LED**：Silergy SY7808 驱动（三路 sink、torch 曲线、`ramp_ms` sysfs 接口）
- **电源与其他**：`qcom_battmgr`、RPMH TCS 超时回收、充电计数、IPA IMEM 映射等修复

成熟度因模块而异，部分相机与音频功能仍在 bring-up 中。

---

## 构建

需要 LLVM/clang、GNU make、dtc（支持 `-@`）以及目标架构的工具链。

```bash
# 使用已有配置（或 make ARCH=arm64 LLVM=1 defconfig 后自行配置）
make ARCH=arm64 LLVM=1 DTC_FLAGS=-@ olddefconfig

# 编译内核镜像、设备树与模块
make -j"$(nproc)" ARCH=arm64 LLVM=1 DTC_FLAGS=-@ \
    Image qcom/sm8550-meizu-m2381.dtb modules

# 导出模块（供 rootfs 打包或安装）
make ARCH=arm64 LLVM=1 INSTALL_MOD_PATH=/path/to/rootfs modules_install
```

主要产物：

| 产物 | 路径 |
|---|---|
| 内核镜像 | `arch/arm64/boot/Image` |
| 设备树 | `arch/arm64/boot/dts/qcom/sm8550-meizu-m2381.dtb` |
| 内核模块 | `INSTALL_MOD_PATH` 指定的 `lib/modules/<release>/` |

### 关于 `DTC_FLAGS=-@`

构建 DTB 时必须加 `-@`，使编译产物携带 `/__symbols__` 符号表（含
`spmi_bus = "/soc@0/spmi@c400000";`）。设备启动链中的原厂 bootloader 会对
DTB 应用 DT overlay，要求基础 DTB 提供该符号表以解析 overlay 的 `/__fixups__`；
若不生成 `/__symbols__`，会在启动时报 `Bad main_symbols` 并退回 fastboot。

主线 `sm8550.dtsi` 已定义所需标签，因此不需要额外注入占位符号或假节点。

---

## 仓库内容

```text
arch/arm64/boot/dts/qcom/sm8550-meizu-m2381.dts   # 设备主 DTS
drivers/                                        # 主线驱动及设备专属驱动/修复
README                                          # Linux 内核官方说明
Documentation/                                  # 上游内核文档
```

本仓库仅包含内核源码树。可启动的刷机镜像（boot / vendor_boot / dtbo / vbmeta 等）
及其 AVB 签名由独立构建工作区生成，不在本仓库内。

---

## 来源与历史

- 独立自 `RiverKawa271828/linux-mobile-ports` 的 `meizu20` 分支
  (`v7.3.0_rc6-r184-4-g143ba7858f82`)，以干净单根提交导入，不携带上游历史。
- 内核基线来自 Linux 官方主线，并包含针对本机型的设备树与驱动移植。

## 许可证

遵循 Linux 内核各文件 SPDX 标头所示的 GPL 许可（主要为 GPL-2.0）。

## 免责声明

本仓库用于个人设备移植与研究，与设备制造商无关，不提供任何明示或默示担保。
使用自编译内核可能造成设备无法启动或数据丢失，请自行备份并承担风险。
