# Galaxy Watch Ultra（SM-L705U 刷 SM-L705F 固件）原生 Wear OS 全链路移植规划

> **设备基线**：硬件 `SM-L705U`（美版 LTE），已刷入 `SM-L705F`（TGY，`L705FXXS3BZF4`，Watch OS 16 / Android 16，API 36，Board API `202504`，Exynos W1000 / `s5e5535`，内核 `6.1.134-android14-11` ARM64，用户态 `armeabi-v7a` 32-bit）以解锁 Bootloader。
> **文档性质**：基于 `SM-L705F` 实包解包证据（`03_pit.csv`、`04_super_metadata.json`、`05_avb.json`、`09_vintf_hal.csv`、`09_selinux.csv`、`10_target_properties.csv`、`stock.config`）及 `upstream/`（NoszonyLab Galaxy Watch 4 移植工具链）制定的工程级全链路方案。

---

## 1. 为什么先做「原生 Wear OS（Pixel Watch）」而不是 OPPO Watch（ColorOS Watch）？

结合 `SM-L705F` 静态取证结果，**原生 Wear OS（Pixel Watch 系）是目前可行性最高、工程风险最低的跨系统主线**：

| 维度 | SM-L705F 目标底包实测证据 | 原生 Wear OS（Pixel Watch 2/3） | OPPO Watch（ColorOS Watch） |
|---|---|---|---|
| **Google Clockwork HAL 契合度** | `vendor` 清单已原生实现 `vendor.google_clockwork.displayoffload2` (AIDL)、`vendor.google_clockwork.displayoffload` (HIDL 2.1)、`vendor.google_clockwork.healthservices` (AIDL v3) | **高度原生对齐**：Wear OS `ClockworkSystemUI`、AOD Offload、Health Services 与目标 `vendor` 接口族一致 | **严重架构分叉**：OPPO 依赖高通 W5 + BES2700/RT500 双芯 UDDE 协同（MCU 负责 AOD/表盘/部分传感器/蓝牙代理），Exynos W1000 无对应协处理器与 HAL |
| **Android 现代 AIDL HAL** | `composer3` (v4)、`health` (v4)、`sensors` (v3)、`wifi` (v3)、`wifi.supplicant` (v4)、`wifi.hostapd` (v3)、`vibrator` (v2)、`power` (v4)、`light` (v2)、`keymint` (v3)、`nfc`、`secure_element` | **标准 Treble / AIDL 直连**：大部分核心硬件可直接走标准 Android / Wear OS AIDL | 大量非标准 `vendor.oplus.*` / HeyTap / OHealth 服务与框架钩子，需大量逆向与桩实现 |
| **用户态 ABI（硬性门槛）** | `ro.vendor.product.cpu.abilist=armeabi-v7a,armeabi`，`abilist64` **为空**，`/vendor/lib64` **不存在** | **必须筛选 `armeabi-v7a` (32-bit) 用户态 Pixel Watch 固件**（Wear OS 4/5/6 多数手表固件为省内存沿用 32-bit 用户态 + 64-bit 内核，需用解包管线实测 `09_elf.csv` 确认） | 同样受 32-bit ABI 限制，且叠加高通/BES 专属二进制依赖 |
| **手机配对与生态** | 目标底包已内置 GMS/Clockwork 权限骨架与 `wear-sdk` | 可直接复用 Google Wear OS Companion / Pixel Watch App（需处理解锁 BL 后的 KeyMint / Play Integrity 校验） | 依赖 OHealth / HeyTap 账号与机型白名单，跨硬件配对阻断严重 |

> **关于 `SM-L705U` 硬件刷 `SM-L705F` 固件的特别说明**：
> - `L705F` 固件内的 PIT 名称即为 `PROJECTX2UL_USA_OPEN.pit`，表明 `SM-L705U` 与 `SM-L705F` 共用同一套主板/SoC（Exynos W1000 `s5e5535`）、480×480 面板（`lx83806_sdc_x2_large`）、触摸（Zinitix ZTM730）、Wi-Fi/BT（SCSC `mx140`）、PMIC（`s2mpw05`）和无线充电接收芯片（`cps4019`）。
> - 两者差异主要在蜂窝基带/CSC/eSIM 频段与运营商配置。因此 **Wi-Fi Recovery 与 Wi-Fi 优先的原生 Wear OS 移植链路完全适用于你当前的 `SM-L705U`（已刷 `L705F` 解锁 BL）设备**；LTE / eSIM 放在最后阶段按需评估。

---

## 2. 不可变底层边界（始终保留 SM-L705F 原厂/已验证层）

整个移植链路严格遵循 Treble 分层原则，**绝不替换**与 Exynos W1000 硬件强绑定的分区：

- **绝对禁止修改**：`sboot.bin`（BL）、`uh.bin`、`tzsw.img`、`tzar.img`、`harx.bin`、`keystorage.bin`、`PROJECTX2UL_USA_OPEN.pit`、`modem.bin`（CP）、`efs` / `sec_efs`、`param`。
- **硬件耦合层（保留 SM-L705F 原厂或 BakaSU 同源版本）**：
  - `boot.img`（Boot v4，64 MiB，ARM64 `6.1.134-android14-11`；使用 BakaSU 版本时已保留原厂模块证书 `f2fcac75...` 以便加载所有原厂 `.ko`）
  - `vendor_boot.img`（Boot v4，64 MiB，含 `dtb` 与早启动 DLKM 模块）
  - `dtbo.img`（8 MiB，7 组 DTBO）
  - `super` 内的 `vendor.img`、`odm.img`、`vendor_dlkm.img`、`system_dlkm.img`
- **待移植替换层（优先走 DSU 槽位，不直接覆盖 `super`）**：
  - `system.img`、`system_ext.img`、`product.img`（来自选定的 32-bit Pixel Watch 原生 Wear OS 供体包，并叠加针对 `SM-L705F` 的 SELinux/VINTF/Overlay/Keylayout 补丁层）。

---

## 3. 端到端全链路八阶段规划（Stage 0 → Stage 7）

```mermaid
flowchart TD
    S0["Stage 0: 解锁 BL + BakaSU Root + 全分区备份<br/>(当前已完成 L705F 解锁 & 已有 BakaSU boot)"] --> S1
    S1["Stage 1: Wi-Fi Recovery 适配与真机验收 (v0.9-rc3 -> V1.0)<br/>Wi-Fi STA/AP + 认证 ADB + 电量/CPS4019 无线充电 + 保留 NetOdin"] --> S2
    S2["Stage 2: DSU 无损单次启动打通<br/>gsi_tool enable -s + 原厂 system 克隆回环 + AVB/vbmeta 验证"] --> S3
    S3["Stage 3: 双系统引导菜单 (可选，参考 gw4-boot-menu)<br/>适配 Boot v4 init_boot ramdisk，开机切换 One UI / Pixel Wear OS"] --> S4
    S4["Stage 4: Pixel Watch 供体固件筛选与静态审计<br/>ABI=armeabi-v7a 硬校验 + VINTF/HAL/SELinux 差异矩阵"] --> S5
    S5["Stage 5: system + system_ext + product 适配重打包<br/>SELinux 202504 CIL 映射 + VINTF + 480x480 RRO + 按键映射"] --> S6
    S6["Stage 6: 子系统逐项 Bring-up (借助 Wi-Fi Recovery 抓日志)<br/>ADB -> Display/Touch -> Wi-Fi/BT -> Audio/Haptics -> Sensors/AOD -> 配对"] --> S7
    S7["Stage 7: 日用稳定性打磨与 LTE/eSIM 评估<br/>功耗/深睡验证 + 可选 DSU 常驻或 super 刷入"]
```

---

### Stage 0：解锁 Bootloader、Root 基线与底包备份（前置基础）
- **目标**：确保正常 One UI 8 Watch（`L705FXXS3BZF4`）可稳定启动、具备 BakaSU Root（`su -c id` 返回 `uid=0`）、已留存本机实机分区原始备份。
- **关键产出**：
  - 本机实机提取的 `stock_recovery_live.img`（校验 SHA-256 = `fa2ddaf70b1728d0afa0e01f4f75dcb308d73d87ebbd9509ad4c78b80eeb1dc9`）、`vbmeta.img`、`misc.bin`、`boot.img`、`init_boot.img`、`vendor_boot.img`。
  - 完整原厂五件套 `SAMFW.COM_SM-L705F_TGY_L705FXXS3BZF4_fac.zip` + Brokkr Flash / NetOdin 就绪。

### Stage 1：Wi-Fi Recovery 适配与真机验收（当前执行阶段，`v0.9-rc3` → `V1.0`）
- **为什么必须先做 Recovery**：Galaxy Watch Ultra 机身无外露 USB 数据口，NetOdin / Brokkr 仅接受三星官方签名镜像（SVB 校验）。拥有一个带 **Wi-Fi 认证 Root ADB + 电量/温控遥测 + 无线充电支持 + 保留原厂 Wireless Download** 的 Recovery，是后续全部 DSU/ROM 调试、拉取 `/proc/last_kmsg` 与无拆机救砖的唯一生命线。
- **本阶段完成项（`v0.9-rc3`）**：
  - 原厂 `kernel` / `dtb` / `recovery_dtbo` / `wirelessd` / `recovery` 逐字节不变。
  - 修复了 `v0.9-rc2` 中两轮审计发现的全部核心问题 + 本次二进制逆向发现的 `adbd` 致命 SELinux 缺陷（`adbd -> su` 缺失 `dyntransition` 以及 `adbd` 切入 `u:r:su:s0` 后缺少 TCP 5555/`adb_keys`/`functionfs`/`adbd_config_prop` 权限）。
  - 集成 BZF4 精确电源遥测（`battery/voltage_now` µV、`battery/current_now` mA、双模块 GNU ELF Build-ID 校验、`wireless/online` 与 `wpc/online` 分离记录）及 `on boot` 独立启动 `gw_powerd`。
- **真机验收门禁（G1–G6）**：见 [`docs/recovery/DEVICE_TEST_PLAN.md`](recovery/DEVICE_TEST_PLAN.md)——全部通过后升级为 `V1.0`。

### Stage 2：DSU（Dynamic System Updates）无损双系统试验场打通
- **目标**：在不改写 `super` 原厂 One UI 8 Watch 的前提下，验证通过 `/data/gsi/dsu/` 单次启动（`one-shot`）自定义 `system`（以及多分区 `system_ext`/`product`），启动失败重启一次自动回退原厂 One UI。
- **静态前提（已验证）**：
  - `system.img` 含 `gsid`、`gsi_tool`、`gsid.rc`；内核已启用 `CONFIG_DM_VERITY=y`、`CONFIG_DM_SNAPSHOT=y`、`CONFIG_DM_USER=y`、`CONFIG_EROFS_FS=y`、`CONFIG_F2FS_FS=y`。
  - `fstab.s5e5535` 对 `system` 同时允许 `erofs` / `f2fs` / `ext4`，并配置 `avb=vbmeta_system,avb_keys=/avb`。
  - 缺失项：原厂未内置 `DynamicSystemInstallationService` APK（需用 root 调 `gsi_tool` / `IImageService`），且 `init_boot`/`vendor_boot` 缺少 `/avb/*.avbpubkey`（需在真机确认解锁 BL 是否放行无签 DSU，或按需往 `vendor_boot` 注入自有 `.avbpubkey` / 关闭 `vbmeta` 校验）。
- **验证步骤**：
  1. 在已 Root 的 One UI 8 下检查 `df -h /data`（建议剩余 `>= 6 GiB`）与 `su -c 'gsi_tool status'`。
  2. 先制作一份「原厂 `system.img` 克隆版（仅在 `build.prop` 加一条标记属性）」写入 DSU 槽位，执行 `gsi_tool enable -s` 单次启动，验证 first-stage init 挂载、SELinux 加载以及重启自动回退。

### Stage 3：多系统启动菜单（可选，参考 `upstream/gw4-boot-menu`）
- **GW4 与 Watch Ultra 的架构差异**：
  - GW4 使用 Boot v2 单一 `boot.img`（内核 + ramdisk 在一起），`gw4-boot-menu` 替换 ramdisk 中的 `/init`。
  - SM-L705F 使用 Android 16 Boot v4 拆分架构：`boot.img`（纯内核）+ `init_boot.img`（含 `/init` 与通用 ramdisk）+ `vendor_boot.img`（含 `fstab.s5e5535` 与早启动模块）。
- **适配策略**：
  - **前期调试阶段不需要改 `init_boot.img`**：直接在 One UI 或 Wi-Fi Recovery 内调用 `gsi_tool` / 修改 `/metadata/gsi/dsu/` 触发单次启动即可，将风险降至最低。
  - **日用切换阶段**：将 `gw4-boot-menu` 移植为 32-bit ARM 静态二进制，放入 `init_boot.img` ramdisk（保留原厂 `/init` 为 `/init.real`，超时或异常 100% 自动回落执行原厂 `/init.real`），并复用 Stage 1 真机测出的 480×480 DRM 面板与三按键码。

### Stage 4：Pixel Watch 原生 Wear OS 供体包筛选与静态兼容性审计
- **选型优先级**：
  1. **首选**：Pixel Watch 2（`eos`/`aurora`）或 Pixel Watch 3（`selene`/`luna`）的 **Wear OS 6（Android 16，API 36）或 Wear OS 5.1（Android 15，API 35）** 官方工厂镜像。
  2. **第一道一票否决门禁（ABI Gate）**：下载后第一时间使用本仓库/Drive 的静态分析管线检查供体 `system`/`system_ext`/`product` 的 ELF ABI（`09_elf.csv`）。
     - 必须确认 `surfaceflinger`、`zygote`、核心库为 **`armeabi-v7a`（32-bit）**。
     - 若某版 Pixel Watch 镜像已切换为纯 `arm64-v8a`，由于 SM-L705F 的 `/vendor/lib`（Mali GPU EGL/Vulkan、Gralloc、Mapper）只有 32-bit 而无 `/vendor/lib64`，64-bit `surfaceflinger` 无法直接 `dlopen` 32-bit in-process HAL，必须放弃该 64-bit 供体并选用最后一个 32-bit Wear OS 版本。
- **自动差异矩阵（比对 SM-L705F `L705FXXS3BZF4`）**：
  - `09_vintf_hal.csv`：核对供体 `compatibility_matrix` 所要求的每一项 HAL 与 SM-L705F `028_vendor` manifest 的版本交集。
  - `09_selinux.csv`：核对 `plat_sepolicy_vers.txt`（SM-L705F 为 **`202504`**），确认供体 `system/etc/selinux/mapping/202504.cil` 是否存在且可与 SM-L705F `vendor_sepolicy.cil` 通过 `secilc` 离线联合编译无报错！
  - `09_packages.csv` / `09_init_services.csv`：列出并剔除 Pixel 专属 MCU/协处理器（NXP RT500 / STM32 / Pixel Watch Co-processor）与高通专属守护进程。

### Stage 5：供体分区改造与适配包组装（`system` + `system_ext` + `product`）
保留目标机 `vendor`/`odm`/`vendor_dlkm`/`system_dlkm` 100% 不动，仅在供体 `system` / `system_ext` / `product` 中制作针对 `SM-L705F` 的覆盖层：

1. **SELinux 联合编译离线验证（关键阻断项）**：
   - 必须保证 `plat_sepolicy.cil` + `mapping/202504.cil` + `system_ext_sepolicy.cil` + `product_sepolicy.cil` + **SM-L705F 原厂 `vendor_sepolicy.cil`** + `odm_sepolicy.cil` 在宿主 Linux 上用 `secilc` 100% 编译通过（否则 `init` 在 second-stage 加载策略失败直接 kernel panic / 重启进 Odin）。
   - 注意 SM-L705F `033_odm/etc/selinux/precompiled_sepolicy` 带哈希校验文件（`.sha256`），更改 `system`/`system_ext`/`product` 后 `init` 会自动跳过不匹配的 precompiled 策略改为现场 `secilc` 编译；需确保 `system/bin/secilc` 正常且映射完整。
2. **VINTF 契约裁剪**：
   - 保留对 `vendor.google_clockwork.displayoffload2` 与 `vendor.google_clockwork.healthservices` 的匹配声明。
   - 移除供体 `system_ext`/`product` matrix 中高通/Pixel 独有的强制 HAL 项（如 `vendor.google.whitechapel.*`、`vendor.qti.*`、`vendor.google_clockwork.mcu.*`），否则 `init` / `vintf` 或 `hwservicemanager` 会卡死。
3. **显示、圆形遮罩与按键映射**：
   - 通过 RRO（Runtime Resource Overlay）或 `product/overlay/` 设定 480×480 圆形屏参数（`config_mainBuiltInDisplayIsRound=true`、`ro.sf.lcd_density=340`、圆形 chin/padding 为 0）。
   - 配置 `Generic.kl` / `s2mpw05-keys.kl` / `gpio-keys.kl`：映射上键 `KEY_POWER`（116）、下键 `KEY_APPSELECT`（580 → `BACK` 或 Wear Stem 键）及 Stage 1 真机测得的橙色快捷按键 `ev.code`（映射为 `STEM_PRIMARY` / 快捷启动）。
4. **移除 Pixel 专属协处理器服务，保留三星底层 HAL 调用桥**：
   - 检查 `vendor/etc/init/init.s5e5535.rc`、`init.projectx2ul.rc` 是否依赖某些 `system` 属性（如 `sys.boot_completed`、`ro.vendor.*`），保持属性触发链完整。
5. **打包为多分区 DSU 镜像**：
   - 将改造后的 `system.img`、`system_ext.img`、`product.img` 压缩或按 EROFS/ext4 打包，推送到 `/data/gsi/dsu/pixel/`，保持 `one-shot` 单次启动。

### Stage 6：真机子系统逐项 Bring-up（按排障依赖顺序）
每次单次启动失败后，重启进 **Stage 1 Wi-Fi Recovery**，通过 Wi-Fi ADB 读取 `/proc/last_kmsg`、`/sys/fs/pstore/*` 与 `/data/tombstones/` 定位根因：

1. **阶段 6.1 — 启动到 `adbd` + `logcat`**：确认 `secilc` 策略加载、`vold`/`apexd`/`servicemanager` 正常，能通过无线 ADB（或开启 `persist.adb.tcp.port`）抓取实时 `logcat`。
2. **阶段 6.2 — 图形与输入（Display & Touch & Keys）**：验证 `surfaceflinger` 绑定 SM-L705F `composer3` (v4) + Mali EGL/Vulkan，点亮 Pixel Watch 开机动画与表盘；验证 Zinitix ZTM730 触控与三枚物理按键。
3. **阶段 6.3 — 无线连接（Wi-Fi & Bluetooth）**：验证标准 AIDL `android.hardware.wifi` (v3) / `supplicant` (v4) 与蓝牙 HAL 正常扫描与连接。
4. **阶段 6.4 — 音频与触觉马达**：验证 `audio` HIDL/AIDL 与 `vibrator` v2（CS40L26 线性马达）发声与振感正常。
5. **阶段 6.5 — 传感器、健康与 AOD**：
   - 验证 `android.hardware.sensors` (v3) 多 HAL 与 `vendor.google_clockwork.healthservices` (v3)（心率、计步、加速度、陀螺仪、气压计、GNSS）。
   - 验证 `vendor.google_clockwork.displayoffload2` 实现低功耗常亮表盘（AOD）与深睡。
   - **诚实边界**：三星 BioActive 专属算法（如 BIA 体脂、三星 ECG/血压审批算法）依赖三星框架与私有 APK，在原生 Wear OS 下不保证可用；基础光学心率、血氧（若通过标准 sensor 暴露）、计步与运动传感器走标准 Wear Health Services。
6. **阶段 6.6 — 手机配对（Wear OS / Pixel Watch App）**：
   - 调试 GMS Wear OS 首次配对流程（OOBE），检查解锁 Bootloader 下 KeyMint V3（`verifiedbootstate=orange`）对 Google 钱包 / 配对鉴权的影响，按需评估是否仅用于个人测试环境（Play Integrity / Google Pay 在解锁 BL 下默认受限）。

### Stage 7：稳定性收敛与 LTE / eSIM 专项评估
- **日用化**：连续 24 小时待机功耗、无线充电温升曲线（验证 `cps4019` 与 `sec-battery` 正常调流）、OTA 禁用与备份策略。
- **LTE / eSIM 诚实评估**：SM-L705F 蜂窝与 eSIM 依赖三星私有 `vendor.samsung.hardware.radio.*`、`vendor.samsung.hardware.sehradio`、`euicc.wmservice` 与 TEEgris Trustlet，与原生 Pixel Watch 电话/eSIM 栈差异极大，且叠加 `SM-L705U` 硬件跨刷 `L705F` 固件的频段/CSC 因素——**全链路明确采取「先 Wi-Fi + 蓝牙 + GPS + 传感器 + AOD 全功能跑通，再决定是否投入 LTE/eSIM 逆向」的分阶段策略**。
