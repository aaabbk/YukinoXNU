# 06 XNU 移植路线

> **代际说明（2026-12-09）**：本文写于 `xnu-8796.141.3` 那一代，其中 `8796` 的路径、
> 补丁编号（`platform/common/xnu/8796/0001..0059`）属于历史记录。**当前代际是
> `xnu-12377.121.6` + UniXNU arm64e 基线 + Darwin 26 补丁**，补丁在
> `platform/common/xnu/12377/`，最新状态与判读请看
> [07-下一轮提示词.md](07-下一轮提示词.md) 和 [08-iOS27-LK可行性.md](08-iOS27-LK可行性.md)。
> 本文的**思路**（分阶段、谁负责哪一层）仍然适用，**具体路径和编号不要照抄**。

Android 已经能开机，引导器的职责到此为止。接下来这一层是真正的 XNU：不是把
`ANDROID!` 换成另一个 payload，而是让 Apple 的内核在这颗 MT6989 上跑起来，
再挂上 iOS 用户态。

本文件只写有据可查的部分。每条结论都指回源码、设备树或已有构建脚本；没验证的
地方明确标注「未验证」，不拿推测填坑。

## 一、仓库里已经有什么

这套仓库不是从零开始。MT6985（xiaomi-corot）上已经有一条完整的 XNU 路线，
MT6989 要做的是把它按本机硬件重接一遍。

| 资产 | 位置 | 作用 |
|---|---|---|
| XNU 源固定 | `xnu/source.json` | `apple-oss-distributions/xnu` tag `xnu-8796.141.3`，arm64，16 KiB 页 |
| Linux 侧 XNU 构建 | `build/xnu-linux.py` | 在 x86_64 Linux 上编出 `kernel`（Mach-O）+ `payload.bin` |
| 共享补丁 | `platform/common/xnu/8796/0001..0059` | 去掉 Apple 私有依赖、接上 Yukino 平台专家、控制台、存储、显示、HID |
| 平台 glue（示例） | `platform/mediatek/MT6985/xnu/` | GIC/UFS 资源发布、显示控制台、PMIF/I2C |
| XNU 侧公共代码 | `application/xnu/kernel_*.c/.cpp` | 平台专家、CPU、IRQ、trace、storage、surface、随机数 |
| 载荷容器 | `build/pack-xnu.py` | `YUKXNU01` 头 + gzip，引导器 `application/xnu/payload.c` 解析 |
| iOS 用户态 | `ios.sh` + `ipsw/source.json` | 从 iPhone10,3 16.7.16 (20H392) 提取组件，生成 HFSX `userdata.img` |

也就是说：**内核怎么编、补丁怎么打、载荷怎么装、根文件系统怎么造，都是现成的**。
MT6989 缺的是「这台机器的地址、资源、外设」这一层。

## 二、MT6989 与 MT6985 的差异（已核对 live.dts）

| 项 | MT6985 (corot) | MT6989 (RMX5060) | 证据 |
|---|---|---|---|
| GIC | `0xc400000+0x40000`，`0xc440000+0x200000` | 相同 | `dts/live.dts` `interrupt-controller@c400000` |
| UFS 控制器 | `0x112b0000+0x2300` | `0x112b0000+0x2a00` | `ufshci@112b0000`，iomem `112b0000-112b29ff` |
| UFS compatible | `mediatek,mt6985-ufshci` | `mediatek,mt8183-ufshci` | 同上 |
| UFS syscon | `0x112b8000` / `0x112bb000` | 相同 | `syscon@112b8000`、`syscon@112bb000` |
| 显示 | OVL 0x14402000 / DSI 0x1400d000 | OVL 0x14402000 / DSI **0x1420a000** | `mt6989-display_resources.c` |
| 显示互斥 | 0x14001000 / 0x14401000 / 0x14201000 / 0x14601000 | 相同 | 同上 |
| 第二 OVL | 0x14602000 | 0x14602000（可选） | 同上，缺失时按 -2 跳过 |
| 熵源 | `arm,sec-rng`，fid `02 6a`，quality `03 84` | 相同 | `hwrng` 节点逐字节相同 |
| PSCI 亲和图 | 已验证 | **未验证** | `lk_platform_smp_config()` 仍返回 -1 |

## 三、分阶段计划

每个阶段都以「能拿到什么证据」为完成标准，不靠感觉。

### 阶段 0：XNU 能编出来（本轮完成一半）

- `devices/realme/RE6022L1/device.mk` 打开 `XNU_NATIVE_SUPPORTED := 1`；
- `platform/mediatek/MT6989/xnu/` 提供 `xnu.c` / `xnu_console.c` / `xnu_storage.c`；
- `platform/mediatek/MT6989/platform.mk` 引入 XNU glue 与共享熵源；
- CI 增加 `xnu` job，在 ubuntu-24.04 上跑 `--target xnu-linux`。

**验收**：CI 产出 `out/RE6022L1/xnu/linux/kernel` 与 `payload.bin`，
`build.json` 的 `undefined_symbols` 为空、`loader-inspection` 通过。

### 阶段 1：XNU 能进（引导器 bootstrap）

- 加 `LK_XNU_BOOTSTRAP` 诊断构建，`XNU_BUNDLE` 把 `payload.bin` 嵌进引导器
  （`.xnu_payload` 段，走 corot 已经验证过的路径）；
- 菜单出现 XNU 项；
- 第一次启动只求「进得去」：trace sidecar 会记录 `yukino_trace_stage()` 的每个
  阶段，哪怕屏幕还停在白屏也能读出走到哪一步。

**验收**：pstore/trace 里出现 XNU 的阶段标记（0x31..0x34 是显示接管，
0xfb 是寄存器证据），或至少能看到平台上电后的第一行 panic。

### 阶段 2：屏幕

- 复用 `mt6985_display_capture/canvas/opaque/present`（MT6989 已经用同一套
  寄存器模型驱动 Android 出图）；
- `yukino-framebuffer` 里的 7 个 bank 按第二节的地址发布；
- 控制台从引导器平滑切到 XNU（`yukino_display_prepare/activate/present`）。

**验收**：XNU 自己的 `printf` 出现在屏上，或至少白屏之后不再花屏。

### 阶段 3：存储与 iOS 用户态

- `yukino-storage` 发布 `mediatek,mt8183-ufshci` + `0x112b0000/0x2a00`；
- XNU 侧走继承链路（不重新初始化控制器），先 `read-only` 挂根；
- `ios.sh` 生成 `userdata.img`（6.1 GB IPSW，CI 里缓存 `ipsw/`）；
- 根分区名 `userdata`（`XNU_UFS_ROOT_PARTITION` 已设）。

**验收**：`launchd` 起来，或至少 HFS 挂载成功、`/sbin/launchd` 被执行。

### 阶段 4：外设

- PMIF（电量/充电状态）、I2C 触摸、按键、WiFi；
- 每接一个都先读官方内核源码（`本机源码/realme_neo7-AndroidB-kernel-source-master.zip`）
  对应驱动，再写 XNU 侧适配；
- MT6989 的 PSCI 亲和图验证后再把 `XNU_CPU_COUNT` 从 1 提到 8。

## 四、本轮实际改动

| 文件 | 改动 |
|---|---|
| `devices/realme/RE6022L1/device.mk` | `XNU_NATIVE_SUPPORTED := 1`，`XNU_CPU_COUNT := 1` |
| `platform/mediatek/MT6989/platform.mk` | 引入 XNU glue、共享熵源、MT6985 display 头 |
| `platform/mediatek/MT6989/xnu/xnu.c` | GIC 资源校验、ADT 发布（熵/显示/存储）、弱设备钩子 |
| `platform/mediatek/MT6989/xnu/xnu_console.c` | 7 个显示 bank 的 XNU 控制台接管 |
| `platform/mediatek/MT6989/xnu/xnu_storage.c` | 继承 UFS：窗口校验、legacy 模式、链路/供电 |
| `platform/mediatek/MT6989/include/platform/{xnu,ufs}.h` | 新增原型 |
| `application/xnu/kernel_random.c` | 同时接受 `yukino,arm-sec-rng` 与旧名 |
| `build/xnu.mk` | 移除 MT6985 专属头（SoC 源只留在 platform 的 xnu.mk） |
| `.github/workflows/build-lk.yml` | 新增 `xnu` job（编译 + 上传 kernel/payload） |

`build/tests/test_build.py` 的 8 项现在全过（此前有 2 项因
`MT6985` 出现在 `XNU_COMMON_SOURCES` 而失败，正是这次清理掉的那几行）。

## 四点五、阶段 1 的两个硬约束（本轮实测）

### 1. 引导器必须先把自己的镜像登记为保留内存

`lk_xnu_prepare()` 要求载荷所在的区间同时属于 **RAM** 和 **保留区**（源码在
`application/xnu/prepare.c`）：

```c
if (!ram || !reserved) { blocked(boot, LK_XNU_INVALID, "XNU payload is not reserved RAM"); return; }
```

嵌入式载荷住在引导器自己的 `.xnu_payload` 段里，而原来的内存计划只保留
「FDT 保留区 + initrd + framebuffer + 平台声明」，**没有引导器自己**。于是
两种结局：要么被上面这行拒绝，要么 XNU 被分配到正在执行的引导器身上。
`application/main.c` 现在在 `lk_device_memory_discover()` 之后、`finalize()`
之前补上 `__image_start..__image_end`。

### 2. 一张镜像要装下「Android + XNU」，靠换压缩算法

实测 `lk.bin` = 17,844,720 B（其中 17,266,305 B 是原厂 Android 内核的 LZ4 帧）。
再加上 11,679,768 B 的 XNU Mach-O 就是 ~29 MB 的内核槽。stock loader 对内核槽
的映射余量没有官方数字，但 corot 的注释里提到过 ~15 MiB 的量级；本机现在
17.8 MB 能跑，不代表 29 MB 也能。

实测（`inputs/realme-RE6022L1/boot.base.img`）：

| 对象 | 字节 |
|---|---|
| 原厂 Image（解压后） | 35,772,928 |
| 原厂 LZ4 帧 | 17,266,305 |
| 同一个 Image 的 LZMA1 alone `-9e` | 10,401,830 |
| XNU Mach-O | 11,679,768 |
| XNU 容器 gzip -9 | 4,457,804 |

原厂内核槽 17.27 MB、解压后 35.77 MB，说明 loader 至少能吃下 35.77 MB 的解压结果。
但「LZ4 帧 + 未压缩 XNU」= 28.9 MB，超过本机已验证能加载的 17.8 MB 槽。
换成 **Android 走 LZMA、XNU 走 gzip** 之后：

```
LK 本体        631,632
XNU gzip     4,457,804
Android LZMA 10,401,858
─────────────────────────
合计        15,491,294 B ≈ 14.8 MiB
内核槽       15,552,105 B ≈ 14.8 MiB
```

一张镜像、两个入口，槽比现网能跑的 17.8 MB 还小，全程不碰 UFS。

容器格式沿用 corot 的 `YKAL`（28 字节头 + LZMA1 alone 流），解码器搬成共享模块
`application/compress/lzma.c`。corot 注释说 LZMA「MMU 和 D-cache 关着时太慢」，
而我们的解码发生在 `lk_decode_window_on()` 之后，缓存是开的：host 上 34 MiB
耗时约 1.0 s，两端各喂一次看门狗。

`build/lk.mk` 新增 `BOOT_IMAGE_SUFFIX`，两张镜像各有自己的 `.json` 报告，
不会互相覆盖。

### 3. 两张镜像 → 一张

`ANDROID_KERNEL_FORMAT := lzma` 之后不再需要 `ANDROID_KERNEL_PAYLOAD=` 置空，
`build/lk.mk` 的 `BOOT_IMAGE_SUFFIX` 仍保留，用来区分「只带 Android 的日常镜像」
和「双入口镜像」，两份报告不会互相覆盖。

### 4. 引导参数收窄

`XNU_BOOT_ARGS` 在 `devices/realme/RE6022L1/device.mk` 里被收窄成：

```
-v serial=3 debug=0x8 keepsyms=1 -noprogress yukino-irq-test=1 yukino-no-rtc=1 yukino-panic-halt=1
```

corot 那串 `yukino-ios-userland=1 yukino-root-rw=1 launchd_unsecure_cache=1`
之类的开关都依赖一个已经存在的 HFS 根；本机 `userdata` 还是 Android 的 F2FS，
在 `ios.sh` 铺好根之前不该打开。`XNU_UFS_ROOT_PARTITION` 同时置空，ADT 里的
`yukino-storage` 只发布 `read-only=1`，不给内核「可以挂载并修复」的错觉。

## 四点六、iOS 用户空间

用户空间不是从零写的：仓库里已经有一条完整的 `ios.sh` 流水线，MT6985 上验证过。

### 流水线

| 步骤 | 脚本 | 作用 |
|---|---|---|
| 1 | `build/fetch-ios.py fetch` | 下载钉死的 IPSW（`ipsw/source.json`：iPhone10,3，16.7.16 / 20H392，6,171,035,648 B，带 sha256） |
| 2 | `build/fetch-ios.py extract` | 按 manifest 的 `Digest` 只取 `OS`、`Cryptex1,SystemOS`、`Cryptex1,AppOS`、`DeviceTree` 四个组件 |
| 3 | `build/bootstrap-ios-tools.py` | 构建钉死的 APFS/HFS 工具（`apfs-fuse` 等） |
| 4 | `build/prepare-ios-root.py` | 用 `mk-hfs-root.py` 造 HFSX 根：GUI 目录、CPU 渲染器设置、`ios-root.conf` 指令、身份 |
| 5 | `build/check-ios-root.py` | 校验产物 |
| 6 | `fastboot flash userdata` | 写入 `userdata` 分区（**会清掉 Android 数据**） |

入口就是 `./ios.sh --device devices/realme/RE6022L1`。

### 本机需要补的三样

1. **`devices/realme/RE6022L1/ios-root.conf`**（本轮已加）：记录 `migration-complete`
   与 `setup-complete`，让首次开机不进迁移和 Setup。理由与 corot 相同——
   删掉 Setup.app 会让 dyld 在 `mobileactivationd`/`installd`/`backboardd` 那里
   加载失败，卡在白苹果。

2. **`userdata` 分区尺寸**：`prepare-ios-root.py` 默认只按内容 + 1 MiB 取整，
   不按分区大小；但刷写前必须确认镜像 ≤ 分区。尺寸只能从 GPT 读——
   `android_probe.c` 里那段 GPT 代码就是现成的，只是 `AB_PROBE_UFS` 现在是 0。

3. **XNU 侧的开关**：真正的 iOS 用户态要这些一起成立：
   - `yukino-ios-userland=1`（ADT 换成 iOS 身份，`prepare.c` 的 `ios_mode()`）
   - `yukino-root-partition=userdata` + `yukino-root-rw=1`
   - `XNU_UFS_ROOT_PARTITION := userdata`（镜像里发布根分区名）
   - `yukino-desktop=1`（开发桌面身份，否则 MobileGestalt 等缺失的 Apple 无线）

### 顺序（不能跳）

Android 现在占着 `userdata`。所以 iOS 用户空间必须排在
「XNU 能进 → UFS 能挂」之后，不能提前刷：

1. XNU 首次入场（trace 能读）
2. 只读挂载 `userdata`，确认 HFSX 能读、`/sbin/launchd` 能 exec
3. 打开写、跳过 Setup、身份
4. 若 launchd 卡在缺 Apple kext，再上 prelink（见 `concepts/prelink.md`）

### 现在能离线做的，已经做完了

| 项 | 结果 |
|---|---|
| IPSW | 6,171,035,648 B，SHA-256 `ece1194f…` 校验通过 |
| 组件 | `OS.dmg` 4.73 GB、`SystemOS.dmg` 2.74 GB、`AppOS.dmg` 10 MB、`DeviceTree.im4p` |
| 根镜像 | `/mnt/DSH-GO/XNU/ios-root/userdata.img`，**19,395,510,272 B（18.06 GiB）** |
| 内容 | HFSX、带日志、321,334 个条目、14.54 GiB 文件数据 |
| 校验 | `fsck_hfs` 通过（只读预检也过），SHA-256 `89f753c7…` |

### 这台 aarch64 主机上踩到的两个坑

1. `bootstrap-ios-tools.py` 的 pin 是 **amd64** 的 `cmake` 与 `hfsprogs` 包，
   在 aarch64 上连动态装载器都没有（`/lib64/ld-linux-x86-64.so.2` 不存在）。
   现在脚本会自动探测：pin 跑不起来就用主机上的等价工具（`cmake`、`g++`、
   `libfuse3-dev`、`hfsprogs`），**源码仍然按 pin 取**，实际用了哪套写进 `receipt.json`。
2. `build/hfs-image.c` 要求 `flock()` 成功才肯写镜像，而 `/mnt/DSH-GO` 是 FUSE，
   `flock` 直接返回 `ENOSYS`。现在只在真正「被别的进程持有锁」（`EWOULDBLOCK`）时拒绝，
   文件系统不支持锁不算占用。

### 还差的

`userdata` 现在还是 Android 的 F2FS，刷这张图会清掉手机里的数据；
而且 XNU 还没在实机跑起来，刷了也读不到。所以它暂且躺在 `/mnt` 里等。

## 五、明确不做的事

- **不猜 PSCI 亲和图**：亲和值没验证前只做单 CPU，`cpus=1` 写进 boot args。
- **不猜 UFS 固件 SMC**：`0xc2000276` 是 MT6985 侧验证过的命令字，
  MT6989 第一次启动只观察，不据此下结论。
- **不为了「看起来能跑」跳过校验**：XNU 侧每个资源都先对地址和长度，
  不匹配就拒绝，而不是硬写寄存器。
- **不动 Android 的引导链**：它已经能开机，回归成本太高。

## 六、下一步（阶段 1 入口）

阶段 0 的产物先看 `build.json`。通过之后：

1. `LK_XNU_BOOTSTRAP=1` + `XNU_BUNDLE=out/RE6022L1/xnu/linux/payload.bin` 重编引导器；
2. 菜单里点 XNU，抓 trace sidecar；
3. 如果死在 `yukino_display_prepare`，看 `display-reg` 的 7 个 bank 是否与
   `mt6989-display_resources.c` 一致；
4. 如果死在 entropy，看 `yukino-entropy` 的 `method-fid` 是否是 `0x8200026a`。

每一步都只改一个变量，保证日志能指认。

## 2026-12-12 阶段状态（对照上面的分阶段计划）

| 阶段 | 状态 | 证据 |
|---|---|---|
| 阶段 0：能编出来 | ✅ | CI 每轮全绿，当前 v68 = `9c9e10b`（镜像 sha256 `0254a2de…`） |
| 阶段 1：能进（LK → XNU） | ✅ | `T1 loop end`，startup 3104 条全跑完 |
| 阶段 2：控制台能画 | ✅ | `T3 screen`（SVE 修复后 `initialize_screen` 通过） |
| 阶段 3：能走完 Mach 层 | ✅ | `T9 vmrestrict`、`Ta kperf` |
| 阶段 4：进 BSD | 🔧 | `Td bsd_init` 之后 46 处检查点都可读；v57 跳过 `IORTC` 等待后，v59 已过 `vfsinit`/`amfi`/`socketinit`/`domaininit`，停在 `skywalk_init`；v60 起默认跳过它并给内部加了 7 个子步路标；v61 修掉 `sysctl_mib_init` 里 `ml_wait_max_cpus()` 的永久睡眠；v62/v63 把根挂载交给 VFS 并把 mockfs 编进内核；v67 实测 `mockfs st=22`（EINVAL）死循环，v68 在 `-DYUKINO_MOCKFS_RELAX=1` 下放开 `mockfs_check_macho`，待真机验证；真正的 iOS 根仍要只读 APFS |
| 阶段 5：存储与持久化日志 | ✅ | `YXNBLOG1` 在绝对块 119,648,512，热复位后仍可读 |
| 阶段 6：用户态 | ⬜ | 未开始 |

主机侧（不上机）阶段 2026-12-12 下午收口：macOS 参考内核两个档都产出了——非 LTO
（12,171,672 B）与 **LTO**（11,292,336 B，同 commit 两次 run 逐字节一致）、
prelink 候选集合已出（kext 目标 487 → LTO 参考 510 / 非 LTO 参考 595，主参考取后者）、
trustcache 与 receipt 已就位（`work/bundle/`）。

**读日志是现在的主要取证手段**：`su -c 'sh /mnt/Droidspaces/Ubuntu-24.04/root/XNU/输出/read-xnu-log.sh'`
（脚本用字面量块号 16777472，读够 512 块再丢空行，避开 MT 管理器的 32 位算术与 v58 起的 cursor/物理偏移不线性）。
