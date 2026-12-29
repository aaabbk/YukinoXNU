# 18 真机首启与中断 ADT 修复（2026-12-28）

> 对象：严格 CI `52210372950` 产出的
> `RE6022L1-lk-boot-v4-unixnu.img`（67,108,864 B
> `67f20e35…`，`device_ref=4aee11b`、`yukino_ref=dc644e9`）。
> 用户执行 `fastboot boot` 后导出的 pmsg（`pmsg-ramoops-0.txt`），XNU 段 7,689 B。
> **状态：首次真机进入 XNU；在 IOKit IODT 中断映射处 data abort；修复已落源码并过主机回放，
> 新 CI 待跑；`device_tested` 仍只记本次首启，修复后的镜像未上机。**

## 1. 真机首启结果（严格预链接镜像）

pmsg 中 `=== REALME NEO7 XNU boot (UniXNU ramoops) ===` 之后：

- `kprintf initialized`、`initialize_screen: b=FE4C7000 ...`；
- `pe_arm_init_interrupts` 日志：
  `pe_arm_map_interrupt_controller: soc_phys: 0xc000000` →
  `failed to find the interrupt-controller.` → `pe_arm_init_debug` 报
  `failed to find cpu-debug-interface`；
- `Darwin Kernel Version 25.5.0: Mon Dec 28 02:57:11 UTC 2026; runner:ios-obj/DEVELOPMENT_ARM64_BCM2837`
  （严格内核构建时间 02:57 UTC，早于 03:29 镜像打包，属同一 run）；
- `pmap_startup`、`vm_page_bootstrap`、zone/VM 初始化完成；`sched_init`、firehose、
  KDP 初始化完成；
- `corecrypto_kext_start`：全部 FIPS POST 项 `PASSED`（35 ms），
  `corecrypto_kext_start completed successfully`；
- **没有 `_unixnu_fileset_unmapped` 调用**、无 missing/stub 触发，证明严格预链接
  （0 missing / 0 stubbed）的内核集合已能实际进入 XNU 并走到 IOKit 初始化；
- 随后 panic：
  ```
  panic(cpu 0 caller 0xfffffff00b484d68): Kernel data abort. at pc 0xfffffff00b2e1a94,
  lr 0x43eb2ff00b2df308 (saved state: 0xfffffff8d5b47880)
  ...
  x0: 0x0  x1: 0xfffffff3ffe284e0  x2: 0xfffffff8d5b47cbc ...
  pc: 0xfffffff00b2e1a94  esr: 0x0000000096000005  far: 0x0
  ```

## 2. 地址换算与根因

按 `kernel.json` 的 `segment_layout`（`__TEXT_EXEC old 0xfffffff0072d8000 →
new 0xfffffff00ab64000`）换算到 native 内核并查符号：

| 日志地址 | native 地址 | 符号 |
|---|---|---|
| `pc 0xfffffff00b2e1a94` | `0xfffffff007a55a94` | `IODTGetICellCounts+0x34` |
| `lr 0xfffffff00b2df308` | `0xfffffff007a53308` | `IODTMapInterruptsSharing+0x3e0` |

`IODTGetICellCounts(regEntry, ...)` 的 `regEntry` 为 NULL（x0=0），
`GetUInt32`/`getProperty` 读空指针 → `esr 0x96000005`、`far 0`。

调用链（XNU 12377 源码）：
- `IODeviceTreeSupport.cpp:559 IODTFindInterruptParent`：
  节点有 `interrupt-parent` 时用 `FindPHandle(phandle)`；`FindPHandle` 只在
  `AddPHandle()` 填充的 `gIODTPHandles` 里找，而 `AddPHandle()` 读取的属性名是
  **`AAPL,phandle`**（`IODeviceTreeSupport.cpp:160-161, 507-513`），不是 FDT 的
  `phandle`；
- loader（`application/xnu/platform.c`）只写了 `phandle=1`、`interrupt-parent=1`，
  没有 `AAPL,phandle` → `gIODTPHandles` 为空 → `FindPHandle(1)` 返回 NULL →
  `IODTGetICellCounts(NULL)` data abort；
- 同一 ADT 的 `interrupt-controller` 写的是空属性，而
  `pe_arm_map_interrupt_controller()` 用
  `SecureDTFindEntry("interrupt-controller", "master")`（`pe_identify_machine.c:206`）
  按字符串值 `"master"` 查找 → 早期 `failed to find the interrupt-controller`。
- 同 SoC/同版本的 UniXNU 设备记录也记录了相同现象：
  `docs/devices/marble-milacy.md:48,139`、`gtaxllte.md:56`、`venus.md:195`、
  `kebab-stevedang67889.md:141,198`（`AAPL,phandle` 与
  `arm-io/gic interrupt-controller master`）。

## 3. 修复（2026-12-28）

`application/xnu/platform.c`（`LK_UNIXNU_D83` 分支）：
- `intc` 的 `interrupt-controller` 由空属性改为字符串 `"master\0"`；
- 在 `phandle=1` 旁增加同值 `AAPL,phandle=1`，保留 `interrupt-parent=1`、
  `#interrupt-cells=4`、`interrupts={1,9,4,0}` 与 `reg/redistributor-stride`；
- `/arm-io/gic` 别名不变（仍只有 `name`+`reg`，`pe_init_fiq` 使用 4×u64 reg）。

`build/tests/check_unixnu_adt.py`：
- 参考 ADT（UniXNU `devicetree.py` 从 `mt6989.dtsi` 生成）把 `interrupt-controller`
  编码为空 flag，主机比对对 `/arm-io/intc interrupt-controller` 改判
  `b"master\0"`；
- 新增断言 `/arm-io/intc AAPL,phandle == phandle`。

主机回放（同一 `container.bin` 与 `host-reference.adt`）：
- `bash build/tests/unixnu-handoff.sh <container> /tmp/host_fix.adt` →
  `Host replay ... ADT=14576 bytes`（修复前 14528 B）；
- `check_unixnu_adt.py` 通过：`host_replay=true`、`reference_properties=76`、
  `cpu_count=1`、`timebase_hz=13000000`、`model=iPhone16,1`；
- 解码 `/arm-io/intc`：`interrupt-controller=b"master\0"`、`phandle=1`、
  `AAPL,phandle=1`。

## 4. 未决

- 修复后的镜像需要新 CI（`mt6989-smp` 推送 `application/**` 自动触发）与用户
  `fastboot boot` 复测；不得把本节主机回放当作真机通过。
- `pe_arm_map_interrupt_controller` 仍会因 ADT 无 `device_type="timer"` 节点报
  `failed to find the timer`（arm64 路径 `pe_arm_init_timer` 的 `tbd_funcs` 为空，
  `ml_init_timebase` 仅记录空回调；未新增定时器节点以免映射未经验证的 MMIO）。
- 真机下一次启动重点观察：是否越过 IOKit DT 映射、`PE_init_cpu/pe_init_fiq` 是否
  找到 `/arm-io/gic` 并配置 PPI 27、`ArmDTPlatform/ArmCpu` 平台专家启动、
  `NativeMtkUfs` 发布 `IOMedia` 与 APFS 只读根。
