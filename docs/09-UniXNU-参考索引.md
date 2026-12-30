# 09 UniXNU 参考索引（修 bug 第一步）

**规矩（2026-12-09 定）**：以后再修任何 bug，**第一步先翻 UniXNU 的仓库**，
确认有没有人已经踩过、已经修过。翻完再决定自己写，不许一上来就发明。

本文档是"翻哪里"的地图，不是结论集。结论要回到原文和行号。

> **24B156 当前对照**：先看 [§9](#neo7-24b156-compare)、[A2 交接](07-下一轮提示词.md#2-本轮交接步骤)。
> 下文早期版本号和网络状态是历史快照；§8 的 v2xx 为 24A446，不是当前上机计划。

---

## 1. 仓库在哪，哪份是新的

| 路径 | 状态 | 用途 |
| --- | --- | --- |
| `/root/XNU/UniXNU` | 早期 `0ae5817`；本地对照 `ef97191f`，A2 CI 固定 `484b8a6` | **主参考**，官方文档 + 脚本都在这里 |
| `/root/XNU/UniXNU-diting` | `54b7cd5` | 同版 24B156 的 profile、NativeAES、存储和挂载补丁；不能套其板级参数 |
| `/root/XNU/unixnu-src` | `main` @ `f383c9f`（旧） | 早期抄代码用的，已过时，只作对照 |
| `/root/XNU/UniXNU-rothko` | `d5808a2`，`woaphone/UniXNU-rothko` | **同 SoC 参考**，MT6989，见第 3 节 |

早期 `git fetch` 曾报 GnuTLS recv error -110，当时以本地 clone 为准。新一轮按
[07 铁律 13](07-下一轮提示词.md#1-铁律) 核实各仓库和实际构建版本，不拿参考仓最新 HEAD 代替 CI 输入。

---

## 2. 文档地图（按问题找）

根目录 `docs/`，全部是 markdown，可以直接 `read`。

| 想知道 | 看这个 |
| --- | --- |
| 早期启动该按什么顺序验、每阶段怎么判定 | `docs/porting/bring-up.md`（S1 UEFI → S7 userland） |
| 没串口怎么抓 panic、色条、entry-probe 复位 | `docs/guide/debugging.md` |
| boot args 的长度上限、常用开关 | `docs/xnu/boot-arguments.md` |
| 有哪些 XNU 补丁、各干什么 | `docs/xnu/patch-reference.md` |
| 4 KiB 页表 | `docs/xnu/four-k-page-tables.md` |
| arm64e / PAC / chained fixups 谁签名 | `docs/porting/arm64e.md` |
| 预链接（fileset、chained fixups 重建） | `docs/concepts/prelink.md`、`docs/drivers/xnu-prelink.md` |
| 引导链分工（UEFI / UniXNU / DarwinBoot） | `docs/concepts/boot-chain.md`、`docs/drivers/darwin-boot.md` |
| 某台真机的完整踩坑史 | `docs/devices/<设备>.md`（`rothko`、`fuxi-*`、`dby-w09`、`kebab-*`…） |
| 机器可读的端口记录 | `docs/.vitepress/device-records/<设备>.toml` |
| 中文版 | `docs/zh/`（内容与英文同步，措辞有时更细） |
| 脚本本体 | `scripts/`（`patch-xnu-entry-probe.py`、`xnu-panic-screen.c`、`unixnu/devicetree.py`） |

**检索模板**（在本机直接跑）：

```sh
cd /root/XNU/UniXNU
grep -rn "<符号或报错串>" --include=*.md --include=*.c --include=*.py --include=*.patch .
grep -rli "mediatek\|mt6989" docs/          # 先找有没有同 SoC
```

---

## 3. 同 SoC 参考：rothko（MT6989）

**`rothko` = Redmi K70 Ultra，MediaTek Dimensity 9300 = MT6989，与 realme Neo7 同 SoC。**
已跑到激活页（UFS HS-G5 读根、CMD 屏主动推帧、八核 SMP）。它是 UEFI + iOS 17.7.11(arm64)
路线，不是我们的 LK + iOS 27(arm64e)，但 SoC 级事实可以直接搬。

| 东西 | 位置 |
| --- | --- |
| 端口记录 | `docs/devices/rothko.md`（`UniXNU/docs/`） |
| 板级描述 | `UniXNU-rothko/dts/rothko.dts`（引用 `mt6989.dtsi`） |
| 共享 SoC 资源 | `unixnu.lock` 里 `[source."mt6989"] commit = 1e38ac7b…` |
| XNU 侧补丁序列 | `UniXNU-rothko/patches/xnu/series`（18 个） |
| 他们改的 XNU | `git@github.com:woaphone/xnu-mtk.git`，branch `rothko` |

补丁里对我们最相关的几条：

| 补丁 | 内容 | 对应我们的关 |
| --- | --- | --- |
| `0008-rothko-push-console-frames-to-the-command-mode-DSI-p` | **XNU 侧 CMD 屏推帧**（见 3.1） | `stage 14` / `0x1f` 之后屏幕无输出 |
| `0009-rothko-map-the-framebuffer-layers-from-kernel_map-un` | 从 `kernel_map` 映射 framebuffer 层 | 同上 |
| `0012-rothko-submit-compositor-CMD-frames-and-record-fatal` | 合成器 CMD 帧 + 致命记录 | 用户态显示 |
| `0007-rothko-restore-exit-boot-services-GIC-state-before-C` | ExitBootServices 后恢复 GIC | 中断不通 |
| `0010` / `0011` | 内核看门狗接管 / 有界喂狗 | 20 s 看门狗 |
| `0006-rothko-capture-numeric-ARM64-exception-state-before-` | 异常态数字化 | 静默崩溃 |
| `0001` … `0005` | 早期 beacon / ramoops pmsg / pmsg 导出 / bootstrap 追踪 | **日志通道** |

### 3.1 MT6989 命令模式 DSI 推帧配方（设备实测，`0008` 补丁注释原文）

```text
The panel is a command-mode DSI panel: pixels written to DRAM reach the glass
only when a frame is pushed.
  push: MUTEX_EN(id 0) = 1 at 0x14001020, 0x14201020, 0x14401020,
        then DSI_START 0x1420A000 = 0, = 1.  No completion wait (as UEFI).
```

即：三个 MUTEX 组的 `+0x20` 写 1 拉闸，然后 DSI0 `0x000` 写 0 再写 1 起帧，
**不等待完成**（UEFI 也不等）。每一步之间 `dsb sy`。

他们的具体做法（`osfmk/console/video_console.c` 里加的东西）：

- `vcputc_options()` 里置 dirty 标志；
- `thread_call` 每 `k70u-dsi-ms`（默认 1000 ms）检查 dirty，脏了就推一帧；
- 推之前把 L0（控制台帧缓冲，`vinfo.v_physaddr`）整屏复制到 L1（覆盖面有两层在扫描）；
- 起手先校验几何：宽/高/深度/`v_rowbytes` 必须与预期**完全相等**，否则 `-1` 直接禁用，
  不猜；
- 开关 `k70u-dsi=0`，另有 `k70u-dsi-ms=`。

他们的实测常数（**K70 Ultra 的，不能照抄到 realme**）：

| 项 | 值 |
| --- | --- |
| L0 物理基址 / stride | `0xFD91F000` / `4992` |
| L1 物理基址 / stride | `0xFE612000` / `4880` |
| 几何 | 1220 × 2712 × 32 bpp |

我们真我 Neo7 的对应事实（`02-硬件与固件事实.md`）：面板
`panel_ab946_p_3_a0020_dsi_cmd`，1264 × 2780 @120 Hz，framebuffer mblock
`0xfd72f000`，DSI0 `0x1420a000`，`DSI 0x000 START = 1`。

**注意**：我们 LK 侧已经有推帧（`mt6985_display_present()`，走 mutex + DSI start），
所以 LK 屏幕是亮的。缺的是 **XNU 接管之后没人推**。要照搬的是"内核里定时推帧"这个做法，
寄存器地址同 SoC 一致（`0x1420a000` / 三个 mutex 组），几何和层数要按我们自己的配置核。

---

## 4. 静默 panic 的两个文档化通道

我们这轮栽在"panic 了但没控制台，屏幕也不动"，UniXNU 有现成两套：

### 4.1 panic 屏（直接画帧缓冲）

`docs/guide/debugging.md` §Panic screen：

```toml
[payload]
panic_screen = true
```

等价命令：

```sh
python3 scripts/patch-xnu-entry-probe.py <kernel> --panic-screen --no-reset
```

原理：把 `scripts/xnu-panic-screen.c` 编进内核空洞（panic cave），改 `_panic` 首指令跳过去，
`_panic_trap_to_debugger` 也接一个 funnel。渲染字体来自 Mu-Silicium 的
`FrameBufferSerialPortLib/Font.h`。`--no-reset` 让画面停住好拍照。
大小/边界由 `scripts/check-panic-entry-coverage.py` 守。

**限制**：`patch-xnu-entry-probe.py` 里的偏移是绑死在他们
`build-xnu-4k-baseline.sh` 产出的内核上的（脚本第 30 行原话：
"Offsets are specific to the kernel built by build-xnu-4k-baseline.sh"）。
我们的 12377 arm64e 内核不能直接跑这个脚本，但 **`xnu-panic-screen.c` 这份渲染器源码可以拿**，
自己按我们的符号表找 cave 和 `_panic`。

### 4.2 嵌入式 panic 区（复位后还能读）

`docs/guide/debugging.md` 末尾 + `docs/xnu/patch-reference.md` 的
`native-dt-panic-region` 补丁：

```
CONFIG_XNU_DT_PANIC_REGION=y
```

内核读 `/chosen` 的 `embedded-panic-log-size` 和区域节点的 `reg`，**先校验再映射**，
panic 文本落进去，复位后由下一次启动 / 恢复系统读出。

真实例子：`docs/devices/kebab-yecw.md`
"pram `0x17F00FE0` is the panic-log page that survives the reset"。
反面：`docs/devices/dby-w09.md` 记了没有 `/pram` 节点时 `check_for_panic_log()` 什么都不映射。

**对我们的意义**：我们的 LK 本来就有粘性槽 `0x480b0000`，天生适合干这件事——
内核把 panic 文本写进约定物理页，下一次 LK 引导时读出来显示/导出。比 panic 屏更适合我们
（我们面板要 commit，panic 屏即使画了也不一定亮）。

---

## 5. 顺手核实的几条 ABI / 契约

| 事实 | 出处 | 我们的状态 |
| --- | --- | --- |
| 命令行拼接上限 1000 字节，DarwinBoot 拷进 **1024** 字节缓冲 | `docs/xnu/boot-arguments.md:28` | ✅ 我们 ABI 已按 1024/1152 |
| 12377 在 ARM 上要 **4×64 = 256** 字节 seed，少于就 panic | `scripts/unixnu/devicetree.py:308` 注释 | ✅ 已改 256（`20c3498`） |
| arm64e 的 chained fixups 带 key + diversifier，**内核指针由 XNU 早期启动签名** | `docs/porting/arm64e.md:58-62` | ⚠️ 我们在装载器里做 rebase（46,104 个，0 bind / 0 auth）；这条要再核 |
| 公开 XNU 只给 `VMAPPLE` 平台写 PAC key，arm64e profile 自己补 ARMv8.3 key 寄存器 | `docs/porting/arm64e.md:64-66` | ⚠️ 待核我们是否也需要这套 |
| iPadOS 27 kernelcache 是 `MH_FILESET` 且符号被剥 | `docs/porting/arm64e.md:99` | 我们用 `MH_EXECUTE`，不冲突 |
| DarwinBoot 支持 arm64/arm64e `MH_EXECUTE`，不支持 `MH_FILESET` | `docs/drivers/darwin-boot.md:15-17` | 与我们路线一致 |

**待核的一条（重要）**：`docs/drivers/darwin-boot.md:16-17` 说
"XNU initializes pointer authentication and applies its chained fixups"。
在 `work/xnu-12377-merged` 里全文搜 `LC_DYLD_CHAINED_FIXUPS` / `dyld_chained_ptr_*`，
**只在 `EXTERNAL_HEADERS/mach-o/` 里出现定义，没有任何 .c 消费者**。
也就是说 12377 源码里没有"XNU 自己 apply chained fixups"这段代码。
两种解释：(a) 那句文档说的是 fileset 路径 / 说得笼统；(b) 我们漏了某个编译期开关。
**在没读到反证之前，装载器侧 rebase 仍然是我们唯一能跑的方案**（实测有效：
修完 fixup 后内核才走过 `arm_static_if_init()` 进到 `arm_init`）。这一条记成未决，不许当结论。

---

## 6. MT6989 看门狗（同 SoC 实测语义）

出处：`UniXNU-rothko/patches/xnu/0010-rothko-kernel-watchdog-takeover-and-memory-diagnosti.patch`
注释 + 代码。

```text
The MT6989 watchdog is armed by the boot chain (MODE=0x7D: enable, ...)
k70u_health_start(): map the WDT at 0x1C00B000 and, while MODE.EN is set,
write 0x1971 to RESTART once per second from a thread call.
```

寄存器语义（`0x1C00B000`）：

| 偏移 | 名字 | 用法 |
| --- | --- | --- |
| `[0]` | MODE | bit0 = EN，启动链预置 `0x7D` |
| `[1]` | LENGTH | 超时长度 |
| `[2]` | RESTART | 写 `0x1971` 喂狗 |
| `[3]` | STATUS | 状态 |

rothko 的做法：内核 `thread_call` 每秒喂一次，每 5 s 打一条
`K70U-WDT3: ... mode=0x… length=0x… status=0x…`，注释原话
"A stalled scheduler stops feeding naturally"——**狗不绑推帧，绑调度器**。

我们的现状（`YukinoXNU/application/include/lk/platform.h:57-58`、
`platform/mediatek/MT6989/boot/early.c`）：

- 装载器把"推帧"当喂狗点（`lk_platform_watchdog_pet()` 只在
  `lk_device_framebuffer_present()` 里被调）；
- 菜单接管画布后 `disarm`；
- **handoff 前又 `arm` 回来**，注释理由是"内核回不来或拒绝启动时仍能复位出日志"。

**风险（待验证，别当结论）**：狗在跳进 XNU 时是**武装**的，而 XNU 在
`arm_init` 之前没有任何喂狗代码。所以早期 XNU 里任何一步只要超过狗的窗口，
就会被我们自己养的狗打断——看起来跟"静默死"一模一样，日志停在同一位置。
这跟 rothko 的做法是相反的：他们让内核接管，我们让装载器留狗。

**待决**：要么 handoff 前 `disarm`（早期 XNU 想跑多久跑多久，代价是真死就真不动），
要么把喂狗搬到内核更早的位置（`arm_vm_init` 里就能直接写 `0x1C00B000+8 = 0x1971`，
不需要 thread_call）。两种都要实测，别拍脑袋。

---

## 7. 本轮的检索结论（一句话版）

- 同 SoC（MT6989）有人做成了，`rothko`，补丁全在 `UniXNU-rothko/patches/xnu/`；
- 我们卡的三件事他们都有对应补丁：XNU 侧 CMD 推帧（`0008`）、看门狗（`0010/0011`）、
  早期日志通道（`0001`–`0005`）；
- 静默 panic 有两套文档化办法，其中"嵌入式 panic 区"跟我们的粘性槽设计天然契合；
- **行动项（按性价比排）**：
  1. handoff 前要不要留狗——这是唯一能解释"日志停在同一格、过一会儿自己重启"的东西；
  2. 内核侧 CMD 推帧（照 `0008` 的思路，几何/层数换成我们自己的）；
  3. panic 文本落粘性槽，下一次 LK 引导读出来显示。
---

## 8. 遇到新类型问题先查 UniXNU/fuxi（2026-12-21/22 用户指示）

- **规则**：每遇到一类新的启动/内核/用户态问题，先查
  `/root/XNU/UniXNU`、`/root/XNU/UniXNU-fuxi-iOS27`、`/root/XNU/UniXNU-rothko`
  的 `docs/`、`scripts/`、`drivers/` 和 `package/`；不要先从零发明，也不要只盯
  本项目的旧轮次。**XNU 和用户态问题尤其要在修复前先读 UniXNU/fuxi 文档中与本问题相关的部分，再完整对照其源码、补丁序列、调用链和构建接入，不得粗略地看**：逐条列出与本地实现的差异后再动手；
  查到后仍要用本项目的日志、ABI、源码和上机结果复核，不能照抄。
- **24A446 历史例子：AppleImage4 ignition blob 的 gate 死锁**。
  - v218 日志 `输出/日志/xnu-boot-20261221-163301.log` 显示
    `YG try_close ... ret=5`、`YG wait in ... data=...` 后无 `YG wait out`，
    gate 被另一个线程持有。
  - UniXNU/fuxi 已给出根因：AppleImage4 的 `start` 在
    `IOService::waitForMatchingService("IOAESAccelerator")` 上**无超时等待**，
    并持有 expert lock/gate，直到 IOAESAccelerator 服务出现；本机是 MT6989，
    没有 Apple AES 引擎节点，所以 gate 永远不释放，`lck_mtx_gate_wait` 阻塞。
    相关审计与检查脚本：
    - `UniXNU/scripts/audit-image4-ignition.py`（找 OID、`oid_name`/`oid_handler`、
      确认 gate 调用绑定）；
    - `UniXNU/scripts/check-image4-service-checkpoints.py`（确认原始 Image4
      确实请求 `IOAESAccelerator` 且等待 `UINT64_MAX`）。
  - 解法：提供 **SoftwareAES / NativeAES**，一个 `IOAESAccelerator` 子类，
    在启动时做 NIST KAT 并 `registerService()`，让 AppleImage4 的
    `waitForMatchingService` 立即返回并发布 ignition blob。参考：
    - `UniXNU-rothko/drivers/NativeAES/NativeAES.cpp` 与 `OriginalAESABI.h`；
    - `UniXNU-rothko/drivers/NativeAES/README.md`（SoftwareAES 组件说明）；
    - `UniXNU-fuxi-iOS27/package/SoftwareAesProbe.cpp`（加载
      `com.apple.iokit.IOCryptoAcceleratorFamily`，注册并启动 NativeAES）；
    - `UniXNU-fuxi-iOS27/scripts/build-fuxi-legacy-display-27.py` 的 round 80
      （编译 NativeAES、生成原始 ABI 绑定、移除 `__mod_init_func` 后手动初始化）；
    - `UniXNU-fuxi-iOS27/scripts/software-aes-24A446.json`：**本机 stock
      kernelcache sha256 `349c4692a6a85df0d396681f28d2d48dc04b95c6d60df0f94d84501e3d0c57e3`
      完全一致**，可直接作为 24A446 的 ABI/diversity 来源；
    - `UniXNU/docs/drivers/software-aes.md`（组件说明）。
  - qemu-sptm 的“把 sysctl handler 改成直接返回 0”是另一种绕过方式
    （见 `jprx/qemu-sptm` 的 `patch_img4_deadlock`：把 `oid_handler` 指向的函数
    前三条指令改成 `PACIBSP; MOV X0,#0; RETAB`），能绕过等待但没有 AES
    引擎能力；优先采用 UniXNU/fuxi 的 SoftwareAES 路线，除非只做一次性诊断。
- **本项目的落点（v229 已发布待上机）**：v219 已把 NativeAES（SoftwareAES）
  编入内核并成功启动；v220 日志确认 `NativeAES` 父类 `IOAESAccelerator`、
  可被 `waitForMatchingService` 返回，但 `start=1` 时 `state=0 match=0`
  （默认注册异步）；AppleImage4 启动时 `lck_mtx_gate_close` 持有 gate。
  v221 按 fuxi 的“provider 必须在 Image4 之前存在”语义，在
  `OSKext::start()` 成功路径里同步 `yukino_software_aes_ensure()`；上机
  日志停在 `Kext __kernel__ registered class NativeAES.`，没有返回
  `IOCryptoAcceleratorFamily loaded.`，也没有 AppleImage4 `YG close`。
  v222 改为只调用 `yukino_software_aes_start()` 异步 kick worker，worker 在
  独立线程做 preModLoad/postModLoad/alloc/start；日志走
  `yukino_bootlog_flush_throttled()`（不做逐行全量 flush）。
  v223 在 `loadSecurityExtensions()` 开头、Image4 之前先加载
  `IOCryptoAcceleratorFamily` 并等待 worker 发布 NativeAES（0036）；上机
  日志显示 worker 在 KAT 分配 `IOBufferMemoryDescriptor` 时阻塞于
  `waitForSystemMapper`，2 秒 early wait 以 `state=-7` 超时。
  v224 将 KAT 的 `IOBufferMemoryDescriptor` 改为带 `kIOMemoryMapperNone`；
  v224 上机日志显示该阶段已通过，但 KAT 的指针接口
  `NativeAES::performAES(void *)` 仍在两处
  `IOMemoryDescriptor::withAddressRange` 阻塞于 `waitForSystemMapper`
  （642 行），`YA aes early wait state=-7`（644 行）。
  v225 再给这两处 `withAddressRange` 加 `kIOMemoryMapperNone`
  （`0x802`/`0x801`），移除剩余 mapper 依赖。v225 上机日志
  `输出/日志/xnu-boot-20261222-174749.log` 显示 KAT 的
  `desc=1`/`pointer=1`/`status=1` 全通过、`early wait state=1` 且无
  `waitForSystemMapper`；但 `NativeAES::start()` 后
  `state=0 match=0`，说明 `registerService()` 没有发布 provider。
  根因：worker 在 `loadSecurityExtensions()` 中把 NativeAES attach 到
  `gIOResources`，而它只有到 `PE_lockdown_iokit` 的
  `IOPlatformExpert::start()`/`setPlatform()` 才接到 `gIOServiceRoot`；
  `registerService()` 在父链检查处提前返回。
  v226 在提前阶段改用 `IOService::getServiceRoot()` 后，上机日志
  `xnu-boot-20261222-185941.log` 证明 provider 侧全部通过：`root`/`resources`
  非零且不同、`parent=root`、KAT 全 1、`state=1e match=1`、`found=NativeAES`、
  `early wait=1`、无 `waitForSystemMapper`。但 AppleImage4 仍只有 `YG close`，
  没有 `YW wait(18446744073709551615)`。根因是 stock
  `AppleImage4`/`Image4`/`AppleMobileApNonceNVRAM` 均要求
  `IOPlatformDevice:defaults`，而 `YukinoPlatformExpert::excludeList()` 排除了
  `defaults`，AppleImage4 的 IOService 从未 start。
  v227 只把 `excludeList()` 改为 `"('chosen', 'cpus', 'options')"`，让
  `/defaults` 发布成 `IOPlatformDevice`。v227 镜像
  `/mnt/DSH-GO/XNU/XNU-boot-v227.img`（sha256
  `55fdb765f0160398c505df23d1394ad8db87baad70555d3d5bb3b9fd94b5fa4d`），
  后上机仍无 AppleImage4 的 YW wait，被 v228 替换；当时预期先确认 AES 段不变，再看 AppleImage4 的
  `YW wait(18446744073709551615)` → `YW wait out` 返回 `NativeAES` →
  `YG open`/`YG handoff` → `YS opaque`。
  XNU 和用户态问题在修复前先读 UniXNU/fuxi 文档中与本问题相关的部分，再完整对照其源码、补丁序列、调用链和构建接入，不得粗略地看（07 铁律 10）。
  具体见 04、07、`work/v227/README.md`、`work/v227/CI.md`、
  `work/v227/audit.json` 与 `work/v227/image4-personalities.json`。

- **v228 的补充教训（2026-12-22）**：v227 已把 `/defaults` 发布成 `IOPlatformDevice`，但上机日志 `输出/日志/xnu-boot-20261222-211256.log` 仍没有 AppleImage4 的 `YW wait(18446744073709551615)`。检查 v227 `collection.img` 的 `__PRELINK_INFO`：AppleImage4 条目存在但 `IOKitPersonalities` 被 prelink 删除；`fileset_emit.py` 只保留 `roots` 列表中 kext 的 personality。fuxi 的 `ios-27.0.1-24A446-v57ap/profile.toml` 恰好把 `com.apple.security.AppleImage4` 列入 `[kernel.prelink] roots`（不列 Image4）。v228 只补这一项 root，仍复用 v227 内核（含 excludeList 改动）；镜像 `/mnt/DSH-GO/XNU/XNU-boot-v228.img`（sha256 `9800bf4a7bdd68a32ded1b1596c5bc8e3ec9679ecc18c76e185d6e8f6afe06c2`）。v228 上机日志确认 AppleImage4 注册类并到 `is now started`，但在 841 行 `YU site=0xfffffff008fc9e98`、1306 行 `PANIC: multiple expert finalizations`：其一次性 CAS64 目标 `0xfffffe000b264d24` 未配对，软桩返回 0。该案例说明“对照 fuxi”不仅看源码调用链，也要看其 prelink roots/personality 与构建接入；不能只看 provider 匹配。
- **v229 修复（2026-12-22）**：fixture 新增 reviewed function `0xfffffe000b264d24 -> _OSCompareAndSwap64`，将 AppleImage4 的 expert CAS64 绑定到原生 `_OSCompareAndSwap64`（0xfffffff00785c030）；collection 相对 v228 只改 8 B（两个 GOT 槽）。v229 镜像 `/mnt/DSH-GO/XNU/XNU-boot-v229.img`（sha256 `6ad2b08990a71ec790b8770204e37c84822d9b67a28730747c22bb2c866d6e51`）已发布，待上机；期望 0x8fc9e98 的 YU 消失并进入 `YW wait(18446744073709551615)` → `NativeAES` → `YG open`/`YG handoff` → `YS opaque`。
- **上游更新记录（2026-12-22）**：`UniXNU` ff-only pull 到 `484b8a6c688ff05271750ee98a81ebfb4a422453`（101 个提交），`UniXNU-fuxi-iOS27` ff-only pull 到 `e8a485716d3129c4e46b4219596bf3272e14d4d9`（130 个提交）；submodule 未初始化，未改动上游提交。

<a name="neo7-24b156-compare"></a>

## 9. 24B156：Neo7 与 UniXNU、diting、K70 Ultra（rothko）的差异

以下 P0 / P1 是排查优先级，不是 [04](04-当前任务.md) 的适配阶段编号。**先读 A2 真机日志再决定实现**；
静态差异不能直接当成 `cptx` 后无输出的原因。设备行号基于 `ed0c870d`，工作流行号按实际构建的 `f042d85`。

### P0：先核实启动阶段、服务发布和回执

- **timer 不是本次阻塞证据**。真机 ADT 来自 `YukinoXNU/application/xnu/platform.c:46–62`，已写 `master`、
  `AAPL,phandle` 和 `gic` 别名；Python 只生成主机对照。`pe_identify_machine.c:206–243` 找到 master、找不到
  timer 时不读 timer 的 `reg`。不改 DTS，避免与 `build/tests/check_unixnu_adt.py:61–78` 的比对冲突。
- **AppleImage4 与 NativeAES**：已在 `post-series` 末尾加入 [A / A2 诊断](03-修复过程.md#neo7-markers-a)。
  [旧 v226 的修复](03-修复过程.md#neo7-aes-history)与 `UniXNU-diting/drivers/DitingCrypto/DitingSoftwareAes27.cpp:38`
  所选父节点不同。先分清 kmod 初始化和服务匹配，不因探针无输出就提前挂服务。
- **安全回执**：`YukinoXNU/.github/workflows/build-unixnu.yml:391–402` 的严格门禁检查
  `allow_missing=false`、`mapping_complete=true`、零 missing/stubbed、静态 `loadable/runtime_qualified=false`。
  这不保证每个服务都保留了匹配配置，更不证明 AMFI 已运行。安全对照提出再加 **6 项校验，清单尚未定稿、未实施**，
  方向是核对 `closure`、`personalities_dropped`、`early_security_init`、Image4 匹配配置和 AMFI 初始化回执。
  A2 的 `work/ci-run-52630863894/keep/kernel.json:11–50,237–249` 可作反例：闭包同时含 `com.apple.security.AppleImage4`
  与 `com.apple.security.Image4`，后者在 `personalities_dropped`，前者不在；AMFI 的 `early_security_init` 是
  `0xfffffe000927b430`。这是**后续服务匹配风险**，不是当前停点的实证。外部 TrustCache 缺失、两段 CSM 和 vnguard
  的配置边界见 [04 安全接口判据](04-当前任务.md#下一步与判据)。
- **存储**：对照 `UniXNU-diting/drivers/NativeUfs/DitingUfsTransport.cpp:566–585`，Neo7 只查元类，
  还缺编译期 ABI 证明、全局锁判空和媒体匹配证据。见 [16 的逐项核对与打点位置](16-P3只读根主机审计.md#neo7-ufs-compared)。

### P1：有相应阶段证据后再扩展

- 引入原版 TrustCache 时须同步调整容器、交接、回解与 ADT 检查：`YukinoXNU/build/tests/unixnu_handoff.c:89,121–129`、
  `build/verify-unixnu.py:94–102`、`build/tests/check_unixnu_adt.py:93–96`。不能只改一个断言或只塞入数据。
- SystemOS 的只读第二窗口看 `UniXNU-rothko/drivers/NativeMtkUfs/NativeMtkUfs.cpp:3860–3948`；挂载和 dyld 共享缓存
  可见性看 `UniXNU-diting/patches/xnu-ios27/diting-ios27-ufs-systemos-data-mount.patch`（191–196 行验证路径）。
  还需分别验证 Data / Cryptex 视图。Neo7 当前清单无 Data，不能照抄其他设备的分区或开放写入。

**不做**：保留唯一 `cpus=1`；不加 `rd=disk0s1`，不启 ShengUfs、GPT shim，不提前伪造 `IOBSD`，
不移植 `/chosen` 的 BNCH、CSM / CSR / 签名开关。只读根与唯一 Log 窗口的边界不变。
