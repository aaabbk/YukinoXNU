# RE6022L1 / XNU Loader 项目文档

本目录记录 realme Neo7（RMX5060）上移植 YukinoXNU 引导器的完整背景、已经验证的硬件事实、
逐轮修复过程与当前待办。

**写作原则**：每一条结论都必须能指回证据（源码文件、设备树节点、寄存器快照、pstore 日志、
原厂二进制反编译）。没有证据的推测一律标注「未验证」。

## 当前入口：定位 24B156 在 AppleImage4 输出之后的启动进度

- [当前任务](04-当前任务.md) · [下一轮提示词](07-下一轮提示词.md) · [文件与证据索引](12-文件与证据索引.md)
- **A2 已发布，尚未真机验证**：[CI `52630863894`](https://github.com/aaabbk/YukinoXNU/actions/runs/52630863894)，
  设备 `ed0c870d`，[镜像 `8a058d4f…` 与资格回执](04-当前任务.md#复测镜像与来源)。先由用户授权并临时启动，
  按 [A2 判读表](07-下一轮提示词.md#2-本轮交接步骤) 区分日志收尾、`dvdi` 读取、服务等待及探针早退。不重跑 CI。
- **最后一次真机证据是 A，不是 A2**：[12-29 22:23:30 UTC 的 pmsg](03-修复过程.md#neo7-markers-a) 为 10,086 B，
  XNU 段 110 行。`pdmg` 与 `cptx` 间的 `R+ → Rf → R-` 证明这次随机数调用返回；仍以 `cptx` 错误 2 收尾，
  未见 `D±` 或 `K-`。未证实 NativeAES 注册、UFS 探测、挂根或 panic，用户态四项均未验收。
- [两个 AppleImage4 启动入口](03-修复过程.md#neo7-image4-start) · [v226 的修复为何没进入新线](03-修复过程.md#neo7-aes-history) ·
  [参考仓对照](09-UniXNU-参考索引.md#neo7-24b156-compare) · [SHLOG001 开窗条件](10-UniXNU日志方法.md#neo7-shlog001) ·
  [UFS 与 SystemOS 缺口](16-P3只读根主机审计.md#neo7-ufs-compared)

## 历史：真机首次进入 XNU 与中断 ADT 修复（2026-12-28）

- **真机首启（严格镜像 `67f20e35…`）**：pmsg 显示 XNU 进入、VM/sched/KDP 初始化、
  `corecrypto_kext_start` 全项 PASS（35 ms），无 `_unixnu_fileset_unmapped` 调用；
  随后 `Kernel data abort`，`pc=0xfffffff00b2e1a94`（`IODTGetICellCounts+0x34`）、
  `lr=0xfffffff00b2df308`（`IODTMapInterruptsSharing+0x3e0`），`x0=0`、`far=0`。
  见 [03 · 首启日志与地址换算](03-修复过程.md#first-boot-adt)。
- **根因**：XNU IODT 以 `AAPL,phandle` 建 phandle 表，loader 只写 `phandle` →
  `FindPHandle(1)==NULL` → `IODTGetICellCounts(NULL)`；同时
  `pe_arm_map_interrupt_controller` 要求 `interrupt-controller="master"`，loader 写的是
  空属性（日志 `failed to find the interrupt-controller`）。
- **修复（主机回放通过）**：`application/xnu/platform.c` 的 D83 ADT 改为
  `interrupt-controller="master"` 并补 `AAPL,phandle=1`；
  `build/tests/check_unixnu_adt.py` 按同口径比对（76 项、ADT 14,576 B、`host_replay=true`）。
  这次回放不能证明已进用户态。后续见 [03 · 早期 IRQ、屏幕日志与落盘](03-修复过程.md#early-irq-and-bootlog)。

## 历史：P4 严格 CI 成功，生成首启镜像 `67f20e35…`（2026-12-28）

- 方向不变：引导器 YukinoXNU + XNU 内核由 UniXNU 源码构建；目标 iOS 27.2.1 / 24B156、
  iPhone16,1 / d83ap，唯一 `cpus=1`。
- **P4 闭合（主机验证，`device_tested=false`）**：用 donor `f6f31ac…` 与 CI `51973226273`
  的 native/reference 重跑 matcher（`17021/21843` 函数、`1315` 数据、reviewed
  `118` 函数 + `10` 数据）并跑**严格** `emit_prelink`（不带 `--allow-missing`）：
  `missing={}`、`stubbed={}`、`allow_missing=false`、`mapping_complete=true`、
  `candidate_written=true`，候选 `94,142,464 B`
  `19f9ff87…`。见 [17](17-P4严格闭合与资格门.md)。
- **资格口径**：上游 XnuPrelink `fileset_emit.py:753` 固定把 `loadable`、
  `runtime_qualified` 写为 false；同 24B156 的 diting 仓库采用受支持完成口径
  （`allow_missing is False`、`mapping_complete is True`、`candidate_written is True`、
  0 missing / 0 stubbed，并注明静态 `loadable: False` 语义）。本仓库未改发射器布尔值、
  未加软桩、未改回执，只把 CI/校验门禁对齐该口径。
- 设备仓库 `4aee11b`：`kits/XnuPrelink/fixtures/fileset-24B156-symbols.json` 补 9 个函数 +
  10 个数据身份（含新增 `IOService::SetProperties_Invoke` 与 4 个 `metaClass` 常量、2 个
  IOService 键）；`board.toml` 的 24B156 `extra_args` 去掉 `--allow-missing`。
- YukinoXNU `mt6989-smp` `aeafd4d`：工作流强制严格门禁（0 missing/0 stubbed、
  `mapping_complete=true`、`allow_missing=false`），产物改名去掉 `-diagnostic`，
  image job 用 `verify-unixnu.py --require-qualified`；`build-info.txt` 写
  `diagnostic_only=false`、`prelink_gate=strict-complete`。
- **严格 CI `52210372950`（push `dc644e9`）两 job success**：`device_ref=4aee11b`、
  `diagnostic_only=false`、`prelink_gate=strict-complete`；`kernel.macho` 94,142,464 B
  `6e45560d…`；`RE6022L1-lk-boot-v4-unixnu.img` 67,108,864 B
  `67f20e358eef3e9ff172b391898d682a27a591db68e70301d941da411450f1b7`；
  `verification.json` blockers `[]`，主机 `verify-unixnu.py --require-qualified` exit 0。
- 该镜像随后由用户执行 `fastboot boot`（**未刷分区**），结果见[真机首启记录](03-修复过程.md#first-boot-adt)。

## 历史状态（2026-12-22，v229 绑定 OSCompareAndSwap64）

- 当时镜像：`/mnt/DSH-GO/XNU/XNU-boot-v229.img`，67,108,864 B，sha256
  `6ad2b08990a71ec790b8770204e37c84822d9b67a28730747c22bb2c866d6e51`
  （`IMAGE OK`）。v228 镜像已从发布目录删除，`boot-stock.img` 未动
  （`281aaa520d9008a1f82da7ee0a3fb0d546f27b05c39e285796015d98f2665b48`）。
- 内核仍是 **non-LTO xnu-12377**（arm64e）；v229 直接沿用 v227/v228 的
  CI 内核（源码提交
  `44445483e2edaf85d75ed96bf88ab4c7a9455544`，包含
  `YukinoPlatformExpert::excludeList()` 发布 `/defaults` 的改动）。
  本版没有重新编译内核或 lk，只给 fixture 加一条 reviewed function 并
  本地重折、打包。
- 已经打通到：LK → XNU bootstrap → 真实 kext start → IOMedia → APFS
  `nx_mount`/rootvnode → `load_init_program` → launchd 与 dyld 的 exec
  全链路 → launchd 查询 AppleImage4 ignition blob → 继续到 shared_region
  → AppleImage4 personality 匹配与 IOService 启动（v228）。
- **v228 上机**（`输出/日志/xnu-boot-20261222-233518.log`，1,306 行、
  72,694 B）：AES 段保持成功；AppleImage4 已注册类并走到
  `is now started`；第 841 行 `YU site=0xfffffff008fc9e98`，第 1306 行
  `PANIC: multiple expert finalizations`。根因：`kmod_expert_finalize`
  的一次性 CAS64 目标 `0xfffffe000b264d24` 未配对，软桩返回 0。
- **v229 修法**：fixture 只加
  `0xfffffe000b264d24 -> _OSCompareAndSwap64`（reviewed function）一条，
  278 sites / 335 functions / 31 data。pairing 新增 1 条；`stubbed`
  505/321 → 503/320；`missing` 55/55、data 279、personalities 不变。
  `collection.img` 相对 v228 只改 8 B：AppleARMWatchdogTimer 与
  AppleImage4 两个 GOT 槽的目标改为平移后的 `_OSCompareAndSwap64`。
- 当时的 v229 判据：先确认 0x8fc9e98 的 YU 消失、AES 段仍相同 →
  等 AppleImage4 自己的 `YW wait(18446744073709551615)` 并返回 NativeAES →
  `YG open`/`YG handoff` → launchd `YG wait out` → `YS opaque`。
  未出现 `YS opaque` 前不能声称 gate 放行或进入用户态。

## 目录

| 文件 | 内容 |
|---|---|
| [01-背景与目标.md](01-背景与目标.md) | 项目是什么、设备是什么、要做到哪一步 |
| [02-硬件与固件事实.md](02-硬件与固件事实.md) | 已证实的地址、寄存器、分区、面板、存储 |
| [03-修复过程.md](03-修复过程.md) | 逐轮证据和修复：[真机首启与中断 ADT](03-修复过程.md#first-boot-adt) · [早期 IRQ、屏幕日志与落盘](03-修复过程.md#early-irq-and-bootlog) |
| [04-当前任务.md](04-当前任务.md) | 当前状态和下一步验收判据 |
| [05-构建刷机与取证.md](05-构建刷机与取证.md) | CI 构建与主机只读复核，附历史刷机和取证步骤 |
| [06-XNU移植路线.md](06-XNU移植路线.md) | XNU 侧的分阶段移植计划、平台差异 |
| [07-下一轮提示词.md](07-下一轮提示词.md) | **开新会话用的完整交接提示词** |
| [08-iOS27-LK可行性.md](08-iOS27-LK可行性.md) | iOS 27 路线可行性论证 |
| [09-UniXNU-参考索引.md](09-UniXNU-参考索引.md) | UniXNU 仓库地图 |
| [10-UniXNU日志方法.md](10-UniXNU日志方法.md) | UniXNU 的日志保存方法 |
| [11-iOS27用户态计划.md](11-iOS27用户态计划.md) | 总计划：里程碑、缺口、风险、下一步 |
| [12-文件与证据索引.md](12-文件与证据索引.md) | **动手前先查这里**：证据文件路径索引 |
| [13-UniXNU-XNU-CI.md](13-UniXNU-XNU-CI.md) | UniXNU 编 XNU、YukinoXNU 封装：各轮证据、资格限制与候选卷 |
| [14-XNU源码适配计划.md](14-XNU源码适配计划.md) | 从当前 CI 基线到板型/根卷、源码平台、存储、prelink 与单核试启动的分阶段计划（2026-12-26） |
| [15-P2单核交接与只读根审计.md](15-P2单核交接与只读根审计.md) | P2 单核交接判据、主机回放、P3 只读根审计与 P4 阻断（2026-12-26） |
| [16-P3只读根主机审计.md](16-P3只读根主机审计.md) | P3 主机审计：MT6989 常量对照、realme 板级差异、实施清单与 UniXNU 接入约束（2026-12-26） |
| [17-P4严格闭合与资格门.md](17-P4严格闭合与资格门.md) | P4 主机严格预链接 0/0、19 个残差身份证据、diting 同版本资格口径与 CI 门禁改造（2026-12-28） |
| `UniXNU计划/`（仓库外） | 历史 UEFI 路线（2026-12-23），非当前入口 |
| `归档/`（仓库外） | 已作废内容的存放处 |

## 硬规矩（安全第一，禁止瞎猜）

1. **安全第一**：这是用户每天用的手机。会碰物理地址的探测先查
   [12-文件与证据索引.md](12-文件与证据索引.md) 的 `/reserved-memory`；
   BL31 `0x48800000`、crypto_hw `0x48401000`、TEE `0x70000000`、
   pstore `0x48090000` 一读就被 EL3 复位。`boot-stock.img` 永不碰。
2. **不猜**：每条结论指回源码行号 / DTS / 寄存器 / 日志字节 / Ghidra 结果；
   指不到就写「未验证」，然后去查。写操作必须能读回验证。
3. **本机硬件按本机原厂源码**：`本机源码/解压/` 是 RMX5060 的 vendor 源码；
   寄存器偏移、写 key、位定义、时序、上限都以它为准，不许凭别的平台推导。
4. **反汇编/反编译用 Ghidra**（`work/ghidra-decompile.sh`），不用裸反汇编下结论。
5. **可复用的东西不放 `/tmp`**：脚本、暂存树、下载目录放 `/root/XNU/work/`。
6. **只走 CI 编源码**；改动 fixture 或打包可本地做。构建前看 `df -h /`。
7. **看不到设备**：刷机、看屏、拔插由用户做；一轮一镜像，先写判据再动手。
8. **改动/提交/推送前先汇报**；不重写/不改上游提交。
9. **XNU 和用户态问题，修复前先读 UniXNU/fuxi 文档中与本问题相关的部分，再完整对照其源码、补丁序列、调用链和构建接入**：先查 `UniXNU`、`UniXNU-fuxi-iOS27`、
   `UniXNU-rothko` 的 docs/scripts/drivers/package/patches；不得只看片段或
   单个调用点，逐条列出与本项目
   的差异后再动手。例如 Image4 的
   `waitForMatchingService("IOAESAccelerator")` 无超时等待和 SoftwareAES（NativeAES）
   解法在 `UniXNU/scripts/check-image4-service-checkpoints.py`、
   `UniXNU-rothko/drivers/NativeAES/`、`UniXNU-fuxi-iOS27/package/SoftwareAesProbe.cpp`。
10. **日志 flush 老坑（红线）**：探针/kext 的逐行日志绝不能调用
    `yukino_bootlog_flush()`，也不要在攒了大量日志后一次性全量 flush；
    v169/v170 的存储探针与早期 `OSKextVLog` 都因此卡死。新诊断只用
    `printf`/`yukino_bootlog_printf` 入环，必须推进落盘时只用
    `yukino_bootlog_flush_throttled()`（与 `OSKextVLog` 相同）；节流会落后
    几行，最后一行不能当作精确 PC。详见 [05 §5.0 第 7 条](05-构建刷机与取证.md#50-工作节奏硬性约定)。

## 历史：v229 刷机和读日志（本轮不执行）

```sh
# 刷 v229（用户在 Android 开机状态执行）
su -c 'IMG=/storage/emulated/0/Download/DSH-Go/XNU/XNU-boot-v229.img CONFIRM=1 \
       sh /mnt/Droidspaces/Ubuntu-24.04/root/XNU/输出/flash-boot.sh'

# 回滚原厂 boot
su -c 'IMG=/storage/emulated/0/Download/DSH-Go/XNU/boot-stock.img CONFIRM=1 \
       sh /mnt/Droidspaces/Ubuntu-24.04/root/XNU/输出/flash-boot.sh'

# 先只读探针，再读日志
su -c 'sh /mnt/Droidspaces/Ubuntu-24.04/root/XNU/输出/probe-xnu-log.sh'
su -c 'sh /mnt/Droidspaces/Ubuntu-24.04/root/XNU/输出/read-xnu-log.sh'
```

**注意**：手机上的脚本可能是旧拷贝；MT 管理器的 shell 是 32 位算术，块号在脚本里
直接写字面量；header 的 `cursor` 只记真实文本，读端要按“读够块数再丢空行”处理，
不能按 `ceil(cursor/4096)` 算块数（v58 起已踩过）。
