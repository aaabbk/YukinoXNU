# UniXNU 的日志保存方法（源码级复刻 + 移植到 YukinoXNU）

来源：`UniXNU-sheng` 的 `package/BootLog.c`（3314 行）、`scripts/read-sheng-log.py`（347 行）、
`package/BootReset.c`，以及 `UniXNU/docs/zh/porting/log-capture.md`。
本机副本：`/root/XNU/work/unixnu-sheng/`。

<a name="neo7-shlog001"></a>

## Neo7 24B156：先看屏幕和 pmsg，开窗后再读 SHLOG001

**写入器已经编入，不等于本轮已经写盘。** [CI `52528793362`](03-修复过程.md#neo7-ci-fc0e4ef) 已走设备仓
`patches/xnu/post-series:15–17` 的 `realme-neo7-bootlog-logblock.patch`。A、A2 同样应用了写入器和 UFS 人格
（`work/ci-run-52599066680/run.log:1222,1231`、`work/ci-run-52630863894/run.log:1260,1269`）。
`native-mtk-ufs-personality.patch:16` 要求 `IOBSD`，到 `bsd_init` 后的 `bsd_autoconf → IOKitBSDInit` 才发布。
[A 轮真机](03-修复过程.md#neo7-markers-a) 最后可见 AppleImage4，未见 `IOBSD` 或开窗；A2 未上机。
没有同轮盘上日志不能反推写入器缺失、UFS 失败或最后执行的指令。

| 核对项 | Neo7 实测位置或判据 |
|---|---|
| 分区 | GPT `xnu` 约 84 GiB，全盘 LBA `102871040..124891127`（含两端），每块 4,096 B；首块是 `SHNGROOT` 清单 |
| `Log` 项 | 分区内偏移 68,720,525,312 B，**相对块 `16777472`**，全盘 LBA `119648512`，共 8192 块 / 32 MiB |
| 写入前提 | 同轮 `NativeMtkUfs: log window open`；仅已校验 GPT、清单、OS 容器、对齐及不重叠的 Log 窗口可供内核写入，系统卷只读 |
| 读取方式 | 由用户只读导出，按分区相对块字面量 `bs=4096 skip=16777472 count=8192`，不要用全盘 LBA 或 32 位 shell 换算字节数；[03 §4.2](03-修复过程.md#4-xnu-分区-log-块落盘) 有示例 |
| 本轮解码器 | `UniXNU-realme-neo7/scripts/read-xnu-bootlog.py:53–90` 识别 `SHLOG001` v5。核对 `boot_id`、`rounds`、`write_errors` 与同轮证据后再看 `msgbuf.txt`、`slots.txt`，不要把旧内容当新日志 |

**旧路线不能混用**：`UNIXNU_D83=1` 在 `YukinoXNU/devices/realme/RE6022L1/device.mk:76–85` 把旧日志偏移和长度置零，
`android/android_probe.c:687–696` 的 `lk_platform_log_arm()` 在探盘和启用写入前即返回。这个开关没有关闭新内核写入器。
截至本次核对，`/root/XNU/输出/日志/` 只有九对旧 `.log` / `.log.raw`，最新到 2026-12-23，raw 帧头 `YXBLK1`，
没有 12-29 的文件。`输出/read-xnu-log.sh:60–70` 只认旧头 `YXNBLOG1`，遇 `SHLOG001` 会误报无本格式日志并退出 2。

下文 §0–9 是 sheng 的参考设计，§10 起为旧 LK 方案和当时的验收记录。**不能用参考机的 `userdata`、旧脚本或
旧写入路径代替 Neo7 当前方案。**

---

## 0. 一句话结论

UniXNU **不在内存里留日志**。它把日志写进 **UFS 上一个固定的窗口**，
每 2 秒一轮**只写变化的块**，**头永远在一轮的最后写**，panic 时走一条独立的快路径；
主机端用**另一个 Linux 镜像**把窗口 `dd` 出来，再用 `read-sheng-log.py` 解码。

它跟"内存粘性槽"的根本区别是：**介质不会因为复位/断电/跑安卓而清零**，
所以它从设计上就不需要赌"这次复位是不是热复位"。

---

## 1. 介质与窗口

```text
窗口 = 专用的 GPT 分区里的一个区域（sheng 是 userdata 末尾 32 MiB；
同 SoC 的 rothko 是 `unixnu` 分区里的 `Log` 区域，见 §10.2）
单位 = 4096 字节块
块数 = 8192
```

驱动只暴露三个入口（都是弱引用，没有驱动就整体降级）：

```c
extern int native_ufs_log_open(uint64_t *first_lba, uint64_t *blocks, const char **why);
extern int native_ufs_log_write(uint64_t rel_block, uint32_t count, const void *buffer);
extern int native_ufs_log_sync(void);
```

- `native_ufs_log_open` 里的 `first_lba` 是**窗口第 0 块的绝对 4096 字节 LBA**，
  窗口内的所有偏移都相对它。
- `native_ufs_log_open` 在存储驱动读完根分区布局之前会失败，`why == "no root layout"`，
  写线程就每秒重试一次（`IOSleep(1000)`）。**这是"日志起点由存储就绪决定"的硬约束。**

对应的常量（`BootLog.c` 顶部）：

```c
enum {LogBlock = 4096, LogMsgFirst = 1, LogMsgBlocks = 32, LogSlotFirst = 33,
      LogSlotBlocks = 16, LogPeriodMs = 2000, LogMaxErrors = 3, LogExportStage = 64};
```

## 2. 窗口内的块布局

| 块 | 长度 | 内容 |
| --- | --- | --- |
| 0 | 1 块 | 头（`struct boot_log_header`），**每轮最后写** |
| 1 | 32 块（128 KiB） | 内核消息区，两种形态：线性 / 流式环 |
| 33 | `slot_count × 16` 块 | 文本槽，每槽 64 KiB，环形复用 |
| `33 + slot_count*16` | 到窗口末尾 | 启动检查点（`boot_log_startup_stage`） |
| 窗口**之前** | 驱动自己的 export 区 | 用户态交出来的 blob（不是日志本体） |

```c
const uint32_t slot_count = (uint32_t)((blocks - LogSlotFirst) / LogSlotBlocks);
```

8192 块时 `slot_count = (8192-33)/16 = 509` 个槽。

## 3. 头结构（版本 5）

```c
struct boot_log_header {
  char magic[8];                 // "SHLOG001"
  uint32_t version, header_bytes; // 5, sizeof
  uint64_t boot_id;              // 写线程启动时的 CNTPCT：区分两次运行
  uint64_t first_lba;            // 窗口第 0 块的绝对 LBA
  uint32_t window_blocks, msg_first, msg_blocks, msg_bytes,
           slot_first, slot_blocks, slot_count, slots_written;
  uint32_t uptime_s, rounds, write_errors, gpt_open, gpt_last, state;
  char tag[32];                  // build-tag，脚本用来对镜像
  // v3
  uint32_t export_first, export_blocks, export_bytes, export_generation;
  uint32_t export_below;
  // v4
  uint32_t diag_first, diag_bytes;
  // v5
  uint32_t msg_mode, msg_resyncs, msg_head_lo, msg_head_hi;
};
```

`state` 的取值（读者据此判断这一轮是怎么结束的）：

| 值 | 含义 |
| --- | --- |
| 0 | 关闭 |
| 1 | 等窗口 |
| 2 | 正常写 |
| 3 | 连续错误超过 `LogMaxErrors` 停写 |
| 4 | 检测到 GPT 变化，永久停写 |
| 5 | 这一份头是 `boot_log_panic_flush` 写的 |

**每个字段都有读者**，没有一个是为了好看：`slots_written` 决定槽环位置，
`msg_head` 决定环的哪一段是新的，`gpt_open/gpt_last` 决定这块窗口还是不是同一块盘。

## 4. 一轮的写序（这是整套方法的核心）

```c
ok &= native_ufs_log_write(slot_block, slot_used, boot_log_buffer);  // 1 文本槽
ok &= msg_stream_write();                                           // 2 消息区增量
/* 头只在两者都落盘之后才更新 */
h.slots_written++ (或 h.write_errors++);
ok &= native_ufs_log_write(0, 1, boot_log_buffer);                   // 3 头
ok &= native_ufs_log_sync();                                        // 4 刷
```

源码注释原话：

> The header is written last in each round, so a reader never trusts a slot
> or an export the header does not count yet.

这就是"**头即提交点**"。任何时刻断电，读者看到的都是上一轮的完整状态，
而不是"槽写了一半、头说它是好的"。

配套的两个保险：

```c
if (!ok) { boot_log_errors = ++errors; } else errors = 0;
if (errors >= LogMaxErrors) { boot_log_state = 3; return; }      // 写三次还坏就彻底停
if (h.gpt_last != h.gpt_open) { boot_log_state = 4; return; }     // 盘被换/被改就停
```

## 5. 消息区的两种形态

### 5.1 线性（`msg_mode = 0`）

旧格式，也是 panic 快路径用的格式：消息区里是从最旧到最新的连续字节，
长度 `msg_bytes`。

### 5.2 流式环（`msg_mode = 1`，v5 默认）

内核消息缓冲区（`msgbufp`）自己是环，抓取时不能整块拷——会撕裂。
UniXNU 的做法是**维护一份自己的环形副本**，只追增量：

```c
static struct {uint64_t head, written, bufx; const char *bufc; int size, synced;} msg_stream;
```

四个游标：

| 游标 | 含义 |
| --- | --- |
| `bufx` | 内核环里已经消费到的下标 |
| `head` | 累计追加进自己环的字节数（**只增不减**） |
| `written` | 已经写到介质上的字节数 |
| `head % cap` | 新字节在自己环里的落点 |

抓取：

```c
if (!synced || bufc != m->msg_bufc || size != m->msg_size) {
    /* 内核换过缓冲区：整段重来，resyncs++ */
    for (i = max(0, size - window); i < size; ++i) msg_append(m->msg_bufc[(x + i) % size]);
} else {
    for (i = bufx; i != x; i = (i + 1 == size) ? 0 : i + 1) msg_append(m->msg_bufc[i]);
}
```

落盘只写"新字节覆盖到的块"，最多两段：

```c
uint64_t first = written / LogBlock, end = (head + LogBlock - 1) / LogBlock;
if (end - first > LogMsgBlocks) first = end - LogMsgBlocks;   // 追不上就只留最新一窗
while (first < end) {
    uint32_t at = first % LogMsgBlocks;
    uint32_t n  = min(end - first, LogMsgBlocks - at);
    native_ufs_log_write(LogMsgFirst + at, n, ring + at*LogBlock);
    first += n;
}
written = head;
```

头里只记两个数：

```c
h.msg_mode = 1;
h.msg_head_lo = (uint32_t)head; h.msg_head_hi = (uint32_t)(head >> 32);
h.msg_bytes  = (uint32_t)min(head, cap);
```

读者按"最新 `min(msg_head, area)` 字节，结束于 `msg_head % area`"还原。

## 6. 文本槽

- 每槽 16 块 = 64 KiB，**文本以 NUL 结尾**。
- 只写"这轮文本用到的块 + 结尾那一块"，槽里后面的块保留旧内容（NUL 之后读者不看）。

```c
uint32_t slot_used = (uint32_t)(text / LogBlock + 1);
if (slot_used > LogSlotBlocks) slot_used = LogSlotBlocks;
native_ufs_log_write(LogSlotFirst + (slots_written % slot_count) * LogSlotBlocks,
                     slot_used, boot_log_buffer);
```

- 槽的序号是 **`slots_written % slot_count`**，不是时间。
- 槽内文本按节组织：以 `[tag]` 开头的行开启一节，直到下一个 `[`。
  `log-gpu`、`log-display`、`log-wifi`… 这些 boot-arg 决定哪些节被保留，
  默认只留头行 + panic 文本 + `[diag]`。

## 7. panic 快路径

panic 时不能再等 2 秒线程，所以有一条独立的、**只跑一次**的路径：

```c
void boot_log_panic_flush(void) {
  if (done || !live || !boot_log_panic_buffer || !native_ufs_log_panic()) return;
  done = 1; boot_log_panicked = 1;
  /* 1. 拷内核消息环 */
  uint32_t n = copy_msgbuf(boot_log_panic_buffer);
  /* 2. 补一行"panic 时写线程在干什么"：轮次、哪一步、停了多久 */
  /* 3. 补 panic 屏的文字（boot_progress_panic_text） */
  h.msg_bytes = n; h.msg_mode = 0; h.rounds++; h.state = 5;   // 线性，整区
  native_ufs_log_write(LogMsgFirst, LogMsgBlocks, boot_log_panic_buffer);
  native_ufs_log_write(0, 1, header_block);   // 头仍然最后
  native_ufs_log_sync();
}
```

三个细节值得抄：

1. **缓冲是独立的一份**（`boot_log_panic_buffer`），不能踩写线程正在用的缓冲。
2. **先停看门狗**（`boot_reset_watchdog_stop()`），否则刷到一半机器自己重启。
3. **缓冲区不够时丢最旧的**，保证 panic 文本一定进得去。

## 8. 上一轮保留

写线程开窗后，先把**上一轮的**头和最新 64 个槽拷成一份快照，格式 `SHPREV01`：

```c
struct prev_log_prefix {char magic[8]; uint32_t version, extents, window_blocks, reserved;
                        uint32_t extent[66][2];};
```

用户态用 `sysctl -b kern.unixnu_prev_log` 取，`read-sheng-log.py --prev` 解码。
这样"刚崩的那次"和"这次起的"不会互相覆盖。

## 9. 读回

### 9.1 读回环境

`package/linux-log` 是一个精简 Linux 镜像：UFS 驱动 + USB CDC ACM shell，
把窗口拷到 RAM 后通过串口吐出来；`scripts/read-sheng-log.py` 接管串口、
落盘、解码、`/bin/rebootbl` 回 fastboot。没有 Linux 镜像时也可以用
recovery（TWRP）直接 `dd`：

```sh
adb shell dd if=/dev/block/by-name/userdata of=/tmp/log.bin bs=4M skip=<窗口偏移块>
adb pull /tmp/log.bin
```

### 9.2 解码器认的格式

```python
BLOCK  = 4096
HEADER = struct.Struct('<8sIIQQ8I6I32s')
EXPORT = struct.Struct('<4I')   # export_first, export_blocks, export_bytes, export_generation
EXPORT3= struct.Struct('<I')    # export_below
DIAG4  = struct.Struct('<II')   # diag_first, diag_bytes
MSG5   = struct.Struct('<4I')   # msg_mode, msg_resyncs, msg_head_lo, msg_head_hi
```

输出目录：`log.bin / header.txt / msgbuf.txt / slots.txt / latest.txt`。

## 10. 移植到我们这边

### 10.1 我们已有的

| 能力 | 位置 | 状态 |
| --- | --- | --- |
| XNU 内的 UFS 块设备栈 | `application/xnu/kernel_storage.c`（编进内核） | 已存在，编译通过 |
| 原始 SCSI 写 | `lk_ufs_scsi_write()`、`lk_ufs_device_enable_writes()` | 已存在，受"仅 WRITE(10/16) + 同步刷"限制 |
| 按字节读写 + 读改写 | `lk_block_write_bytes()` / `lk_block_read_bytes()` | 已存在，要求调用者自己串行化 |
| GPT 分区定位 | `lk_gpt_find()` / `lk_gpt_find_report()` | 已存在 |
| 内核消息环 | `msgbufp`（`struct boot_log_msgbuf` 同款字段） | XNU 原生就有 |
| 内核线程 + 2 秒定时 | `thread_call` / `kernel_thread_start_priority` | 原生 |

也就是说：**UniXNU 用的每一个零件我们都有，缺的只是"窗口"这一层封装。**

### 10.2 窗口放哪（红线先画）

`文档/07-下一轮提示词.md` 已经写死：`oplusreserve*`、`expdb`、`misc`、`pstore`
一个字节都不能写。

#### 先分清两张表：手术前 / 手术后

本机有**两份** GPT 快照，长得像但完全不同，混用会得出相反结论：

| 文件 | 头 CRC | 含义 |
| --- | --- | --- |
| `分区表_1796747927239/sdc`（2026-12-08 抓的盘） | `0xc9345eb4` | **手术前**，设备当前状态 |
| `输出/gpt_lba14_orig.bin` | `0xc9345eb4` | 同上，手术包里的原样备份 |
| `输出/gpt_lba14_new.bin` | `0x12856727` | **手术后**，还没写进设备（除非手术跑过） |

两个 CRC 都能自校验通过（头 92 字节 CRC32 与条目数组 CRC32 都对得上），
所以它们**不是谁坏了，是不同时刻的两份表**。CRC 是区分它们最快的办法。

判读时还有一个必须钉死的量：**扇区是 4096 字节**。
`分区表_.../sdc` 里 `EFI PART` 落在偏移 4096、条目表在 8192，94 项条目的 CRC32
与头里的 `entries_crc32` 一致；用 `boot_a` 交叉验算 `16384 × 4096 = 64 MiB`，
与 `02-硬件与固件事实.md` 的 `boot_a 64 MiB` 吻合。按 512 字节算只有 8 MiB，
装不下 17 MB 的原厂内核——那是个会让人把 GiB 全算错 8 倍的坑。

#### 手术前的真实布局（4096 B 单位）

| 分区 | first | last | 大小 |
| --- | --- | --- | --- |
| `super` | 894976 | 4696063 | 14.50 GiB |
| `userdata` | 4696064 | 124891127 | 458.51 GiB |
| `mrdump` | 124891128 | 124956663 | 256 MiB |
| `flashinfo` | 124956664 | 124960759 | 16 MiB |

**没有空洞**：`userdata` 的 last 紧贴 `mrdump` 的 first。
而且 fstab 那一行带 `resize`：

```text
/dev/block/by-name/userdata /data f2fs ... latemount,resize,reservedsize=128m ...
```

每次开机都把 F2FS 撑到分区大小，所以手术前**尾部一个字节都不能写**。

> `yukinolog` 32 GiB 方案（B 方案）已作废，原文见 `归档/10-归档-已废弃-yukinolog-B方案.md`。现行做法是一个 84 GiB 的 `xnu` 分区，
> Log 窗口是它内部 32 MiB 的保留区，见 `04`/`11` 的分区布局。

## 11. 验收清单

- [ ] `slots.txt` 里能看到每次启动的文本槽，序号连续、无撕裂
- [ ] 头里的 `rounds` 在涨、`write_errors` 恒 0
- [ ] 拔电重启后 `header.txt` 的 `boot_id` 变化、`slots_written` 从 0 重新计
- [ ] 人为 panic 一次，`state == 5` 且 `msgbuf.txt` 尾部有 `[panic]`
- [ ] `--prev` 能解出上一次的日志
- [ ] 跑满 30 轮后 `gpt_last == gpt_open`（盘没被动过）
## 2026-12-12：本机移植的落地情况（与 UniXNU 对照）

UniXNU 的做法（`work/unixnu-sheng/package/BootLog.c` +
`UniXNU-rothko/drivers/NativeMtkUfs/NativeMtkUfs.cpp`）逐字段核对后，我们的实现是等价的：

| 项 | UniXNU | 本机 YukinoXNU |
|---|---|---|
| 写命令 | `WRITE(10)` 0x2A，`cdb[1]=0`（无 FUA，注释说明同代 UFS 拒绝 FUA） | 相同（v37 起优先 10，v42 删掉 FUA） |
| 方向 | `kUpiuCmdFlagsWrite=0x20`、`kUtpHostToDevice=0x02000000` | 相同 |
| LUN | `kUserLun=2` | 相同（扫描到含 GPT 的 LU） |
| 刷盘 | `syncDeviceCache()` → `SYNCHRONIZE CACHE(10)` 0x35，检查 `response[6]/[7]` | 相同（`flush_device`，0x35 失败回落 0x91） |
| 校验 | `proveLbaZero()` 读回 | `yukino_storage_log_verify()` 读回逐字节比对，失败重试 3 次 |
| 写缓冲 | `IOMallocAligned` + 手动 `cleanDcache` | `dc cvac` / `dc ivac` + `dsb sy` |

差异只在外围：UniXNU 用 IOKit 块设备栈和 Linux/recovery 读端，我们用自带的
`lk_block` 轮询驱动 + 安卓侧 `dd`。

**两个读端踩过的坑（务必记住）**：

1. 手机上的脚本可能是旧拷贝，`LOG_OFF` 过期 → 读到的永远是零；
2. MT 管理器的 shell 用 **32 位算术**，`68,720,525,312 / 4096` 会算成 `256` →
   脚本必须直接写字面量块号 `16777472`，不要在 shell 里做大数除法。

当时的 LK 读法（二选一，仅限旧格式，不用于 24B156）：

```sh
su -c 'sh /mnt/Droidspaces/Ubuntu-24.04/root/XNU/输出/read-xnu-log.sh'   # 脚本（字面量块号）
su -c 'dd if=/dev/block/by-name/xnu bs=4096 skip=16777472 count=1 2>/dev/null | od -An -tx1 -N8'  # 标头
```
