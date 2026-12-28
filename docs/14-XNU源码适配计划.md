# 14 XNU 源码适配计划（realme Neo7 / MT6989）

**状态（2026-12-26）**：E0 四轮构建与反解通过，运行资格未通过；用户已确认 D83 目标。
首次目标运行 `51823060854` 因 D83 kernelcache 的 `__DATA_CONST` 布局重叠失败；
`4a6541f` 恢复 iPhone18,2 donor，修复后 `51829152731`（`32cd7bc`）两 job 成功。
**P1、P2 已收口**：`51904950220`（`c1dbb8e`）把 loader 的运行时 ADT、单核交接与身份
对齐到 D83，判据见 [15](15-P2单核交接与只读根审计.md)，CI 证据见
[13 §13.8](13-UniXNU-XNU-CI.md)。**P3 只读根驱动已落地并构建成功**：设备仓库
`df34f5d` → `0ce3f35` → `bc063e9`，CI `51952639834` 两 job success，`NativeMtkUfs`
进诊断内核（[16 §9](16-P3只读根主机审计.md)、[13 §13.9](13-UniXNU-XNU-CI.md)）；
仍只有诊断包，无真机结果。**P4 主机严格闭合通过（2026-12-28）：`missing={}`、`stubbed={}`、`allow_missing=false`、`mapping_complete=true`（见 [17](17-P4严格闭合与资格门.md)）；CI 门禁已改造，提交 `4aee11b`/`aeafd4d` 待推送与严格 CI，仍未上机、不可写“已上机”。**
**目标设备**：realme Neo7（RMX5060 / RE6022L1，MT6989，16 GiB）。
**目标 OS**：iOS 27.2.1 / 24B156（arm64e，16 KiB 页）。
**当前基线**：YukinoXNU `mt6989-smp` `c1dbb8e`；CI 为 UniXNU `484b8a6`
编 XNU、realme 设备仓库 `4a6541f` 提供板级输入、YukinoXNU 打包引导镜像。

## 1. 目标

把当前“能编出并封装 UniXNU 内核”的流水线，推进到有明确源码依据、
可以逐项核对、才允许真机试启动的 XNU 移植。这里改的是**源码、设备配置和
补丁序列**，不是继续往 reviewed fixture 里加软桩来压平报错。

完成顺序必须满足以下判据：

| 阶段 | 完成判据 | 不能据此声称 |
|---|---|---|
| E0 基线 | 各轮分别保留提交、缓存和日志；成功有产物、回执与反解，失败有步骤与归因 | 内核适配完成 |
| E1 构建约定 | 板型、OS profile、根卷、页大小、提交号一致且无临时回退 | 可以开机 |
| E2 单核进内核 | 源码编译并通过 prelink 资格门；真机有进入 XNU 的证据 | 用户态已启动 |
| E3 根与用户态 | 只读根卷挂载、launchd 与 SystemOS 进程有真机日志 | 长期稳定 |
| E4 八核 | XNU 自己拉起并核验 8 个 CPU，输出 8/8 证据 | 外设齐全 |

只有 E3/E4 后续确有对应真机日志时，才能写“进入用户态”或“SMP 正常”。
本轮不执行 `fastboot flash` 或 `fastboot boot`，不写分区。后续满足全部试机门槛并经用户确认后，首次临时启动也只由用户执行。

## 2. 已确认的起点

| 项 | 现状 | 影响 |
|---|---|---|
| XNU 源 | `xnu-12377.121.6`，提交 `ac9718f`；arm64e；16 KiB 页 | 没有 iOS 27.2.1 对应的公开完整源码，继续用这代源码 + UniXNU 补丁与 profile |
| 首轮构建 | `51806769032`（`828b6d7`）：UniXNU `484b8a6`、realme `ecaceb6`、diting `54b7cd5`；两个 job 成功 | 各轮证据与 `51904950220` 最新进展见 [13 §13.8](13-UniXNU-XNU-CI.md) |
| 当前 profile | diting `54b7cd5` 的 24B156 build profile + realme `33fa991` 的 `[os_overrides]`：iPhone16,1 / D83AP，OS `67A26DB8-3EEB-461F-ADB1-98A968E4BA7F`，SystemOS `A463D200-9507-4331-A640-2DA7B3CCF88C` | 解析配置已换为 D83；loader 的运行时 ADT 已在 P2（§13.8 / 15）对齐 |
| 目标根映像（已确认） | `iPhone16,1` / `d83ap` / 24B156（IPSW chip-id `0x8130`、board-id `0x04`） | 用户已选定；两卷为离线核对，不代表设备已挂载或真机验证 |
| 板级硬件输入 | 8 个 CPU affinity `0x000..0x700`、13 MHz timer、GICv3、UFS `0x112b0000/0x2a00`、面板与保留区已在 `UniXNU-realme-neo7` / `YukinoXNU` 记录 | 这些是源码与 ADT 的输入，不靠复制 rothko 地址 |
| 引导交接 | YukinoXNU loader 负责八核自检；交接使用 `profile.single_cpu = 1` 和唯一 `cpus=1` | 早期阶段保持单核；XNU SMP 另立阶段 |
| 首轮 prelink | 按组件与地址对 / 去重地址 / 引用处：missing 17 / 10 / 18，stubbed 184 / 120 / 184 | `allow_missing=true`；`mapping_complete`、`runtime_qualified`、`loadable` 均为假 |

当前 `build-unixnu.yml` 移除了固定版 XnuPrelink 不支持的 `--fileset-no-reference-order`，
另加 `--allow-missing` 允许写出诊断候选。两者语义不同，不能当作等价替换。

## 3. 修改面和归属

| 位置 | 负责内容 | 约束 |
|---|---|---|
| `UniXNU-realme-neo7/configs/`、`dts/`、`board.toml` | realme 内核 defconfig、板级 DTS、组件与根卷选择 | 每个值能指回 live DTS、原厂源码、实测镜像或固件；不抄 rothko |
| `UniXNU-realme-neo7/patches/xnu/` | XNU 平台补丁、补丁顺序及其测试 | 补丁必须能对固定 XNU 版本 `git apply --check`；按 `series` 顺序应用 |
| `UniXNU-realme-neo7/scripts/`、`scripts/policies/` | 驱动归档配方、源码差异检查、prelink 回归门 | 源码缺口必须在源码/配置层解释；不把软桩混入 reviewed 表 |
| `UniXNU-realme-neo7/porting.toml` | 各域实现状态、证据与下一步 | 只在有主机或真机证据时升级状态 |
| `YukinoXNU` 的 `application/xnu/`、`build/` | loader → XNU 的 ADT、内存窗口、命令参数、载荷容器和 boot-v4 打包 | 先保持 `single_cpu = 1`；只对交接契约做必要修改 |
| UniXNU 上游 | 固定提交与组件输入 | 不改上游提交；设备差异放设备仓库或单独的可固定分支 |

`UniXNU-realme-neo7/dts/realme-neo7.dts` 目前是编译/ADT 记录的板级输入；
真机交接时 YukinoXNU `application/xnu/prepare.c` 自己构造运行时 ADT。
两者必须在 `/cpus`、`/psci`、`/arm-io`（GIC）、定时器、内存与 `/chosen`
字段上逐项对齐，不能只改一边。

## 4. 分阶段实施

### P0：按 run 固定 CI 基线

1. `work/unixnu-e0/51806769032/` 已保留首轮 `run.json`、`run.log`、`artifacts.json`、
   两包及主机 `verification.json`。按 [05 §5.1](05-构建刷机与取证.md) 核对两包清单，
   从 boot-v4 反解 LZ4 → `YKCOL001` → LZMA → `YUKXNU01`；内核与参数均与 kernel job 一致。
   默认校验通过，`--require-qualified` 返回 2。完整尺寸、SHA-256 和回执见 [13 §13.6](13-UniXNU-XNU-CI.md)。
2. `51811798740`（`83f4a2c`）已成功并收齐证据（[13 §13.7](13-UniXNU-XNU-CI.md)），
   不套用首轮哈希，不以缓存命中推断构建通过；失败保留失败步骤及日志。
3. 按各 run 的 `artifacts.json` 查实际归档名：首两轮用旧名，`7ed1ddb` 起才用 `-diagnostic`。

**出口**：有完整的成功证据或明确的失败归因；在 E0 完成前不把任何在途
运行写成成功，也不把诊断包写成可启动产物。

### P1：把 27.2.1 profile 收敛为 realme 目标

1. 由用户确认是否选用 D83 候选根及其产品身份；确认前不替换正式 profile 或 root-match。
   **2026-12-26 已确认**，设备覆盖见 `33fa991`。
2. `work/unixnu-e0/candidate-d83/identity.json` 记录两份明文 SHA-384 均匹配 BuildManifest；
   同目录 `141-08615-226.fsapfsinfo` 和 `141-09586-233.fsapfsinfo` 的 Volume 1 分别是
   OS `RaveB24B156.D83OS` / `67A26DB8-3EEB-461F-ADB1-98A968E4BA7F`、
   SystemOS `RaveB24B156.D83SystemCryptex` / `A463D200-9507-4331-A640-2DA7B3CCF88C`。
   `root_match_volume_uuid` 须核对所选 OS 卷，不能用容器 UUID 或 SystemOS 卷代替。
3. 通过设备仓库的 `os_overrides`（或按 UniXNU 规则新增设备自有 override）
   修正 `ipsw.product`、ADT product/model/compatible、chip-id/board-id、
   `root_match_volume_uuid`。这些字段必须以目标 IPSW、根镜像或本机采集值
   为准；不能保留 iPhone18,2 的 `2913A3C9-...` 作为实际根。
4. 保留 24B156 的 kernelcache/reference 输入与 roots 集合，逐项确认
   APFS、AMFI、AppleImage4、IOStorageFamily、IOHIDFamily 等在目标根上
   的作用；不凭印象增删 root。由于 `[ipsw].product` 与所下载 IPSW 绑定，本机改为
   D83 的目标 IPSW 后，prelink donor 为 D83 的 24B156 kernelcache（同 build），
   已固定 decompressed SHA-256 `0e727024…` 并按其 AMFI 核对 `early_security_init`；
   reference 与 roots 未增删。
5. 核对 XnuPrelink 是否支持所需的 reference-order 语义。凡使用 `--allow-missing`
   都是诊断构建，即使 missing 清零也不得进入试启动候选。

**出口**：`unixnu status --json` / `build-info.txt` 中板型、架构、24B156
profile 与目标根完全一致；不再混入 diting 的设备身份或 diting 根卷 UUID。
`kernel.json` 的 missing 与资格字段有解释；无 silent fallback。

**进展（2026-12-26 03:07 CST）**：设备仓库 `33fa991` 已落入 D83 产品、ADT、两卷；
首次把 D83 kernelcache 当 donor 的配置在 `51823060854` 的预链接失败，原因是
原生 `__DATA_CONST`（`0x138000`）放不进 D83 collection 起始的空洞（保留段前仅
`0x11b578`；iPhone18,2 为 `0x192230`）。`4a6541f` 已恢复已验证的 iPhone18,2 donor，
保留 D83 身份；工作流 `32cd7bc` 单独获取并固定该 donor。本地 `unixnu status --json`
通过；修复后 `51829152731`（`32cd7bc`）两个 job success，donor 校验 `f6f31ac…`、
profile 断言通过，`verify-unixnu.py` exit 0、严格模式 exit 2，仍为诊断包
（`allow_missing=true`，三项资格字段 false）。loader 的运行时 ADT（含 ios_mode 的
iPhone10,3 / D22AP 身份与 `/arm-io/gic` 节点）不在 P1 的配置范围，见 P2。

### P2：XNU 源码平台基线（单核先通）

1. **ADT / ArmDTPlatform / ArmCpu**：核对 loader 产出的 `/cpus`、
   `/psci`、`/arm-io/gic`、`/chosen/BootArgs`、`/defaults` 与
   `UniXNU-realme-neo7/dts` 和 `ArmDTPlatform` 的读取路径一致。重点是
   CPU affinity、timer frequency、GICD/GICR 基址和中断单元。
2. **16 KiB、arm64e、内存**：保持
   `CONFIG_XNU_ARM64_16K_PAGES=y`、`CONFIG_XNU_ARM_DT_PLATFORM=y`、
   `CONFIG_XNU_ARMCPU=y`、`CONFIG_XNU_NATIVE_ARCH_TIMER=y`；核对
   `payload.adt.owned_memory_size` 与 firmware memory map（16 GiB），
   保留 BL31、crypto_hw、TEE、pstore、framebuffer 等 reserved 边界。
3. **启动与日志**：保留设备补丁 `zzz-boot-progress.patch` 和
   `realme-neo7-ramoops-console.patch` 的正确顺序。控制台写 pmsg
   `0x480f0000 + 0x80000`；诊断只进环，不逐行全量 flush，避免已有
   `yukino_bootlog_flush` 卡死路径。
4. **源码/boot args 一致**：确认 `board.toml` 的 `payload.kernel_args`
   最终只生成一个 `cpus=1`；`prepare.c` 的 `single_cpu` 判定与
   `profile.single_cpu` 一致。八核自检不得改变这个交接约定。
5. 若编译阶段出现缺函数/缺符号，先在 XNU 源码、UniXNU 补丁或配置里
   找根因；不通过给 `fileset-...-symbols.json` 随手加 site 来“修好”。

**静态预查（2026-12-26，未上机、未改代码）**：`realme-neo7_defconfig:18` 启用
`CONFIG_XNU_ARMCPU=y`，`board.toml:30` 选择 `ArmCpu`。`ArmCpu` 的
`mapGic()`（`UniXNU/drivers/ArmCpu/ArmCpu.cpp:519`）只查 `/arm-io/intc`，找不到就
返回 `false`，默认启动路径会失败；但 YukinoXNU 的运行时 ADT 在
`application/xnu/platform.c:29–32` 写的是 `/arm-io/gic`，`application/xnu/kernel_irq.c:30`
也按 `/arm-io/gic` 查找。`ArmCpu.cpp:167,682` 的 `armcpu-skip-gic` 默认关闭，当前
`kernel_args` 未设置。两处是否真的导致交接失败及旧路径是否还能编译，仍需在 P2 按
源码和补丁完整核对后再决定统一哪个节点名；不得盲改全局名称，也不得凭此宣称真机结果。
同一 P2 还需处理 `YukinoXNU/application/include/lk/ios_identity.h` 的
`iPhone10,3` / `D22AP` / chip-id `0x8015` 旧 ios_mode 身份；本轮 P1 未改它。

**出口**：源码补丁对固定 XNU 版本干净应用，CI 生成完整内核。此处只验主机交接约定，
不单独申请试机。待 P3、P4 及全部准入要求满足后，再由用户观察 pmsg 是否越过
`arm_vm_init` 及平台专家初始化。

**进展（2026-12-26 14:32 CST）**：P2 已收口。`c1dbb8e` 按本节改了 loader 侧运行时
ADT、身份、内存与日志窗口（判据与主机证据见 [15](15-P2单核交接与只读根审计.md)）。
CI `51904950220` 两个 job success：kernel job 生成 `host-reference.adt`，image job 用
真实容器回放并 `check_unixnu_adt.py` 比对（75 项、`cpu_count=1`、13 MHz、
`model=iPhone16,1`、`host_replay=true`、`device_tested=false`），见
[13 §13.8](13-UniXNU-XNU-CI.md)。`verify-unixnu.py` exit 0、`--require-qualified` exit 2；
missing/stubbed 未变，仍为诊断包。P4 资格门仍阻断。

### P3：存储与根卷（用 XNU 源码/驱动适配，不靠桩）

1. 以同 SoC 的 `UniXNU-rothko/drivers/NativeMtkUfs` 为**参考实现**，
   先审计它在本机需要的 UFS 控制器/PHY/时钟/SMMU/GPT 窗口，不直接复制
   板级常量。当前 realme 板 `CONFIG_XNU_NATIVE_UFS` 未启用，`NativeMtkUfs`
   也尚未选入。
2. 对照 `/root/XNU/本机源码/解压/ufs`、`dts/live.dts` 的
   `ufs@112b0000`、现有 `xnu` 分区和 `porting.toml` storage 区，确定
   read-only OS 窗口；第一阶段不发布 Data/Log 写窗口。
3. 把驱动源码（或 device 补丁）固定到设备仓库，按 UniXNU
   “驱动开发”把目标文件进归档、加入 `[kernel] archives`，并设置
   `CONFIG_XNU_EXTRA_LD_ARCHIVES`/`CONFIG_XNU_NATIVE_UFS`。同时核对
   root-match UUID 与 `native-ufs-root` 命令行是否需要按所选 OS ABI 注入。
4. 先在主机检查归档符号、GOT/ABI 和有界队列逻辑，再跑 CI；没有真机
   证据前不声称 UFS 已初始化、根卷已挂载。

**进展（2026-12-26）**：主机审计完成（[16](16-P3只读根主机审计.md)、
`work/unixnu-e0/p3/audit.json`，22 项 PASS）；MT6989 常量（UFSHCI、PHY、topckgen、
ufscfg_ao/pdn、门控掩码、SiP 号）与 rothko 一致；板级差异为分区名 `xnu`、
LBA 102871040..124891127、清单无 `Data`、OS 窗口 `[119722240, 122313984)`。
源码已落地并提交（`df34f5d` → `0ce3f35` → `bc063e9`），CI `51952639834` 两 job success：
`NativeMtkUfs` 经 `scripts/build-native-mtk-ufs.py` 以 `-Werror` 编译、
`CONFIG_XNU_EXTRA_LD_ARCHIVES` 的 `-force_load` 链接进诊断内核，人格补丁写入
`iokit/KernelConfigTables.cpp`；`kernel.macho` 94,142,464 B `bc24b47d…`，含
`NativeMtkUfs` 人格字符串、`_ZN12NativeMtkUfs` 符号与 `REALME-P3` 日志串；missing 11/18、
stubbed 24/184、`allow_missing=true`、`loadable`/`runtime_qualified=false` 与 P2 相同；
主机 `replay.sh 51952639834` exit 0（详见 16 §8–§10、13 §13.9）。
`CONFIG_XNU_NATIVE_UFS` 仍不设：`484b8a6` 打开它会要求 `libShengUfs.a`，故走设备侧补丁 +
`CONFIG_XNU_EXTRA_LD_ARCHIVES` 路线（16 §5）；这与下方“出口”里写的
`CONFIG_XNU_NATIVE_UFS=y` 不一致，需在进入 P4 前由项目侧确认以哪条为准。
真机验证（UFS 初始化、只读根挂载）仍不能在本轮声称。

**出口**：存储驱动是固定源码并可重复构建；配置中 `CONFIG_XNU_NATIVE_UFS=y`；
内核/固件构建没有靠 missing 或软桩绕开存储；仍须通过 P4 资格门。

### P4：prelink 闭合与用户态启动

**固定版本限制**：`run.log:284` 确认首轮使用 XnuPrelink `c9082c9`。
`UniXNU/kits/XnuPrelink/fileset_emit.py:753` 按 missing 计算 `mapping_complete`，
却把 `runtime_qualified`、`loadable` 固定为 `False`。须独立查证受支持的运行资格流程，
固定其来源、版本与验证记录。未证实前保持阻断，不手改回执或发射器布尔值，不以清零 missing 代替资格。

1. 使用实际编译的 XNU、匹配的 `XnuPrelink` 版本、正确的 OS profile
   reference 运行 prelink；将 missing、stubbed、reviewed 绑定分账。
2. reviewed 表只在“原始 kernelcache 符号与源码符号已证明同一函数”时
   增加，保留来源与核对记录；不得为消除报错加入纯软桩。
3. 门禁：`allow_missing=false`，`mapping_complete=true`、`loadable=true`、
   `runtime_qualified=true`；missing 为 0，stubbed 逐条审计，启动路径不得有未解释的桩。
   当前 `--require-qualified` 还要求 stubbed 为空。boot-v4 反解内核须与独立内核包
   逐字节一致且 SHA-256 相同，参数一致；严格校验通过也不代替其他门槛和用户确认。
4. 真机阶段按顺序要：XNU 进入 → `ArmDTPlatform`/`ArmCpu` 初始化 →
   存储与 IOMedia → APFS 只读根 → launchd → SystemOS。每一步以日志/
   pmsg 证据记入 `porting.toml`；没有证据的部分保持“未验证”。

**出口**：得到可复核的内核 + 镜像 + 真机日志链；只有出现 launchd 与
SystemOS 的真机证据，才把对应状态写为设备验证。

### P5：八核 SMP 与外设（单核用户态之后）

1. 单核用户态基线达成后，才把 XNU 的 `/cpus`、PSCI CPU_ON、GIC
   redistributor、每 CPU 定时器和二级核心启动路径改成源码实现；loader
   的八核自检保持独立，删除 `single_cpu` / `cpus=1` 限制须与 XNU
   源码提交一起验证。
2. 先以 PSCI 返回、CPU 进入 EL1、IPI/定时器计数和 8/8 在线为判据；未
   出这一步前不把 `XNU_CPU_COUNT` 从 1 提高到 8。
3. 显示、输入、PMIC/电池、USB、GPU、网络等按 UniXNU 对应组件文档
   逐个新增源码适配与门禁；不以“原生 Android 能开机”替代 XNU 驱动
   验证。

## 5. 验证矩阵（每一层分开记账）

| 层 | 必须检查 | 证据位置 |
|---|---|---|
| 源码 | 固定 XNU/UniXNU/设备提交；补丁 `git apply --check`；无未提交依赖 | `build-info.txt`、CI 日志 |
| 构建 | `page_size=16384`、arm64e `MH_FILESET`、`kernel.macho`/回执哈希一致 | `kernel.json`、CI artifact |
| prelink | missing/stubbed 按组件、地址与引用处分账；核对 `allow_missing`、`mapping_complete`、`loadable`、`runtime_qualified` 和资格来源 | `kernel.json`、`verification.json`、资格流程记录 |
| 打包 | boot-v4 header、LZ4/`YKCOL001`/LZMA 反解、容器内核与内核 job 字节一致 | `RE6022L1-lk-boot-v4-unixnu.json` 等 |
| 设备 | 用户 `fastboot boot` 后的 pmsg、panic、驱动阶段、根挂载、launchd | 设备日志与哈希 |

任何一层没有证据，后续结论不升级；“编译通过”“镜像打出来了”都不等于
可启动。

## 6. 边界与风险

- 不改 `boot-stock.img`；不刷 `boot_a`；不写 UFS；首次试启动只由用户
  执行 `fastboot boot`。
- 不使用 rothko 的 8 GiB owned-memory、显示层地址或固件路径；同 SoC
  只用来查接口和源码。
- 不把 v234 LK 路的 `YukinoPlatformExpert`、279-site fixture 或旧
  `collection.img` 导入当前 UniXNU + 16 KiB 路线。
- 当前最危险的错误是“为了让 `loadable` 变真而加桩/加绑定”。每个
  reviewed 项必须有原始二进制、源码或设备证据。
- LLVM 缓存只影响主机工具（`llvm-objcopy`、`llvm-nm` 等），不能据此
  认为 XNU 的编译器或 OS ABI 已变；XNU 仍由所选 Xcode 的 Apple clang
  编译。

## 7. 下一步操作顺序

1. 按 [13](13-UniXNU-XNU-CI.md) 分轮复核 E0 证据；查明受支持的资格流程与固定版本限制。
2. 与用户确认目标根镜像（候选为 iPhone16,1 24B156）和产品身份；只确认
   后才改 profile/root-match。
3. 审计并定义 `ArmDTPlatform`/`ArmCpu` 需要的运行时 ADT，建立 DTS 与
   loader ADT 的对照检查。
4. 准备 `NativeMtkUfs` 的 realme 只读窗口方案，先源码/主机验证，再进入 CI。
5. E1–E3 全绿前不申请试机，不用主机结果代替真机日志。若资格流程或首次取证的前置条件
   尚无可验证路径，保持阻断并向用户说明；任何阶段失败都回到对应源码/配置层处理。

## 8. 相关文件

- 当前 CI 与输入：[13-UniXNU-XNU-CI.md](13-UniXNU-XNU-CI.md)
- 当前轮与下一步：[04-当前任务.md](04-当前任务.md)、
  [07-下一轮提示词.md](07-下一轮提示词.md)
- 历史 v234 回退与用户态判据：[11-iOS27用户态计划.md](11-iOS27用户态计划.md)
- 证据索引：[12-文件与证据索引.md](12-文件与证据索引.md)
- UniXNU 官方规则：`UniXNU/docs/zh/porting/device-repository.md`、
  `driver-development.md`、`platform.md`、`ufs.md`
