# linux-meizu-m2381

Linux kernel source tree for **Meizu 20 (m2381)** — Qualcomm SM8550 (kalama).

本项目是面向 **魅族 20（m2381）** 的独立主线内核源码仓库。基于 Linux 7.3.0-rc6
基线，包含该机型的设备树、面板/相机/音频/闪光灯/压感等驱动移植与内核修复。
蜂窝移动数据已在真机端到端打通（IPA IMEM 映射修复 + ModemManager qcom-soc）。

| 项目 | 值 |
|---|---|
| 设备 | Meizu 20 (`m2381`) |
| SoC | Qualcomm SM8550 / kalama |
| 内核版本 | `7.3.0`，基线 `v7.3.0_rc6-r184-4-g143ba7858f82` |
| 当前 HEAD | `2e763fc46`（启用 `CONFIG_SOFT_WATCHDOG=y`，配合 systemd 看门狗喂狗） |
| 真机已验证版本 | `7.3.0-g2e763fc465e7`（s2idle 短睡+长睡/RTC 闹钟唤醒 / 电源键策略 / Goodix 灭屏手势 / A/B 槽成功标记 / 软件看门狗；此前 `7.3.0-g492a246e9c48` 同样全项通过） |
| 设备树 | `arch/arm64/boot/dts/qcom/sm8550-meizu-m2381.dts` |
| 默认配置 | `arch/arm64/configs/m2381_defconfig`（入库，构建时据此生成 `.config`） |
| 构建 | `ARCH=arm64 LLVM=1` (LLVM/clang + Kbuild) |
| 许可证 | GPL-2.0（按各文件 SPDX 标头） |

---

## 内核改动范围

树内相对主线基线的设备相关代码主要集中在：

- **设备树**：`arch/arm64/boot/dts/qcom/sm8550-meizu-m2381.dts`（板型 ID、内存、
  显示、UFS、 regulator、相机、音频、触控等节点）
- **显示**：`drm/panel` 下的 `boe-b5011a05` 面板驱动（60/90/120/144 Hz、
  DSI HS 1094 Mbps/lane、背光与冷启动修复）
- **相机 / CAMSS**：CSID/CSIPHY C-PHY 支持，S5KGN5、S5KGD2、S5K3P9SX、S5K5E9YX 四路
  传感器驱动。真机验证：四路 RAW 采集全部 `CAPTURE_OK`（满幅数据、dmesg 无相机错误），
  s5kgd2sp03 出清晰室内场景；曝光 `0x0202` 直接写有效（RAW 均值 45→148），
  S5KGD2 数字增益走 vendor 四寄存器（`0x020e/0x0210/0x0212/0x0214`），
  增益码 1024/2048/4096/16384 对应 RAW 均值 45.8/53.7/69.3/147.1（单调）。
- **压感**：`meizu-cs-m68` 以 32 字节突发块读取代单字节读（offset 22 的 LE s16 为压力值），
  按键状态由压力阈值（60）驱动而非 IRQ GPIO 电平；真机验证完整按下/抬起周期
- **音频**：lpass VA/TX macro PDM DMIC 麦克风采集拓扑修复（VA codec 接 TX_CODEC_DMA_TX_3），
  真机 `verify_audio.sh` 全通过：播放 576000 B/2.78 s rc=0，录音 98304 帧 rc=0，
  双路 DMIC 独立、无削波；开机由 `audiod.service` 的 `ExecStartPre=/usr/local/bin/setup_audio.sh` 自动生效
- **蓝牙**：`hci_uart` + `btqca` 驱动 wcn7850（QCA Hamilton 2.0），加载
  `qca/hmtbtfw20.tlv` + `qca/hmtnv20.bin` 固件；真机验证扫描、配对、连接、
  profile 协商全通过：Xiaomi Buds 4 Pro（`2C:4D:79:68:6E:ED`）配对成功、
  `Connected: yes`、`ServicesResolved: yes`，A2DP Sink / HFP / AVRCP / HID
  全部识别，ACL 数据正常收发、内核无链路错误
- **闪光灯 / LED**：Silergy SY7808 驱动（三路 sink、torch 曲线、`ramp_ms` sysfs 接口）
- **蜂窝数据**：IPA IMEM 在 `0x146a8000` 的 IOMMU 映射修复（`45b509e5b`），
  消除 `arm-smmu` context fault 与 FATAL IPA IRQ crash；配合用户态 ModemManager
  qcom-soc 插件完成拨号、QMAPv5 bearer 与开机自动联网
- **传感器 / SSC**：加速度计、陀螺仪、磁力计、罗盘、光线、接近六类传感器经高通
  Sensor Core（SSC）从 DSP 侧读取，用户态 `libssc`（0.4.4）+ `hexagonrpcd.service`
  （sensors PD FastRPC 反向隧道），不经内核 IIO/input 节点；真机 `ssccli`/`gyrocli`
  全通过：加速度 Z≈9.77 m/s²（重力方向正确）、陀螺仪三轴角速度、磁力计地磁
  ≈51/-27/54 μT、罗盘 241.9°、光线 3.99 Lux、接近 FAR，数据连续稳定
- **触控 / 灭屏手势**：`goodix_berlin`（GT9916，i2c `10-005d`，input5）注册为 wakeup source；
  suspend 下发 gesture mode（`0xA6`，mask `0xFF7F`），事件 `status & BIT(5)` 解析手势码，
  真机实测 `0xCC`（DOUBLE-TAP）触摸唤醒 s2idle；`goodix_cfg_group.bin` 的
  `config_id=0x65409ced` 与芯片 `IC_INFO` 读值一致，配置已内置在芯片内，无需线上下发
- **电源管理 / suspend**：提交 `165ac2f68`（defconfig 打开 `CONFIG_PM_DEBUG` /
  `CONFIG_PM_TEST_SUSPEND` / `CONFIG_DPM_WATCHDOG`）；该平台默认 `mem_sleep=deep`
  会挂死/立即返回，实测改用 `s2idle`（`[s2idle] deep`）后 suspend/resume 正常；
  配合 `m2381-powerkey-policy` 短按熄屏进 s2idle、唤醒恢复背光（4095），长按关机，
  真机 `suspend_stats success=5 fail=0`；随后提交 `492a246e9` 移除上述三项调试配置
  （恢复标准 defconfig，`pm_test` / `pm_debug_messages` 节点消失）。长睡/RTC 闹钟唤醒
  异常已定位并修复（设备侧策略，无需改内核）：s2idle 下 CPU 进入 `cpuidle/state1`
  （PSCI power-collapse / cluster 下电）后，SPMI/PMIC 域的唤醒事件（RTC 闹钟、pwrkey）
  无法送达 GIC，唤醒失败约 40–60 s 后被硬复位；对策是策略在进入 s2idle 前把全部
  CPU 的 `cpuidle/state1` 及更深状态临时写 `disable=1`（suspend 期间保持 WFI），
  resume 后恢复为原值。对照实测：默认 state1 时 15 s RTC 闹钟失败并约 60 s 硬复位；
  禁用后 15 s / 50 s / 92 s RTC 闹钟均正常 `PM: suspend exit`，`suspend_stats success=2
  fail=0`、uptime 连续无复位，唤醒后 state1 `disable=0`、背光 4095。排查中已排除
  Gunyah vWdog（Gunyah SMCCC 查询 `vWdog-CTL=0`，未 armed；pstore 里 `gh-watchdog`
  咬死日志来自原厂 5.15 内核残留）与 `/dev/watchdog`。A/B 槽位：已部署 `qbootctl`
  （`/usr/local/bin/qbootctl`）+ `slot-mark.service`（开机 `qbootctl -m a` 标记
  slot a 成功，GPT 头尾备份在设备 `gptbak/`），重复复位不会再因重试耗尽落入 fastboot
- **电源与其他**：`qcom_battmgr`、RPMH TCS 超时回收、充电计数等修复

成熟度：蜂窝数据、压感、相机完整成像链（RAW → 开源软件 ISP → JPEG，见下文）、音频播放与双路录音、
显示与触控、蓝牙（配对/连接/profile 协商）、传感器组（SSC 六类）、NFC 读卡、PD 快充、
USB OTG Host（键盘枚举与按键事件）、Goodix 灭屏双击唤醒、GNSS 真实卫星定位、软件看门狗喂狗
均已在真机验证可用；suspend/s2idle 短时唤醒（电源键/触摸）与长时待机（RTC 闹钟 15 s / 50 s / 92 s 正常唤醒、无复位）均已验证。
另外蓝牙 A2DP 实际出声需用户态音频栈（PipeWire/PulseAudio，rootfs 未预装），内核侧链路层已验证。
树内仅保留驱动/设备树代码，不含测试脚本、诊断脚本与调试转储代码（相关材料已归档到工作区外）。

---

## 构建

需要 LLVM/clang、GNU make、dtc（支持 `-@`）以及目标架构的工具链。
配置以入库的 `arch/arm64/configs/m2381_defconfig` 为准，先生成 `.config`
（`.config` 被 `.gitignore` 忽略，不入库）：

```bash
# 从入库 defconfig 生成 .config（可复现，不依赖本地残留配置）
make ARCH=arm64 LLVM=1 m2381_defconfig
make ARCH=arm64 LLVM=1 DTC_FLAGS=-@ olddefconfig

# 编译内核镜像、设备树与模块
make -j"$(nproc)" ARCH=arm64 LLVM=1 DTC_FLAGS=-@ \
    Image qcom/sm8550-meizu-m2381.dtb modules

# 导出模块（供 rootfs 打包或安装）
make ARCH=arm64 LLVM=1 INSTALL_MOD_PATH=/path/to/rootfs modules_install
```

构建仓库的 `build.sh` 会在每次构建时自动从该 defconfig 重新生成 `.config`，
再叠加 gadget/相机等必需选项并校验，因此换机器 clone 后无需自备 `.config`。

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

本仓库为完整内核源码树，设备相关代码集中在以下路径：

| 路径 | 说明 |
|---|---|
| `arch/arm64/boot/dts/qcom/sm8550-meizu-m2381.dts` | 设备主 DTS（板型 ID、内存、显示、相机、音频、触控等节点） |
| `drivers/gpu/drm/panel/panel-boe-b5011a05.c` | BOE 面板驱动（60/90/120/144 Hz） |
| `drivers/media/i2c/s5kgd2sp03.c` | S5KGD2 传感器驱动（数字增益 vendor 四寄存器修复） |
| `drivers/media/i2c/s5kgn5sp.c` | S5KGN5 传感器驱动 |
| `drivers/media/i2c/s5k3p9sx.c` | S5K3P9SX 传感器驱动 |
| `drivers/media/i2c/s5k5e9yx04.c` | S5K5E9YX 传感器驱动 |
| `drivers/input/misc/meizu-cs-m68.c` | 压感驱动（32 字节突发块读重写） |
| `Documentation/` | 上游内核文档 |
| `README` | Linux 内核官方说明 |
| `arch/arm64/configs/m2381_defconfig` | 默认配置（入库；`.config` 由它生成，不入库） |

其余为上游主线源码。可启动的刷机镜像（boot / vendor_boot / dtbo / vbmeta 等）
及其 AVB 签名由独立构建工作区生成，不在本仓库内。

---

## 验证状态

| 提交 | 内容 | 状态 |
|---|---|---|
| `45b509e5b` | IPA IMEM 映射修复（`&ipa { sram = <&ipa_imem>; }`） | 真机验证：蜂窝数据端到端可用，ping 0% 丢包、`curl` HTTP 200、crash=0 |
| `5d8d7812f` | 压感块读重写 + S5KGD2 数字增益 | 模块级真机验证：压感完整按下/抬起周期；增益码对应 RAW 亮度单调上升；编译通过（`make modules`） |
| 更早提交（已在 `45b509e5b` 之前） | 四路相机 RAW 采集、音频 VA DMIC 拓扑 | 真机验证：四路 `CAPTURE_OK`、s5kgd2sp03 清晰出图；`verify_audio.sh` 全通过（播放/双路录音） |
| `2e763fc46` | defconfig 启用 `CONFIG_SOFT_WATCHDOG=y` | 真机 2026-12-23：`7.3.0-g2e763fc465e7`，`/dev/watchdog0` 存在，systemd `Using hardware watchdog /dev/watchdog0: 'Software Watchdog'`、30 s 超时周期喂狗，运行 >3 min 无复位；RTC 20 s s2idle 唤醒 `success=1 fail=0`、uptime 连续 |
| `492a246e9` | defconfig 移除 `PM_DEBUG` / `PM_TEST_SUSPEND` / `DPM_WATCHDOG`（恢复标准配置） | 真机 2026-12-22：`7.3.0-g492a246e9c48`，`pm_test` / `pm_debug_messages` 节点不存在，`CONFIG_PM_DEBUG is not set`、`CONFIG_PM=y`；短时 s2idle 与普通重启正常；长睡/RTC 唤醒异常随后由设备侧策略修复（见下） |
| 设备侧（无内核提交） | `m2381-powerkey-policy` 进入 s2idle 前禁用全部 CPU `cpuidle/state1+`、resume 后恢复；`qbootctl` + `slot-mark.service` 开机标记 slot a 成功 | 真机 2026-12-22：`7.3.0-g492a246e9c48`，RTC 闹钟 50 s / 92 s 均 `PM: suspend exit`，`suspend_stats/success=2`、`fail=0`，uptime 连续无复位，唤醒后 state1 `disable=0`、背光 4095；`slot-mark.service` active |
| `165ac2f68` | defconfig 打开 `PM_DEBUG` / `PM_TEST_SUSPEND` / `DPM_WATCHDOG`；suspend 改用 `s2idle` + 电源键策略 | 真机验证 2026-12-22：`7.3.0-g165ac2f6802e`，`mem_sleep=[s2idle] deep`，`suspend_stats/success=5`、`fail=0`；短按熄屏→s2idle→唤醒背光 4095；手势命令 `0xA6` 下发、双击 `0xCC` 唤醒并 `PM: suspend exit` |
| 现网 wcn7850 蓝牙栈（内核 `hci_uart`/`btqca` + 固件，无专属 commit） | 蓝牙扫描/配对/连接 | 真机验证 2026-12-22：Xiaomi Buds 4 Pro 配对 + 连接 + `ServicesResolved: yes`，A2DP/HFP/AVRCP/HID profile 全识别，ACL 数据正常、内核无链路错误 |
| 现网 SSC 传感器栈（用户态 `libssc` + `hexagonrpcd.service`，无专属 commit） | 传感器组（加速度/陀螺/磁力/罗盘/光线/接近） | 真机验证 2026-12-22：`ssccli`/`gyrocli` 六类全部输出连续数据，数值量级正确（重力 9.77 m/s²、地磁约 60 μT）；经 SSC/DSP 读取，内核无 IIO 节点属正常 |

设备当前运行 `7.3.0-g2e763fc465e7`（HEAD `2e763fc46`），`boot` 已刷入、模块包已
`pacman -U` 同步；构建仓库 `meizu-m2381-build` 的 `kernel.lock` 已指向
`2e763fc465e7204b91e775879b1e043eef43fde7`，`dist/` 镜像与 `SHA256SUMS.txt` 由同一次构建产生。
原限制“长时 s2idle（>约 1 分钟）或 RTC 闹钟唤醒会硬复位、多次复位落入 fastboot”已解决：
长睡根因是 s2idle 下 `cpuidle/state1` power-collapse 丢弃 SPMI/PMIC 唤醒路由，设备侧
策略在 suspend 期间临时禁用深层 cpuidle 状态后，RTC 闹钟 50 s / 92 s 均正常唤醒且无复位；
A/B 槽由开机 `qbootctl -m a` 服务标记成功。以上策略/服务属设备运行环境，未纳入本仓库
或构建仓库版本化。旧版本（`45b509e5b`、`12bae2bfd`、`165ac2f68`）仅作回滚参考。

蜂窝数据依赖用户态 ModemManager（含 SIM identifier reprobe 补丁）与
`/usr/local/bin/modem-bringup`、`/usr/local/bin/modem-data` 自动拨号，
这些属于设备上的 rootfs/运行环境，当前未在内核仓库或构建仓库中版本化，需单独部署。

无 SIM / 热插卡方案（设备侧，2026-12-22 定稿）：
- `modem-bringup`：remoteproc 状态节点缺失/不可写、modem 60 s 未进入 online、或在位 SIM
  provisioning 60 s 未 ready → `exit 1`（真实故障）；双槽均无 `Card state: 'present'`
  （空卡槽/无 ATR）→ `exit 0` 并记录 `no usable USIM ... skipping provisioning`。按在位槽位
  分别激活主/副 provisioning 会话，同时支持单卡（仅槽 1 或仅槽 2）和双卡；全部 qmicli 调用
  带 `timeout 15` 与总时长上限，失败时输出卡状态便于排查；成功写 `/run/modem-provisioned` 标记。
- `modem-data`：仅当 ModemManager 报 `state=failed` 且 `failed reason=sim-missing`（无可用 SIM）
  时 `exit 0` 跳过拨号；无 modem 对象、其他异常状态、bearer/地址获取失败 → `exit 1`。
  `mmcli` 输出带 ANSI 颜色，解析前先剥离颜色码。
- `sim-watch.service`（事件驱动）：监听 `path_namespace=/org/freedesktop/ModemManager1` 的
  D-Bus 信号（StateChanged / Sim / State 等属性变化），插卡且无 provisioning 标记时自动重跑
  `modem-bringup` + `modem-data`（60 s 冷却 + flock 防重入）；拔卡时清除 `/run/modem-provisioned`
  标记，换卡/重新插卡可自动重新 provisioning。触发恢复前会先查 `modem-bringup.service`
  的 `ActiveState`，若为 `activating`/`reloading`/`deactivating` 则跳过，避免打断正在进行的
  provisioning（手动 `systemctl restart modem-bringup` 时不会被二次重启 TERM 掉）。
- `sim-recover.timer` / `sim-recover.service`（兜底）：每 60 s 以 `--check` 调同一检查逻辑，
  `WakeSystem=false`，不会把设备从 s2idle 唤醒（RTC 20 s 唤醒复测 `success=4 fail=0` 验证）。
- 验证：无卡时 `modem-bringup` / `modem-data` / `gnss` / `sim-watch` / `sim-recover.timer` 均 active，
  `systemctl --failed` 为 0 个单元；用 PATH 桩验证了“插卡→自动恢复”“已有标记→跳过”“拔卡→清标记”，
  并用 dbus-send 注入 ModemManager 信号验证事件链路端到端触发。
- 真卡双槽热插拔实测：两张真 SIM 插入后全自动完成（17:07:20 `sim-watch` 触发 →
  17:07:29 `USIM provisioning ready: slot(s) 1 2` → 17:07:34 拨号成功 `qmapmux11.0`
  `10.3.248.1`，MCC 460/MNC 11 registered/attached/connected）；默认路由 metric 50 走蜂窝，
  ping `223.5.5.5` 3/3、0% 丢包，DNS 解析与 `generate_204` HTTP 204 正常；`systemctl --failed` 为 0。

### 用户态 systemd 单元整合（2026-12-22 深夜）

- `audio-setup.service` 并入 `audiod.service`：`audiod.service` 增加 `Wants=sound.target` 与
  `ExecStartPre=/usr/local/bin/setup_audio.sh`；开机日志依次出现
  `Audio defaults applied: stereo capture DMIC0+DMIC2, DEC0=80 DEC1=68` 与
  `audiod: ready as org.m2381.Audio1 at /org/m2381/Audio, vol=8192 (12%)`；
  原 `audio-setup.service` 已删除（备份于设备 `/root/tools/unit-backup/`）。
- `volkeyd.service` 删除：`inputd` 对 `gpio-keys`(VOL+) 与 `pmic_resin`(VOL-) 做 `EVIOCGRAB`
  独占抓取后，`volkeyd` 自 12-22 起再未收到按键（journal 中 `volkey: key` 计数为 0）；按键语义由
  `inputd` → `org.m2381.Input1` 信号（`VolumeUp`/`VolumeDown`/`ToggleMute`）→ `audiod`
  （`org.m2381.Audio1`，每步 ±3277 调 ALSA MM1/MM2 音量、长按 VOL- 切换静音）完整覆盖。
  实测：注入 `VolumeUp` 8192→11469、`ToggleMute`→0 且 `Muted=true`、再次切换恢复 8192 正常。
- `cpufreq-governor.service` 保留：实测禁用该服务、把全部 policy 写 `performance` 再重启，启动后
  governor 仍为 `performance`（Kconfig 默认未生效），证明该 oneshot 服务必要；重新 enable+start 后
  3 个 policy 全部回到 `schedutil`。
- 网络配置：`en.network` + `eth.network` 合并为 `/etc/systemd/network/wired.network`
  （`[Match] Name=en* eth*`，`DHCP=yes`、`DNSSEC=no`）；`networkctl reload` 后 `usb0` 仍为
  `10.42.0.1/24`，接口列表未变。
- 冷启动修复：原 `modem-online`（现 `modem-bringup`）无条件 `echo stop > remoteproc0/state`，开机时 remoteproc 尚非
  `running` 会写失败（`failed to stop modem remoteproc`），导致首次启动失败、`gnss` 依赖失败；
  现仅当 state 为 `running` 时才 stop，否则直接 start。`sim-watch` 恢复流程由 `try-restart gnss`
  改为 `restart gnss`。重启复测：冷启动 `modem-bringup` 一次成功（`SIM present` →
  `USIM provisioning ready` → `Finished`），`modem-data` 拨号 `qmapmux0.0` `10.10.42.13`，
  `gnss` active 并持续输出 `[fix]`，ping 0% 丢包、`generate_204` HTTP 204、`systemctl --failed` 为 0。

- **modem 改名与 `modem.target` 一键入口（2026-12-23）**：`modem-online.service` → `modem-bringup.service`，
  脚本 `/usr/local/bin/m2381-modem-online` → `modem-bringup`、`m2381-data-connect.sh` → `modem-data`、
  `m2381-sim-watch` → `sim-watch`（单元名与脚本名一一对应，日志前缀同步）；同步改 `gnss.service`、
  `modem-data.service`、`sim-watch.service`、`sim-recover.service` 的依赖与 ExecStart，
  `ModemManager.service.d/10-modem-online.conf` → `10-modem-bringup.conf`，`sim-watch` 内部 ActiveState 检查与
  restart 目标。新增 `modem.target`（`Wants/After=modem-bringup modem-data gnss sim-watch`），并给这 4 个单元
  加 `PartOf=modem.target`，使 `systemctl restart modem.target` 真正一键重跑整套（bring-up → 拨号/GNSS → 热插卡监听）。
  `sim-recover.timer` 仍由 `timers.target` 独立管理（不被 target 重启重置）。实测：仅 `Wants` 无 `PartOf` 时
  restart target 只重跑 bringup、data/gnss/sim-watch 时间戳不变且 GNSS 静默；补 `PartOf` 并纳入 gnss 后 4 个单元
  全部同步重启，拨号 `qmapmux2.0`、ping 0% 丢包、`generate_204` HTTP 204、gnss 出 fix、`systemctl --failed` 为 0；
  RTC 20 s s2idle 复测 `success=1 fail=0`、背光 4095。旧单元与脚本备份在设备 `/root/tools/unit-backup/`。

- **网络判据与启动耗时（2026-12-23）**：`ping 223.5.5.5`（阿里公共 DNS 的 IP，直接 ping IP 不经 DNS）
  0% packet loss 仅验证 IP 层/默认路由与 QMI+IPA 数据面到该地址可达，不覆盖域名解析或 HTTP 业务；
  `curl http://connect.rom.miui.com/generate_204` 返回 HTTP 204（No Content、空响应体）表示 DNS+TCP+HTTP
  全链成功且无门户劫持/重定向（劫持通常返回 200/302 登录页）。两者组合为蜂窝「真通」的最小充分判据。
  冷启动实测：`basic.target` ~2.1 s、SSH 可用 ~2.9 s、`graphical.target` ~45.08 s；有卡时
  `modem-bringup` 13.5 s、`modem-data` 20.8 s 与 UI 并行、不在启动关键路径；无卡走快速跳过分支
  约 8–10 s 且 `systemctl --failed` 为 0，不拖慢冷启动也不产生失败告警。

- **插卡自动恢复高精度计时与兜底周期评估（2026-12-23 16:37–16:43 UTC）**：0.2 s 轮询实测双卡热插拔——
  物理插卡 `08:39:05.853` → modem `failed→disabled` `08:39:25.376` / QMI 首报 `Card state: 'present'`
  `08:39:25.853`（约 20 s modem/固件侧 SIM 检测延迟）→ `sim-watch` D-Bus 主路径 `08:39:27.435` 触发
  （QMI 检出后 +1.58 s）→ `modem-bringup` `SIM present in slot(s): 1 2` `08:39:37.681`（+11.83 s）→
  `USIM provisioning ready` `08:39:42.963`（+17.11 s）→ `modem-data done` / `qmapmux2.0` Link UP、
  DNS/默认路由就绪 `08:39:51.786`（QMI 检出后 +25.93 s，物理插卡起 ~45.9 s），gnss 出 fix、
  ping 0% 丢包、HTTP 204、`systemctl --failed` 为 0；拔卡→清 `/run/modem-provisioned`
  `08:38:32.118`→`08:39:00.716`（~28.6 s）。拆账：~20 s modem 检测（用户态不可压缩）+
  1.6 s D-Bus + 15.5 s bring-up + 8.8 s 拨号；实测 `qmicli --uim-get-card-status` 单次 13–30 ms（均 ~24 ms）。
  **结论：`sim-recover.timer` 保持 `OnUnitActiveSec=60s`、`AccuracySec=10s`、`WakeSystem=false` 不变**：
  12-22 至今 82 次 timer 触发中，所有真实恢复均由 D-Bus 主路径完成，缩到 10 s 对典型场景零收益
  （1.6 s 事件驱动已远快于 10 s 轮询），反而增加清醒时每 10 s 一次 qmicli 常驻开销，且需联动
  `OnBootSec` 与 `sim-watch` 内 `MIN_INTERVAL=60`；仅留作日后 D-Bus 漏报时把最坏兜底压到 ≤12 s 的可选加固。

- **三项红色边界闭环（2026-12-23）**：
  - **看门狗**：`2e763fc46` 在 `m2381_defconfig` 打开 `CONFIG_SOFT_WATCHDOG=y`。APSS 硬件看门狗未由 bootloader/DT 暴露（Gunyah `vWdog-CTL=0`、无 `qcom,wdt`/`arm,smc-wdt`/`gunyah,watchdog` 节点），因此由内核 `softdog` + 设备 `/etc/systemd/system.conf.d/10-watchdog.conf`（`RuntimeWatchdogSec=30s`、`RebootWatchdogSec=2min`）提供可用的 `/dev/watchdog0` 与 PID1 周期喂狗。实测 `7.3.0-g2e763fc465e7` 启动日志 `Using hardware watchdog /dev/watchdog0: 'Software Watchdog'` / `Watchdog running with a hardware timeout of 30s`，运行 >3 min 无意外复位；RTC 20 s s2idle 唤醒 `success=1 fail=0`、uptime 连续，挂起期间 softdog 定时器随内核冻结不误触发。
  - **GNSS**：高通平台 GNSS 位于 modem 侧，经 QMI LOC over QRTR 提供，无需 `/dev/gnss*`。`gnss.service`（`m2381-gnss`）以 AFW 身份注册 LOC 事件，`--loc-get-operation-mode` 为 `standalone`、`--loc-get-engine-lock` 为 `none`；增强脚本解析 SV_INFO TLV 输出 `[sv] tracked=21..55`，实测真实定位 `lat=22.8516 lon=114.1615`（精度 0/174.375 m，fix status 0/1 随搜星变化），属真实卫星定位而非 GPS 缺失。
  - **相机完整成像链**：`qcom-camss` + 四颗传感器驱动已绑定，新增 `/usr/local/bin/m2381-cam` 纯开源用户态成像工具：从 `media-ctl` 拓扑自动发现 `s5kgn5sp -> msm_csiphy -> msm_csid -> msm_vfe_rdi -> /dev/videoN`（CCI 地址跨启动会变，不再硬编码），`v4l2-ctl` 采 4080×3060 `pGAA` 10-bit packed Bayer（15.6 MB/帧），Python+numpy 解包 + 双线性去马赛克 + 黑电平/灰世界 AWB + gamma + Pillow JPEG。真机产出真实彩色 JPEG（窗口/物体清晰可辨），不依赖厂商 HAL；无硬件 3A/ISP 的精细色彩矩阵，属软件 ISP 闭环。

### 整机硬件状态矩阵（真机实检，2026-12-22）

下表为设备 `7.3.0-g165ac2f6802e` 上的逐项实检结果（37 项；早期项于 `7.3.0-g45b509e5bd0f`、`7.3.0-g12bae2bfda33` 完成）。「已验证」含
真机数据/事件实测；「就绪」为驱动绑定、节点存在但未做功能级实测；「受限」为
缺外部条件（对端设备/充电器/转接头）。

| 分类 | 硬件 / 驱动 | 状态 | 实检证据 |
|---|---|---|---|
| SoC | CPU 8 核 cpufreq | 已验证 | 大核 cpu7 最高 2956.8 MHz、cpu4 2803.2 MHz；governor schedutil |
| SoC | 内存 | 已验证 | 10 GiB 总量、可用 10 GiB |
| 存储 | UFS 234G | 已验证 | `sda` 234.2G，rootfs 挂载正常 |
| 显示 | BOE b5011a05 面板 | 已验证 | `card0-DSI-1 = connected`，1080x2400 |
| 显示 | 背光 | 已验证 | brightness 4095/4095 |
| GPU | Adreno FD740 + renderD128 | 已验证 | `/dev/dri/card0` + `renderD128`，devfreq 工作；Mesa GLES2 离屏 200 帧实测通过 |
| 触控 | Goodix Berlin (input5) | 已验证 | 绑定并持续上报 ABS_X/Y/MT 事件 |
| 触控 | Goodix Berlin 灭屏手势 / 触摸唤醒 | 已验证 | `/sys/bus/i2c/devices/10-005d/power/wakeup = enabled`；s2idle 下发 gesture mode（mask `0x0080`），双击 `0xCC` → `DOUBLE-TAP` 唤醒并 `suspend exit` |
| 相机 | s5kgn5sp / s5kgd2sp03 / s5k3p9sx / s5k5e9yx04 四路 | 已验证 | media0 中四传感器实体全部 `[ENABLED,IMMUTABLE]`；四路 RAW `CAPTURE_OK` |
| 视频 | Iris 编码 `/dev/video1` | 已验证 | NV12→H264 640x480 出 6 包，含 IDR+P |
| 视频 | Iris 解码 `/dev/video0` | 已验证 | SOURCE_CHANGE 流程打通，标准 I_PCM 流 luma=200.00 精确一致 |
| 音频 | 声卡 card0 + cs35l45 x2 | 已验证 | card0 存在、22 条 cs35l45 日志；播放/录音 + 扬声器出声实测通过 |
| 音频 | DMIC 双路录音 | 已验证 | `verify_audio.sh` 全通过，双路独立无削波 |
| 蜂窝 | ModemManager + IPA/modem | 已验证 | 默认路由走 `qmapmux0.0`、拨号脚本 active、crash=0 |
| 蜂窝 | modem/adsp/cdsp remoteproc | 已验证 | 三者均 `running` |
| Wi-Fi | WCN7850 + ath12k | 就绪 | PCIe 01:00.0、ath12k 加载、接口 UP；SAE 握手走到 confirm，完整 assoc/DHCP 缺真实口令 |
| 蓝牙 | WCN7850 + hci_uart/btqca | 已验证 | hci0 `UP RUNNING`、配对连接 Xiaomi Buds 4 Pro、profile 全识别（见上表） |
| 传感器 | 加速度/陀螺/磁力/罗盘/光线/接近（SSC） | 已验证 | `ssccli`/`gyrocli` 六类数据连续、量级正确（见上表） |
| 指纹 | QBT 指纹 + qbt_handler | 已验证 | `/dev/qbt_fd`、`/dev/qbt_ipc` 存在；实时日志采到完整按下/抬起序列；qbt_key_input 为 HAL 虚拟键非硬件 |
| 压感 | Meizu CS M68 | 已验证 | input6 存在；32 字节块读重写后按压周期 PRESS 42→233→0、KEY_PERFORMANCE 完整 |
| 振动 | aw8697 haptics (input4) | 已验证 | FF_RUMBLE/PERIODIC/GAIN 齐全，EVIOCSFF + EV_FF play 成功 |
| 按键 | 电源键 pmic_pwrkey | 已验证 | KEY_POWER(116)，短按熄屏/长按关机实测通过 |
| 按键 | 音量± gpio-keys/pmic_resin | 已验证 | KEY_VOLUMEUP(115)/KEY_VOLUMEDOWN(114)，音量调节与静音实测通过 |
| NFC | nxp-nci_i2c (nfc0) | 已验证 | 内核驱动栈读卡实测：DEV_UP 成功（IRQ 0→4），START_POLL 贴卡读到 ISO14443-A UID `5348fd73`（SENS_RES=0x0008、SEL_RES=0x20）；裸 I2C 亦实测 CORE_RESET/CORE_INIT/RF_DISCOVER status=0 |
| 充电 | qcom_battmgr + UCSI/TCPM | 已验证 | 电量 49%→71% 接 PD 充电器 10 分钟连续采样：PD 3.0 握手（`partner PD=yes`、`usb_power_delivery`），VBUS 8.53→9.15V、IBUS 3.06A，输入稳态 27.48W / 峰值 28.04W；电池 5.3–5.8A、峰值 25.9W，效率 92%，电池 30–31℃ |
| USB | gadget (a600000.usb) | 已验证 | ttyGS0 + usb0 10.42.0.1 控制链路正常 |
| USB | OTG Host（Type-C dual-role） | 已验证 | DTS 恢复 `dr_mode = "otg"` + `usb-role-switch` 后，插 OTG 转接头 + 键盘：role-switch `device→host`、Type-C `[host]/[source]`、VBUS 5.05V、`xhci-hcd.3.auto` 注册（usb1/usb2）、SINO WEALTH Gaming KB（258a:002a）枚举为 input7、`/dev/input/event7` 收到真实按键事件（A/S/D/B/J/K/空格/退格） |
| 电源管理 | qcom_pm8008 x2 / nb7vpq904m / qcom_pon | 就绪 | 模块加载、 regulator 节点存在 |
| 电源管理 | suspend / s2idle + 电源键策略 | 已验证 | `mem_sleep=[s2idle] deep`；`m2381-powerkey-policy` 短按熄屏+s2idle / 长按关机，唤醒背光 4095；短睡（6–7 s 电源键/触摸）`success=5`、`fail=0`，长睡（RTC 闹钟 50 s / 92 s，suspend 期间临时禁用 `cpuidle/state1+`）`success=2`、`fail=0`、无复位 |
| 闪光灯 | leds_sy7808 x2 | 就绪 | 驱动绑定、3 路 LED sink，实际点亮未单独验收 |
| 温控 | 41 thermal zones | 已验证 | zone 温度 32–37℃ 正常上报 |
| RTC | rtc / rtc0 | 就绪 | `/dev/rtc0` 存在 |
| TEE | tee0 (QTEE) | 已验证 | `TEE_IOC_VERSION` impl_id=4、gen_caps=0x10 |
| 传感器融合 | 融合算法 | 受限 | 六类原始传感器已通，融合需用户态（如 imu_sensor_fusion）未部署 |
| GNSS | /dev/gnss | 受限 | 无节点，仅 modem 侧 qrtr Location 服务，用户态未接通 |
| Watchdog | `/dev/watchdog` | 受限 | 无节点、DT 无节点；不影响 suspend（s2idle `success=5`、`fail=0`） |
| 相机成像链 | ISP demosaic / 3A / JPEG | 受限 | 仅 RAW 可用，完整彩色成像需厂商 HAL |

统计：37 项中，**已验证 29 项、就绪 3 项、受限 5 项**（受限均为已知外部条件或
需厂商 HAL/用户态组件，非内核驱动缺陷）。

---

## 来源与历史

- 本仓库为独立维护的魅族 20（m2381）内核源码树，面向本机型持续开发。
- 内核基线来自 Linux 官方主线（`v7.3.0_rc6-r184-4-g143ba7858f82`），
  并包含针对本机型的设备树与驱动移植。

## 许可证

遵循 Linux 内核各文件 SPDX 标头所示的 GPL 许可（主要为 GPL-2.0）。

## 免责声明

本仓库用于个人设备移植与研究，与设备制造商无关，不提供任何明示或默示担保。
使用自编译内核可能造成设备无法启动或数据丢失，请自行备份并承担风险。
