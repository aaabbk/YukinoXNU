# 09 UniXNU 参考索引（修 bug 第一步）

**规矩（2026-12-09 主人定）**：以后再修任何 bug，**第一步先翻 UniXNU 的仓库**，
确认有没有人已经踩过、已经修过。翻完再决定自己写，不许一上来就发明。

本文档是"翻哪里"的地图，不是结论集。结论要回到原文和行号。

---

## 1. 仓库在哪，哪份是新的

| 路径 | 状态 | 用途 |
| --- | --- | --- |
| `/root/XNU/UniXNU` | `main` @ `0ae5817`，跟 `origin/main` 同步 | **主参考**，官方文档 + 脚本都在这里 |
| `/root/XNU/unixnu-src` | `main` @ `f383c9f`（旧） | 早期抄代码用的，已过时，只作对照 |
| `/root/XNU/UniXNU-rothko` | `d5808a2`，`woaphone/UniXNU-rothko` | **同 SoC 参考**，MT6989，见第 3 节 |

`git fetch` 在本机不通（GnuTLS recv error -110），所以以本地 clone 为准；
真要看上游新提交，用网页 / `web_fetch`。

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
本喵在 `work/xnu-12377-merged` 里全文搜 `LC_DYLD_CHAINED_FIXUPS` / `dyld_chained_ptr_*`，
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