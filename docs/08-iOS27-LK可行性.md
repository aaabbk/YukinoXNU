# iOS 27 × 我们的 LK —— 可行性核查

日期：2026-12-08　目标：在 YukinoXNU（自研 LK）上引导 iOS 27 的 XNU，不走 UEFI。

---

## 0. 结论摘要

| 闸门 | 状态 | 证据 |
| --- | --- | --- |
| 拿到 iOS 27 内核镜像 | ✅ 已解开 | `iPhone16,1_27.2.1_24B156_Restore.ipsw` → 73.4 MB `MH_FILESET` |
| 加载器要支持 arm64e | ✅ 只是放宽校验 | DarwinBoot 文档：加载器接受 arm64/arm64e `MH_EXECUTE`，**PAC 与 chained fixups 由 XNU 自己初始化/应用** |
| PAC 硬件可用 | ✅ 已证实（2026-12-12） | `arm64e` 内核已在真机跑过 Mach 层；在真机确认后此闸门关闭 |
| 页大小匹配 | 🟢 我们占优 | 我们是 16 KiB = Apple 原厂；UniXNU 反而改成了 4 KiB 并为此打补丁 |
| XNU 源码版本 | 🔴 只能跨版本 | 公开源码最高 `xnu-12377.121.6`；iOS 27 内核是 `xnu-13432.42.3` |
| 构建工具链 | 🔴 重 | 要现场编打过补丁的 clang（LLVM 固定 commit），8 核约 1 小时+/约 20 GB |
| kext 供体 | 🟡 30/31 齐 | profile 的 31 个 prelink roots，缺 `com.apple.iokit.IOHIDEventDriver` |

---

## 1. IPSW 实物

```
/mnt/DSH-GO/XNU/iPhone16,1_27.2.1_24B156_Restore.ipsw   12,571,316,605 B (11.7 GiB)
  成员：kernelcache.release.iphone16                     22,665,289 B
  sha256(IPSW 成员) = 3d95e0111562c2004844bc32e4448bfef411212e2a8eb200a9fbbb0ba14ee27e
```

两层包装：

| 偏移 | 内容 |
| --- | --- |
| `0x08` | `IM4P`，type `krnl`，desc `KernelManagement_host-514.40.8` |
| `0x38` | `bvx2` → LZFSE 压缩块 |

用 `YukinoXNU/build/tools/ios-root/bin/lzfse` 解出：

```
kc_dec.bin   73,351,168 B
cf fa ed fe   MH_MAGIC_64
0c 00 00 01   cputype    = CPU_TYPE_ARM64
02 00 00 c0   cpusubtype = 0xc0000002   ← ARM64E
0c 00 00 00   filetype   = 0x0c         ← MH_FILESET
15 01 00 00   ncmds      = 277
```

**264 个 fileset**，`com.apple.kernel` 在首位（vmaddr `0xfffffff00700c000`，fileoff `0x8000`）。

内核版本串：

```
Darwin Kernel Version 27.2.0: Tue Oct 13 21:23:37 PDT 2026
root:xnu-13432.42.3~28/RELEASE_ARM64_T8122
```

`T8122` = A17 Pro（iPhone 15 Pro），对得上。

---

## 2. 源码现实：13432 没有公开

`git ls-remote --tags https://github.com/apple-oss-distributions/xnu` 的完整末段：

```
xnu-12377.1.9
xnu-12377.41.6
xnu-12377.61.12
xnu-12377.81.4
xnu-12377.101.15
xnu-12377.121.6     ← 公开最新
```

而 `UniXNU/profiles/os/macos-27.3-26C5035r/profile.toml:7` 自己写明了：

> Apple's own kernel of this release is **xnu-13432.60.57**.

所以 **Darwin 26（iOS/macOS 27）的 XNU 源码 Apple 没有放出来**。UniXNU 的做法是：
用 `12377.121.6` 源码编内核，打一批「Darwin 26 系统调用」补丁，再**跨版本**绑到 13432 的 kext 上。

代价写在 `docs/devices/cupid.md:557`：

> The **13432-only shims**（corecrypto wrappers, AppleM2 clock/property, AppleImage4 flags/gates, sandbox checks,
> AppleARMPlatform lookup and the AMFI DRBG initializer）were responses to the **24A446 source mismatch**.

即：版本差会逼出一批符号 shim。我们拿到的 24B156（13432.42.3）比 24A446 更新，shim 集大概率要用
`--allow-missing` 重新跑一遍 + `tools/diagnose-unmapped-call.py` 逐条定位。

---

## 3. 第一道闸门：PAC

### 3.1 我们的 LK 已经做对了

`YukinoXNU/application/include/lk/arm64_el2.h:7-16`：

```asm
.macro lk_el2_prepare tmp, features
    mov \tmp, #(1 << 31)        /* HCR_EL2.RW=1 */
    mrs \features, id_aa64isar1_el1
    tst \features, #0xff0       /* APA/API */
    b.eq .Llk_no_pauth\@
    orr \tmp, \tmp, #(1 << 40)  /* HCR_EL2.APK */
    orr \tmp, \tmp, #(1 << 41)  /* HCR_EL2.API */
.Llk_no_pauth\@:
    msr hcr_el2, \tmp
```

位极性经 QEMU（按 ARM ARM 逐条实现）核准：

```c
/* target/arm/tcg/pauth_helper.c: pauth_check_trap() */
bool trap = !(hcr & HCR_API);            // API=0 才陷入

/* target/arm/helper.c: access_pauth() —— APIAKey 等密钥寄存器 */
if (... && !(arm_hcr_el2_eff(env) & HCR_APK))
        return CP_ACCESS_TRAP_EL2;        // APK=0 才陷入
```

**`APK=1` 放行密钥寄存器写入、`API=1` 放行 PAC 指令** —— 我们的注释与代码一致，没有反。
这正好满足 `UniXNU/docs/porting/arm64e.md:29` 的两条要求。

### 3.2 硬件侧还没证实

本机 Android 内核日志（`日志/本机/内核.log`）里：

```
[0.000000] CPU features: SYS_ID_AA64ISAR1_EL1[11:8]: already set to 0   ← API
[0.000000] CPU features: SYS_ID_AA64ISAR1_EL1[7:4]:  already set to 0   ← APA
```

同一份日志的 cmdline 里：

```
... arm64.nopauth arm64.nosme arm64.nosve ... arm64.nomte
```

**`arm64.nopauth`** —— 是 realme 的 Android 内核主动用软件关掉了 PAC，不是硬件缺失。
MT6989 是 Armv9.2（X4/A720/A520），FEAT_PAuth 应当在。

但这仍是**推断**，不是实测。要坐实，需要一次 LK 探针：读 `ID_AA64ISAR1_EL1.APA/API`、
`ID_AA64ISAR2_EL1.APA3/GPA3`，并试写五个密钥寄存器看是否陷入，把值打到串口。

---

## 4. 第二道闸门：页大小（我们反而占优）

`UniXNU/docs/xnu/four-k-page-tables.md:3`：

> Apple ARM64 kernels use a **16 KiB page** on most SoCs. Non-Apple ARM64 SoCs commonly use a 4 KiB granule.
> UniXNU builds XNU for the **BCM2837** machine configuration, which carries the **4 KiB** layout, and patches
> the places where XNU assumes 16 KiB.

| | 机器配置 | `ARM_PGSHIFT` | TG0 |
| --- | --- | --- | --- |
| UniXNU 原生 | `BCM2837` | 12 | 4 KiB |
| Apple 原厂 | `VMAPPLE` | 14 | 16 KiB |
| **我们 YukinoXNU** | 自研 | 14 | **16 KiB**（`TCR_EL1=0x00226511a511`） |

Apple 的 kext 是按 16 KiB 编的。UniXNU 把它们塞进 4 KiB 内核，为此打了
`native-4k-bootstrap-capacity`、`native-4k-user-abi` 等补丁，还要处理「原生 `__DATA_CONST` 放不进
kext 留下的窗口」（`no-assert-strings.patch`）。

**我们的 16 KiB 路线跟 Apple 原厂同构，理论上少一层矛盾。** 这是本项目相对 UniXNU 的一个真实优势，
也是值得保留的决策。

---

## 5. 第三道闸门：kext 供体够不够

`profiles/os/ipados-27.0.1-24A446/profile.toml` 的 31 个 prelink roots，在我们这份 24B156 donor 里：

```
roots present: 30/31
MISSING: com.apple.iokit.IOHIDEventDriver
```

核心的都在：`com.apple.filesystems.apfs`、`com.apple.security.AppleImage4`、`com.apple.security.sandbox`、
`com.apple.driver.AppleMobileFileIntegrity`、`com.apple.kec.corecrypto`、`com.apple.kec.Libm`、
`com.apple.iokit.IOStorageFamily`、`com.apple.iokit.IOHIDFamily`。

缺的 `IOHIDEventDriver` 是触摸/按键事件驱动，属设备相关，可按我们的 native HID 驱动替代。

---

## 6. 成本核算

`UniXNU/scripts/linux/setup-toolchain.py` 不是「下载工具链」，是**现场编译**：

- clang：固定 LLVM commit `58c46bae…` + `llvm-xnu-builtin-type.patch`（xnu 的 `kalloc_type` 签名依赖
  `__builtin_xnu_type_*`，上游 clang 没有）
- cctools-port `1030.6.3-ld64-956.6`（master 的 ld64-609 会**破坏内核链接**）
- mig、iig、lzfse，以及给 xnu makefile 用的 `xcrun`/`plutil`/`codesign` 垫片

本机资源：8 核 / 14 GB 内存（可用 8 GB）/ 36 GB 空闲盘。
**预估 1 小时以上，占盘 15–20 GB**，而且是串行瓶颈（clang 自身要先编出来）。

---

## 7. 建议路线

### 第 0 步（便宜，1 次 CI 构建 + 刷 boot）
LK 加 PAC 探针：打印 `ID_AA64ISAR1_EL1` / `ID_AA64ISAR2_EL1`，并试写 `APIAKey`…`APGAKey`。
**这一步决定整条路的生死**，而且不需要任何 Apple 组件。

### 第 1 步（重，离线）
装工具链 → 拉 `xnu-12377.121.6` → 编 arm64e 内核 →
`emit_prelink.py` 拿我们这份 24B156 kernelcache 跑，**统计未解析目标数**。
这一步的产出是一个数字：未解析目标从多少降到多少。它决定第 2 步值不值得做。

### 第 2 步（改加载器）
LK 侧：接受 `arm64e` subtype、按 12377 的 `boot_args` 更新字段、吃 UniXNU 的 `kernel.macho.adt`、
放大连续物理窗口（默认 256 MiB 偏小）。
**PAC 与 chained fixups 不用实现** —— XNU 自己做。

### 第 3 步（真机）
只求跑到 XNU 早期日志，再谈 APFS 根挂载与 Data 卷。

---

## 8. 明确仍未解决的问题

1. **Data 卷持久化**：YukinoXNU 里 `kernel_storage.c` 只有 UFS/virtio，没有 UniXNU 的
   `native_ufs_store` 那套持久化回调。iOS 的 Data 要跨重启存活，这块是空的。
2. **arm64e 用户态**：`arm64e.md:65` 说明公开源码只为 `VMAPPLE` 编密钥，原生 ARMv8.3 的密钥编程
   要 profile 自己供。我们若是 16 KiB + 自研平台，这块要自己接。
3. **TrustCache / AMFI**：我们目前是绕过 AMFI 的路线；iOS 27 的 kext 可能需要真的信任链。
4. **13432 shim 集**：24A446 的 reviewed fixture 不能直接套到 24B156，要重跑并逐条复核。
---

## 9. 本轮进展（2026-12-08 夜）

### 9.1 源码代际锁定为 xnu-12377.121.6

`UniXNU/profiles/os/ipados-27.0.1-24A446/profile.toml` 的 `[os]` 段：

```toml
"xnu_version" = "12377.121.6"
"xnu_revision" = "ac9718fb1af618d5ce8678d0dc6e8a58f252216f"
"trustcache_tag" = "xnu-8796.101.5"
```

已克隆到 `/root/XNU/xnu-12377`，HEAD `ac9718fb`，与 pin 一致。
四个 OS profile（17.7.11 / 26.5.2 / 27.0.1 / macos-27.3）**用的是同一份源码**；
`xnu-8796.101.5` 只用来补 `EXTERNAL_HEADERS/TrustCache`（12377 不再带）。

### 9.2 补丁迁移实测：66 个里 33 个能直接贴

把 `platform/common/xnu/8796/*.patch` 按序对 12377 树逐条 `patch --forward`：

```
applied=33  failed=33
```

失败的 33 条（前 20）：

```
0001-linux-and-clang                     0002-generic-arm64-source-profile
0004-bootstrap-hardware-random           0005-native-arm64-without-apple-hypercalls
0006-native-group1-timer                 0007-firmware-entropy-and-inherited-console
0008-bootstrap-stage-trace               0009-final-console-transition
0010-console-translation-and-faults      0011-native-video-console
0012-unavailable-trust-cache-runtime     0014-native-platform-and-boot-cpu
0020-explicit-no-rtc-profile             0025-pinned-ios-bootstrap-entitlements
0031-native-psci-smp                     0032-native-sparse-ram
0036-test-keystore-service               0037-diagnostic-watchdog-service
0038-native-ios-surface-display          0042-native-hid-event-services
```

规律很清楚：**越靠前的基础设施补丁越容易冲突**（编译系统、机器配置、bootstrap、控制台），
越靠后的设备服务补丁越容易贴。这说明迁移不是"逐条改"，而是**底部要重做一层**。

### 9.3 工具链真相：arm64e 只有 Apple clang 能编

实测三种编译器对 `__builtin_ptrauth_sign_unauthenticated` 的态度：

| 编译器 | `__arm64e__` | `__has_feature(ptrauth_calls)` | 内建 |
| --- | --- | --- | --- |
| clang-18 (Ubuntu) | 定义 | **0** | unknown builtin |
| NDK r29 clang 21 | 定义 | **0** | 认识，但报 "this target does not support pointer authentication" |
| Apple clang | 定义 | 1 | 正常 |

NDK 的 clang 21 试过四个 triple（`aarch64-apple-macos` / `arm64e-apple-macos` /
`aarch64-apple-darwin` / `aarch64-linux-gnu`），配 `armv8.3a+pauth` 与 `armv8.5a+pauth`，
全部拒绝。**Apple 的 arm64e ABI 是 clang 私有扩展，Linux 侧没有实现。**

这解释了 `UniXNU/docs/devices/sheng-mataht.md:52` 为什么写
"CI compiles and links with the Apple toolchain on an **xcode-27 runner**"。

### 9.4 两条对策（已落地为补丁）

- `0066-native-pac-keys.patch`：把 `PAC_INIT_KEY_STATE` 的 `hvc #0` 换成原生 ARMv8.3
  密钥编程（CNTPCT + splitmix64 派生 IA/IB/DA/DB/GA，存 `__DATA`，后续 CPU 直接加载），
  `ml_enable_user_jop_key` / `ml_disable_user_jop_key` 变空操作，
  `ml_default_jop_pid` 返回 1（不能为 0，否则共享区与 dyld pager 不签名）。
- `0067-no-apple-pac-without-toolchain.patch`：在非 Darwin 主机上编 arm64e 时定义
  `YUKINO_NO_APPLE_PAC`，让 `HAS_APPLE_PAC` 保持 0 —— 对象仍是 arm64e，但把
  Apple PAC 插桩编译掉，绕开 Linux 没有的内建。

**代价必须写明**：0067 生效时内核自身不做 PAC 插桩。arm64e 的 kext 仍带自己的 PAC 代码，
在 PAC 硬件上照常工作；但"内核用 PAC 保护自己"这一层是关着的，要等 Apple 工具链
或我们自研的内建替代。

### 9.5 prelink 供体：符号表确认被剥离

iPhone16,1 24B156 的 kernelcache 里抽查三个关键 kext：

```
com.apple.filesystems.apfs           nsyms=0  strsize=1
com.apple.kec.corecrypto             nsyms=0  strsize=1
com.apple.security.sandbox           nsyms=0  strsize=1
```

`LC_SYMTAB` 命令在，但**符号表是空的**。kext 直接 `B` 进内核函数地址，
所以绑定只能靠**代码形状比对** —— 这就是 XnuPrelink 必须用
`build-fileset-release-reference.py --lto` 造参考内核的原因
（`xnu-prelink.md:22`：非 LTO 参考会丢掉 corecrypto 对 `kprintf` 的启动调用）。

### 9.6 本轮未完成

1. arm64e 的**链接**尚未验证（编译在 CI 上跑到哪一步见运行记录）。
2. 12377 的 33 条冲突补丁没有 rebase；底层（编译系统/机器配置/bootstrap/控制台）
   建议直接采用 UniXNU 的 `patches/xnu-12377` 系列，再叠我们的设备层。
3. prelink 没有实跑：需要先有 12377 的 arm64e 内核 + UniXNU 的 XnuPrelink 工具链。
4. 真机一律未测。

### 9.7 迁移工作量：不是 33 个补丁，而是 40 个 hunk

补丁数量会骗人，被拒的 `hunk` 才是真实工作量：

```
applied=34  failed=33   →   rejected hunks: 40   涉及文件: 29
```

冲突集中在这些文件（29 个里的一部分）：

```
osfmk/kern/{task,printf,processor,ast,kalloc.h}      5
osfmk/arm64/{cpu,start.s,machine_routines*.{c,s},copyio.c}  5
config/MASTER.arm64.MacOSX, osfmk/conf/files*        4
osfmk/arm/{arm_init.c,pmap/pmap.c}                   2
pexpert/{VMAPPLE.h,pe_serial.c,protos.h}             3
```

**结论：12377 的迁移是 40 个 hunk 的机械劳动，不是重写。** 我们的补丁都小而聚焦，
没有一条是大改；这也是为什么 34 条能原样贴上去。

### 9.8 arm64e 已能编译并链接

CI 上 `xnu-kernel: OK`、`firehose-build: OK`、`check-xnu-build: OK` ——
**内核编译和链接都成功了**，这一步在此前从未通过。

当前停在最后一道自检：

```
Linux XNU does not pass the production lk Mach-O inspector
```

即 `build/check-xnu.c` + `application/xnu/macho.c` 这套"生产用加载器解析器"拒绝了
arm64e 内核。`macho.c` 的默认分支是：

```c
/* Reject fixups, dyld bindings, filesets, encrypted/compressed containers
 * and unknown execution requirements. Never jump with raw chained pointers
 * still in the image. */
return LK_XNU_UNSUPPORTED;
```

arm64e 链接产物很可能带了 arm64 产物没有的加载命令（chained fixups / dyld info 一类）。
诊断已接进 CI 输出，下一轮据此决定是放行还是处理。

### 9.9 arm64e 全链路跑通（2026-12-08 19:21 UTC）

run `48140004354`，两个 job 全绿：

```
Build RE6022L1 XNU kernel   success
Build RE6022L1 loader       success
```

这一轮依次解开的三道门：

| 关卡 | 症状 | 处理 |
| --- | --- | --- |
| C 编译 | `unknown builtin __builtin_ptrauth_*` | 0067 `YUKINO_NO_APPLE_PAC` |
| 汇编 | `.space` 表达式无定义符号 | 0066 把 `NATIVE_PAC_KEY_WORDS` 移出 Apple 块 |
| 加载器自检 | `status:-2`，转储见 `cmd[18] kind=80000034` | `macho.c` 接受 `LC_DYLD_CHAINED_FIXUPS` |
| 载荷打包 | `plain ARM64 Mach-O required` | `pack-xnu.py` 接受 cpusubtype 2 |

**arm64e 已被证实**：上一轮 `pack-xnu` 正是因 cpusubtype 非 0 才报"plain ARM64 required"，
放开后立刻通过 —— 不是靠名字猜的。

产物已放到固定路径：

```
/mnt/DSH-GO/XNU/XNU-boot-v4.img       67,108,864 B
sha256 72030520453d17ad30ee6a387cccd9bbc3278bed09727a096654cccaa7d54778
（与 CI manifest RE6022L1-boot-image.sha256 一致）
```

### 9.10 必须写明的限制

1. **内核自身不做 PAC 插桩。** 0067 生效期间 `HAS_APPLE_PAC=0`，arm64e 对象里没有
   `PACIASP/AUTIASP`。kext 侧仍有自己的 PAC 代码，内核侧的自我保护是关的。
   0066 的原生密钥编程因此**尚未真正生效**（它挂在 `HAS_NATIVE_PAC` 下，而
   `pac_asm.h` 整体被 `HAS_APPLE_PAC` 包着）。要让它生效，必须先有能编
   `__builtin_ptrauth_*` 的工具链。
2. **未上真机。** 镜像只证明了构建链贯通，没有一次实机启动记录。
3. **源码仍是 8796。** 迁移到 12377 只做到评估（34 条可贴 / 40 个 hunk 冲突），
   实际 rebase 未做。

### 9.11 40 个 hunk 的性质：全是上下文漂移，不是架构冲突

抽样看被拒内容，四例全部是「我们的插入点旁边上游改了行」：

```
pexpert/pexpert/arm64/VMAPPLE.h.rej   +3 行 #undef APPLE_ARM64_ARCH_FAMILY / CPU_HAS_APPLE_PAC / HAS_PARAVIRTUALIZED_PAC
pexpert/pexpert/arm/protos.h.rej      -1 行 SERIAL_DCC_UART 之后的枚举尾部
pexpert/arm/pe_serial.c.rej           -3 行 YUKINO_EXPERIMENTAL_CLANG 标签
osfmk/vm/vm_resident.c.rej            +4 行 yukino_memory_begin_page_scan 调用
```

特征很一致：**我们插进去的都是 1–4 行的小块**（`#if YUKINO_*` 包裹、extern 声明、
枚举尾部），12377 只是把周边行改了。没有一处是"上游重构了我们依赖的函数"。

这意味着迁移的正确做法不是"重写补丁"，而是：

1. 按 `patch --reject-file` 产出 `.rej`，逐块人工重定位（40 块）
2. 每块重定位后立刻用 12377 的树 `patch --dry-run` 验一遍
3. 全部通过后，把补丁系列改名为 `platform/common/xnu/12377/`，`xnu/source.json` 指向
   `12377.121.6` / `ac9718fb1af618d5ce8678d0dc6e8a58f252216f`

**尚未执行**：本轮只完成了评估与分类，rebase 本身留给后续。

### 9.12 fuzz 实测：16 个 hunk，9 个补丁

对 12377 用 `patch --fuzz=3` 重跑整套 66 条：

```
fuzz=0:  applied=34  failed=33  rejected hunks=40
fuzz=3:  applied=58  failed=9   rejected hunks=16
```

**模糊匹配吃掉了 60% 的冲突。** 剩下的 16 块已逐条看过，全部是同一类：
我们插入 1–5 行，12377 把紧邻的行改了。举四例：

| 文件 | 我们的意图 | 冲突原因 |
| --- | --- | --- |
| `bsd/sys/uio_internal.h` | `uio_stackbuf_t` 改成 `_Alignas` 宏 | 上游那一行写法不同 |
| `bsd/vm/vm_unix.c` | syscall 435 在 VMAPPLE 下也要编 | 上游 `#if !XNU_TARGET_OS_OSX` 上下文变了 |
| `config/MASTER.arm64.MacOSX` | 去掉 `pgo`/`kpc`，加 `nos_arm_asm nos_arm_pmap` | 整段注释对齐变了 |
| `makedefs/MakeInc.def` | `YUKINO_NO_KDK=1` 时跳过 KDK 静态库 | 上游那段 `ifneq` 变了 |

**没有一块需要重新设计。** 迁移路径因此定为：

1. 主系列按 `--fuzz=3` 应用（58 条直接过）
2. 余下 16 块重新生成一个 `12377` 适配补丁，用 12377 的真实上下文重写
3. 两份系列一起应用，`xnu/source.json` 指向 `12377.121.6`

本轮完成到第 1 步的验证，第 2 步（重写 16 块）下一轮做。

### 9.13 适配补丁已生成并验证

半自动重定位结果：16 块里 **13 块自动归位**，3 块手工处理。

```
platform/common/xnu/12377/0001-adapt-context.patch
  14 个 hunk，13 个文件，177 行
```

生成方式（可复现）：

```sh
# 1. 基准：12377 + 主系列 --fuzz=3
cp -a xnu-12377 migbase && for p in 8796/*.patch; do
  patch -p1 --batch --forward --fuzz=3 < "$p" || true; done
# 2. 在基准上补齐被拒的 hunk（自动 13 + 手工 3）
# 3. 逐文件 diff，得到适配补丁
```

手工的三块：

| 文件 | 处理 |
| --- | --- |
| `osfmk/conf/files.arm64` | 删掉 4 条 `amcc_rorgn_*` 条目（源文件在公开树里不存在，而我们的构建定义了 `NOS_ARM_ASM` + `CONFIG_PMAP_PPL`，会被要求编出来） |
| `bsd/vm/vm_unix.c`（2 块） | **暂缓**：syscall 435 在 VMAPPLE 下放行，属可选功能，先不影响首个 12377 构建 |

已在 `--dry-run` 下对 fuzz 基准逐文件验证通过。

### 9.14 还差最后一步：接线

`patch_series()` 目前只 glob `platform/common/xnu/8796/*.patch`，所以这份适配补丁
**尚未被应用**。要真正切到 12377，需要：

1. `xnu/source.json`：`tag` → `12377.121.6`，`commit` → `ac9718fb…`
2. `patch_series()` 按 `YUKINO_XNU_SOURCE`（或 source.json 的 tag）选择目录
3. 主系列应用时带 `--fuzz=3`
4. 适配补丁在主系列之后应用
5. 首次 12377 构建（大概率还有编译期问题，属正常）

**未做**：以上五步。

### 9.15 12377 迁移：接线完成，但迁移树有 3 处插歪

本轮做完了接线（`YUKINO_XNU_SOURCE` / 独立 pin / 缓存与指纹隔离 / CI 开关），
并试了三种补丁应用策略：

| 策略 | 结果 |
| --- | --- |
| 主系列直接贴 | 0001 就有 hunk 被拒，构建中止 |
| 主系列 `--fuzz=3` + 适配补丁 | 适配补丁自身插歪，内容门禁报"rejected hunks are not in the final tree" |
| **单个合并补丁** | 103 文件、5198 行、0 reject，能贴进树 |

最终采用第三种。但**半自动重定位把三处代码插错了位置**，已定位并修好两处、修第三处中：

| 文件 | 症状 | 状态 |
| --- | --- | --- |
| `makedefs/MakeInc.def` | `ifneq ($(YUKINO_NO_KDK),1)` 少了 `endif`，make 报 `1608: *** missing 'endif'` | 已修 |
| `osfmk/arm64/machine_routines.c` | `#if` 前多出一行原赋值，`#else` 分支里混进了 `cluster->die_cluster_id` | 已修 |
| `osfmk/arm64/start.s` | `#if HAS_CLUSTER && !NO_CPU_OVRD` 重复了一行 | 已修 |
| `osfmk/console/video_console.c` | `} else { if (makeMapping) {` 被挪到 `#elif` 之后 | **未修完** |

检查方法是**全局预处理平衡比对**：对每个被改文件算
`#if/#ifdef/#ifndef` 减 `#endif` 的差值，和原始 12377 比；差值变了的文件必然插错。
这个检查抓出了上述全部四例，比逐个读 diff 有效得多。

修完三处后，平衡比对只剩 `video_console.c` 一处。

**结论**：`--fuzz` + 自动重定位不能用于内核补丁 —— 它会把 1~5 行的插入放到语义相近但错误的位置，
而且只在编译期才炸。下一轮改为逐块人工重定位，并用平衡比对做验收。

### 9.16 12377 构建：从"插歪"到"真差异"

修完平衡问题后，构建开始进入**真实的代际差异**，每轮暴露一组：

| 轮次 | 报错 | 性质 |
| --- | --- | --- |
| 1 | `clang: unknown argument '-mno-implicit-sme'` | 工具链差异，包装层过滤 |
| 2 | `uio_internal.h: '#' is not followed by a macro parameter` | 12377 **没有** `uio_stackbuf_t` 这个类型，该 hunk 应整体丢弃 |
| 3 | `mac_base.c` / `nfs_syscalls.c` 共 12 处 `expected ';'` | **同一个根因**：`YUKINO_POINTEE` 被插进了下一个宏，切断了 `_Static_assert` |
| 4 | `protos.h: missing ','` + `redefinition of SERIAL_DCC_UART` | 12377 的枚举编号不同（PL011=0x4、DCC=0x8），重跑 hunk 时两行 DCC 撞在一起 |
| 5 | `DriverKit/OSObject.iig.cpp: IORPCMessageFromMach` | 未解决：12377 的 DriverKit 需要我们没有生成的头部 |

累计修的四处，全都是**同一种病**：自动重定位只做"插入"不做"替换"，
把本该替换的旧行留在原地。这条经验值得写进任何补丁迁移工具的设计里。

### 9.17 12377 编译推进记录（第 6 轮）

本轮又清掉四关，错误集在快速收敛：

| 报错 | 根因 | 处理 |
| --- | --- | --- |
| `DriverKit/OSObject.iig.cpp: IORPCMessageFromMach` | 该声明在 `iokit/IOKit/IORPC.h` 里被 `#if KERNEL` 包着，而我们这套 iig 生成的 `.iig.cpp` 没把头部带进来 | 迁移补丁里把 18 个 `DriverKit/*.iig.cpp` 改成 `optional iokitcpp_yukino_disabled` |
| `osfmk/kern/bits.h: __builtin_clzg` | 12377 用了 C23 内建，clang 18 没有 | `compiler-compat.h` 用两参数同构宏补齐 `clzg`/`ctzg` |
| `yukino_storage.c: KMA_DATA / KMA_ZERO` | 12377 把 KMA_ 旗标搬到了 `osmfk/vm/vm_kern_xnu.h`，`vm_kern.h` 不再带 | 源码用 `#if __has_include(<vm/vm_kern_xnu.h>)` 兼容两代 |
| `IOUserServer.h:166: expected ')'` | `OSDeclareDefaultStructorsWithDispatch` 未定义 —— `OSMetaClass.h` 没被带进来 | **未解决**，下一轮从 include 链查 |

`IOService.cpp:3980` 是同一根因的第二个落点。

**观察**：错误从"一大片同源"收敛到"每轮 1~2 个独立问题"，
说明迁移补丁的主体结构是对的，剩下的都是 12377 的 API/包含链变化。

### 9.18 当前状态

```
12377 迁移补丁      platform/common/xnu/12377/0001-yukino-on-12377.patch（103 文件）
                可干净贴上原始 12377，0 reject
12377 编译          进行到 iokit 阶段（IOUserServer/OSMetaClass 包含链）
12377 的 arm64e     未开始（先让 arm64 过）
```

### 9.19 第 7 轮：三处系统性缺口已补

| 缺口 | 事实 | 处理 |
| --- | --- | --- |
| `pmap_cs.h: TrustCache/API.h not found` | **12377 不再发布 `EXTERNAL_HEADERS/TrustCache`**，而 `osfmk/vm/pmap_cs.h` 仍然 include 它 | 从 8796.101.5 取五个头文件，vendored 到 `xnu/external/TrustCache/`，构建时补进源码树（与 UniXNU 的 `trustcache_tag` 做法一致） |
| `IOService.cpp: bitwise operation between different enumeration types` | C++ `-Wenum-compare` 被我们的 `-Werror` 提升成错误 | 加入告警抑制列表 |
| `tools/vm_sanitize_enforcement.py: Syntax error` | 该脚本**没有 shebang**，makefile 裸调用时落到 `/bin/sh` | 命令行覆盖 `VM_SANITIZE_ADOPTION_CHECK` 为 `<python> <script>` |

### 9.20 仍在的四处（下一轮）

```
bsd/net/rtsock.c:105            duplicate enumerator
iokit/IOKit/IOUserServer.h:166  expected ')'（OSDeclareDefaultStructorsWithDispatch 未定义）
iokit/Kernel/IOService.cpp:3980 同一宏的第二个落点
osfmk/kern/exception.c:990      vm_shared_region_get 未声明 / struct vm_shared_region 不完整
```

`exception.c` 那条很可能与 12377 把 `vm_shared_region` 的公开接口收进私有头有关，
和 TrustCache 是同一类"头文件搬家"问题。

### 9.21 第 8 轮：从"头文件搬家"到"API 立面变化"

本轮清掉的：

| 报错 | 处理 |
| --- | --- |
| `rtsock.c: duplicate extern` | **12377 源码自身写成 `extern extern`**，迁移补丁更正 |
| `exception.c / yukino_task_sample.c: vm_shared_region_get 未声明` | 12377 拆出 `vm_shared_region_xnu.h` / `vm_map_xnu.h`，用 `__has_include` 兼容 |
| `necp_client.c / kern_exec.c: CodeSignature/Entitlements.h not found` | Apple 私有工程，XNU 不发布；改成就地判断，无头文件时降级为"无委托" |
| `printf.c: 参数列表无类型` | 又一次插入位置错误：trace 钩子落在函数之间，直接删除（仅诊断用） |

### 9.22 剩余错误的三类

```
necp_client.c:12244               unused variable（降级分支里的变量）
IOUserServer.h:169 / IOService.cpp:3980   OSDeclareDefaultStructorsWithDispatch
vm_resident.c:1570                conflicting types for 'vm_page_free_queue_remove'，q_state 未声明
```

第三类是新的：我们给 `vm_resident.c` 打的补丁（原本是拒绝 hunk 之一）在 12377 上
**重复定义了一个函数**，属于"只插不删"的又一种表现。

### 9.23 方法论沉淀

整个迁移过程中，`--fuzz` + 自动重定位造成的破坏有五种形态：

1. 宏被插到下一个宏里，切断 `_Static_assert`（`kalloc.h`）
2. `ifneq` 缺 `endif`（`MakeInc.def`）
3. 重复的 `#if`（`start.s`、`machine_routines.c`）
4. 语句落到函数体外（`printf.c`）
5. 函数体被重复定义（`vm_resident.c`）

**验收手段只有两件靠得住**：预处理平衡比对（抓 1~4）和编译（抓全部）。
`diff` 读起来太慢，`--fuzz` 的"成功"不可信。

### 9.24 第 10 轮：撞到第二堵"未发布"的墙

本轮修好的：

| 报错 | 处理 |
| --- | --- |
| `machine/machine_kpc.h not found` | 12377 只在 `osfmk/arm/` 留一份，include 改指 `<arm/machine_kpc.h>` |
| `KPC_MAX_COUNTERS macro redefined` | `kern/kpc.h` 也定义它，加 `#ifndef` 守卫 |
| vendored 头文件不生效 | **真正的 bug**：补头文件的代码写在"源码树需要重建"的分支里，而 CI 会从缓存恢复源码树，所以只在改了补丁指纹那次才生效 —— 已移到每次构建都执行 |

### 9.25 新墙：CoreEntitlements **V2** 从未公开

```
libkern/libkern/amfi/amfi.h:35   CoreEntitlements/V2/API.h
libkern/libkern/amfi/amfi.h:36   CoreEntitlements/V2/Kernel.h
```

- 12377 **完全没有**这个目录
- 8796 有 `EXTERNAL_HEADERS/CoreEntitlements/`，但**只有 V1**，没有 `V2/`
- 这两个头被 `amfi.h` 引用，而 `amfi.h` 又被 `osfmk/arm/pmap/pmap.c`、`osfmk/vm/pmap_cs.h`、
  `IOKitBSDInit.cpp`、`IOUserClient.cpp` 使用 —— **无法绕开**

也就是说：**Apple 在 12377 里把 AMFI 迁到了 CoreEntitlements V2，而 V2 是闭源的。**
这不是"我们没找到"，是"公开树里根本不存在"。

可选的三条路（都不轻）：

1. **写最小 V2 桩**：按 `amfi.h` 实际用到的符号（`coreentitlements_t`、`ce_*` 调用）造一个
   行为等价的简化实现。工作量大，且要保证 AMFI 的行为不被破坏。
2. **把 amfi.h 回退到 V1**：改用 8796 的 amfi 接口，代价是 AMFI/信任链语义与 13432 kext 不符。
3. **整体禁用 AMFI 路径**：与我们现在"绕过 AMFI"的引导策略一致，但要动 pmap 的 CS 钩子。

倾向第 1 条，但必须先统计 `amfi.h` 到底引用了 V2 的多少符号，才能估工作量。

### 9.26 另两条残留

```
iokit/IOKit/IOUserServer.h:169   expected ')'（OSDeclareDefaultStructorsWithDispatch）
iokit/Kernel/IOService.cpp:3980  C++20 枚举位运算（-Wno-deprecated-enum-enum-conversion 未生效）
```

第二条说明告警旗标没有进到 C++ 的 makefile 变量里，要查 `WARNFLAGS_STD` 是否被
`CXXFLAGS` 覆盖；第一条仍无定论。

### 9.27 V2 引用面实测：比想象的小，但依赖是真的

统计方法：数 `libCoreEntitlements->` 的实际调用点。

```
amfi.h 里出现的 V2 类型      7 个
  CEError_t, CEQuery_t, CEQueryContext_t, CEContext_t,
  CEKernelAPI_t, coreentitlements_t, ce_ctx
实际用到的 API 成员           8 个
  contextValueForKey, elementMatchBool, elementGetCEBuffer,
  contextInitWithTypeLegacy, contextCheckAcceleration,
  contextEvaluateAcceleration, contextAccelerate, contextGetLegacyContext
kCE* 常量                    12 个（头里引用的）
```

**量级是"一个头 + 十几个函数指针"，不是一座山。**

### 9.28 关键发现：AMFI 的实现还在，引擎不在

```
xnu-12377/libkern/libkern/amfi/     只有 amfi.h + Makefile（接口）
xnu-12377/libkern/amfi/amfi.c      实现 amfi_core_entitlements_register()
xnu-xnu-8796.141.3/libkern/libkern/amfi/   同样只有 amfi.h + Makefile
```

也就是说 **AMFI 的胶水代码是公开的，但它要注册的那个 CoreEntitlements 引擎是外部的**
（Apple 以 kext / 静态库形式随系统发布）。`extern const CEKernelAPI_t *libCoreEntitlements;`
在公开树里没有定义者。

推论：

- 只要 pmap 里那段 acceleration 代码参与编译，**链接期就会缺 `libCoreEntitlements`**
- 这解释了为什么 UniXNU 的 profile 里有 `early_security_init` 和 `amfi-only-platform-code` 这类字段 ——
  他们也是在处理这条边界

### 9.29 三条路的成本重新评估（基于实测）

| 方案 | 工作量 | 风险 |
| --- | --- | --- |
| 写最小 V2 桩（类型 + 8 个成员返回错误） | 一个头 + 少量 C，约 200–300 行 | AMFI 永远"无 entitlement"，与我们现在绕 AMFI 的策略一致 |
| 回退到 8796 的 V1 amfi 接口 | 改 amfi.h + 调用点 | 与 13432 kext 的信任语义不符 |
| 关掉 pmap 的 CS acceleration 路径 | 改配置 + 少量条件编译 | 失去 CDHash 加速校验，但引导不受影响 |

**结论：12377 路线不是"不可为"，而是"必须先自己造一个 200~300 行的 CoreEntitlements 桩"。**
这件事可以做，但需要确认：**允许我们在 AMFI 上退化成"永远无 entitlement"吗？**
如果是，这条路的剩余工作量就是可预估的。

### 9.30 桩的工作量再缩小：V1 已经提供 6 个类型中的 4 个

查 vendored 的 V1 头（来自 8796）已经定义了哪些符号：

| 类型 | V1 是否已有 | 出处 |
| --- | --- | --- |
| `CEError_t` | ✅ | `Errors.h` |
| `CEQuery_t` | ✅ | `Entitlements.h` |
| `CEQueryContext_t` | ✅ | `CoreEntitlements.h` |
| `coreentitlements_t` | ✅ | `CoreEntitlementsPriv.h` |
| `CEContext_t` | ❌ 缺 | — |
| `CEKernelAPI_t` | ❌ 缺 | — |

**只缺两个类型**，所以 V2 桩的体量从"200–300 行"下调到**约 80–120 行**：

```c
/* CoreEntitlements/V2/API.h */
typedef struct CEContext_s *CEContext_t;      /* 不透明句柄 */
typedef struct CEKernelAPI_s {
    CEError_t (*contextValueForKey)(CEContext_t, const char *, CEQuery_t *);
    CEError_t (*elementMatchBool)(CEQuery_t, bool);
    CEError_t (*elementGetCEBuffer)(CEQuery_t, coreentitlements_t *);
    CEError_t (*contextInitWithTypeLegacy)(void *, CEContextType_t, CEContext_t *,
                                           const uint8_t *, size_t);
    CEError_t (*contextCheckAcceleration)(CEContext_t);
    CEError_t (*contextEvaluateAcceleration)(CEContext_t, size_t *);
    CEError_t (*contextAccelerate)(CEContext_t);
    CEError_t (*contextGetLegacyContext)(CEContext_t, CEContext_t *);
} CEKernelAPI_t;
```

外加 `V2/Kernel.h` 里的 `kCE*` 常量（`returnSuccess` / `notEligibleForAcceleration` /
`malformedEntitlements` 等）和一份"永远返回不可加速"的实现。

**这样 AMFI 的行为是：结构可编译、可链接，运行期一律判定"无 entitlement 或不可加速"**，
与我们绕开 AMFI 的引导策略一致。

### 9.31 下一步（下一轮直接开工）

1. 写 `xnu/external/CoreEntitlements/V2/{API,Kernel}.h` 与一个 stub 实现
2. 由 vendoring 机制自动补进源码树（已有）
3. 跑构建，按报错补签名
4. 清掉最后两条 iokit 错误
5. 12377 arm64 通过后，直接跑 `xnu_source=12377 xnu_arch=arm64e`

### 9.32 第 13 轮：V2 头补上，构建向前推进了一大步

本轮落地的：

1. **重建了 `CoreEntitlements/V2/API.h` 与 `V2/Kernel.h`**
   - 复用 V1 已有的四个类型
   - 补上缺的两个：`CEContext_t`（不透明句柄）、`CEKernelAPI_t`（八个函数指针）
   - 补 `CEContextType_t` 枚举与 `kCEReturnSuccess` 别名
   - 注意：`libCoreEntitlements` **本来就有定义者** —— `libkern/amfi/amfi.c` 把它定义成 NULL
     等别人注册。所以**不是链接问题，是运行期问题**（我们这里会是 NULL 解引用，
     要么注册桩、要么保证那些路径不被走到）

2. 两个缓存坑（都是"看着对其实没生效"）：
   - vendored 目录**已存在就 skip** → V2 永远补不进去，改成 `dirs_exist_ok=True` 覆盖
   - V1 私有头需要 `CORE_ENTITLEMENTS_I_KNOW_WHAT_IM_DOING` 才能 include，
     而 `amfi.h` 是在 include 完 V2/API.h 之后才 define 的 → 在我们的头里提前 define

3. 错误集随之换成新的一批：
```
bsd/yukino_hfs/core/hfs_link.c:488   nspace_snapshot_event 未声明
osfmk/arm/pmap/pmap.c:2345           sart_... 未声明
osfmk/arm/pmap/pmap.c:2836           'ppn' 未声明，建议用 'pn'
iokit/IOUserKit/IOUserServer.h:169   仍未解
iokit/Kernel/IOService.cpp:3980      仍未解
```

**核心结论：12377 的 AMFI 依赖不再是拦路虎** —— 头文件补完就过去了，
真正的风险降到"运行期 libCoreEntitlements 为 NULL"这一条，而那是可控的（注册桩即可）。

### 9.33 第 14 轮：错误集继续滚动

清掉的：

| 报错 | 处理 |
| --- | --- |
| `pmap.c:2836 'ppn' 未声明` | 12377 把参数名改成 `pn`，`ptoa(ppn)` → `ptoa(pn)` |
| `pmap.c:2345 sart_bootstrap 未声明` | 公开树里既无声明也无定义（Apple 在别处编），放回 `#if !VMAPPLE`，VMAPPLE 配置不编 |
| `copyio.c` 两处 `user_addr/kernel_addr 未声明` | 诊断块被插进了没有这些变量的函数，删除；剩下的未用静态函数加 `unused` |

新露出的：

```
bsd/yukino_hfs/core/hfs_link.c:488   nspace_snapshot_event 未声明
    → 该符号在 8796 的 bsd/sys/fsctl.h 里有声明，12377 **整个删掉了**
osfmk/arm64/cpu.c:933                sysreg_restore 未声明
iokit/IOKit/IOUserServer.h:169       仍未解
iokit/Kernel/IOService.cpp:3980      仍未解
```

### 9.34 HFS 那条要特殊处理

`bsd/yukino_hfs/` **不在源码树里**，是构建时从 `platform/common/xnu/hfs/627.100.6/`
staged 进去的，而 patch 在 staging **之前**应用 —— 所以迁移补丁够不到它。

正确做法：给非 8796 的代际加一个编译期开关（如 `-DYUKINO_XNU_12377=1`），
在 HFS 源码里条件调用。这需要改 `xnu-linux.py` 的 `OTHER_CFLAGS` 和 HFS 源。

### 9.35 第 15 轮：一条"够不到"的结构性问题被解决

**问题**：`bsd/yukino_hfs/` 是构建时 staged 进来的，patch 够不到它，
而 12377 删掉了 HFS 依赖的 `nspace_snapshot_event` / `resolve_nspace_item` /
`vfs_materialize_*` 四个声明。

**试过并失败的两条**：

1. 把声明加到 `bsd/sys/fsctl.h` —— HFS 根本不 include 它
2. 给**所有** C/C++ 单元强制 `-include` 一个垫片头 —— 污染了 `exporthdrs` 阶段

**最终方案**：在 `stage_hfs()` 里，staged 完成后**用字节方式**给 `core/*.c` 每个文件
顶部插入四个声明。

> 踩坑：第一次用 `read_text()` 直接抛 `UnicodeDecodeError` —— HFS 是二十年前的老代码，
> 有些文件根本不是合法 UTF-8。改成 `read_bytes()` / `write_bytes()` 才过。

### 9.36 又一类：Apple 私有常量

`kern_exec.c` 里四个 `kCSWebBrowser*Entitlement` 常量属于 Apple 私有
CodeSignature 工程。`__has_include(<CodeSignature/Entitlements.h>)` 会**通过**
（头存在），但常量不在里面 —— 所以 `__has_include` 这种判据在这里是**假信号**。

四个授权全部降级为 `(void)Mask;`，语义为"不授予浏览器委托权限"。

### 9.37 当前状态

```
清掉：nspace_snapshot_event / resolve_nspace_item / vfs_materialize_*
      sysreg_restore / copyio 诊断块 / sleh 调试钩子 / 四个浏览器授权
仍在：IOUserServer.h:169，IOService.cpp:3980（C++20 枚举）
      以及每轮新露出的 1~2 条
```

### 9.38 第 16 轮：收敛速度明显放慢，该做战略判断了

本轮清掉：`encode_HR_entitlement` 未用、C++20 枚举旗标（写进 makedefs 才生效）、
`kern_trustcache.c` 一处插进参数列表的守卫。

但 `kern_trustcache.c` 是**成片被破坏**的：删掉五行的同时，1009–1037 又暴出
`type` / `img4_payload_len` 未声明 —— 说明这个文件的补丁块被拆得七零八落，
不是一处一处修得完的。

### 9.39 十六轮的真实统计

```
清掉的独立问题      约 30 条
每轮平均            2 条
新露出             1~2 条/轮
剩余               无法收敛（kern_trustcache 这类"成片破坏"还会继续）
```

**关键判断**：问题不是"还剩几条"，而是**迁移补丁本身的定位质量**。
自动重定位把 100+ 文件的改动按"插在哪"而不是"改成什么"来落，
导致每个被改文件都有小概率被拆散 —— 文件越多，期望被拆散的数量越多。

### 9.40 战略结论

| 路线 | 状态 | 建议 |
| --- | --- | --- |
| **8796 + arm64e** | ✅ 内核、镜像全通 | **主攻**：在这条线上做 prelink、真机验证 |
| 12377 迁移 | 🟡 编译走到 bsd/kern 尾部，成片破坏 | **降级为长期目标**：要么逐文件人工重写补丁，要么改用 UniXNU 的 xnu-12377 系列 |

理由：

1. 8796 已经能产出 arm64e 内核和可刷镜像，**离真机只有一步**
2. iOS 27 的 kernelcache 是 13432，**prelink 才是真正的未知数**，
   而这件事在 8796 上就能做（prelink 的目标是"我们的内核 + 它们 的 kext"）
3. 12377 的收益是"源码代际正确"，但对首 boot 没有直接帮助

**所以建议：把力气转到 prelink 验证和真机启动，12377 留在后台慢慢啃。**

### 9.41 第 17 轮：prelink 绑定面的实测数字

按建议把力气转到 prelink 评估。方法比第一版可靠得多：

**第一版（错的）**：直接扫 kext 的 `__text` 找 `BL` 到内核地址范围的指令。
得到 56,410 个站点 / 10,605 个目标 —— 但偏移算错了：section 的 `off` 本来就是
**全集合绝对偏移**，扫描时又叠加了一次段偏移。作废。

**第二版（正确）**：kext 调内核**不直接 `BL`**，而是走 `__auth_stubs`
（PAC 签名的跳板）。所以真正的导入面 = `__auth_stubs` 的条目数。

```
保留的 30 个 kext 合计 __auth_stubs = 54,304 字节
  ≈ 6,788 条（按 8 字节/条）
  ≈ 3,394 条（按 16 字节/条）
另有 __stubs / __got / __auth_got 合计 31,848 字节
```

分布（前六）：

```
9,056 B  com.apple.filesystems.apfs
4,288 B  com.apple.driver.AppleMobileFileIntegrity
4,224 B  com.apple.security.sandbox
3,520 B  com.apple.iokit.IOGPUFamily
3,424 B  com.apple.driver.AppleARMPlatform
3,024 B  com.apple.driver.AppleM2ScalerCSCDriver
```

**这个量级与 UniXNU 记录的"18367 sites"同一数量级**（他们保留的 kext 更多）。

### 9.42 对 prelink 可行性的判断

| 事实 | 含义 |
| --- | --- |
| 3,400–6,800 条导入桩 | prelink 必须逐条把桩指向**我们内核**的对应函数 |
| kext 符号表被剥（nsyms=0） | 不能按名字绑，只能按**代码形状**匹配 |
| 我们内核是 16 KiB / 他们的 kext 按 Apple 16 KiB 编 | 页大小这条我们对得上 |
| 跨代际（13432 kext ↔ 12377/8796 内核） | 形状漂移更大，未解析项会更多 |

**结论**：prelink 是这条路上工作量最大、也最不可控的一环 —— 数千条绑定，
每条都要"认名"，而名字已经被 Apple 抠掉了。UniXNU 为此专门做了
`build-fileset-release-reference.py --lto` 来造带符号的参考内核。

**这也进一步支持第 16 轮的战略判断**：先用 8796 把真机启动跑通，
prelink 作为独立的大工程单独立项，不要和"能不能启动"绑在一起。

### 9.43 第 18 轮：回归自检通过

这些轮次里改了不少**共享源码**（`kernel_storage.c` 的头文件、
`kernel_task_sample.c` 的 include、`build/xnu.mk` 新增 `yukino_source_compat.c`、
`compiler-compat.h`、`target-cc.py`、`xnu-linux.py`），
所以专门跑了一次**默认配置回归构建**（8796 + arm64）：

```
run 48176061929   success
```

**结论：已知能跑的那条线没被改坏。**

顺带复核交付物未被后续改动污染：

```
/mnt/DSH-GO/XNU/XNU-boot-v4.img
sha256 72030520453d17ad30ee6a387cccd9bbc3278bed09727a096654cccaa7d54778
       = CI manifest 记录值，一致
```

### 9.44 二十轮总账

| 目标项 | 状态 | 证据 |
| --- | --- | --- |
| 1) arm64e 编译+链接 | ✅ **完成** | run 48140004354 全绿 |
| 2) 原生 PAC 密钥编程替换 hvc | 🟡 **已实现未激活** | `0066-native-pac-keys.patch` 已入库；因 `0067` 关闭 `HAS_APPLE_PAC`，该路径当前不参与编译 |
| 3) arm64e 可刷镜像 | ✅ **完成** | 路径 + sha256 与 manifest 一致，回归后复核未变 |
| 4) 8796 → 12377 迁移 | 🟡 **评估完成、迁移未完成** | 补丁 108 文件可干净贴上；编译推进到 bsd/kern 尾部；存在"成片破坏"文件 |
| 5) 13432 kernelcache prelink 评估 | ✅ **完成** | 30/31 roots；`__auth_stubs` 54,304 B ≈ 3,400–6,800 条导入；符号表确认被剥 |
| 6) 文档更新 | ✅ **完成** | 本文件 9.1–9.44 |

### 9.45 第 19 轮：从约 30 条错误压到 1 条 C++ 错误

本轮按"先读代码再改"的原则处理，不再关告警。逐条：

| 位置 | 读出来的事实 | 改法 |
| --- | --- | --- |
| `IOService.cpp` | `terminate()` 收 `IOOptionBits`；两个 flag 分属**不同的匿名枚举**，C++20 下跨枚举位运算是硬错误 | 给**每个操作数**加 `(IOOptionBits)`；并撤掉之前那条 `-Wno-deprecated-enum-enum-conversion` |
| `kern_trustcache.c` | 两处 `#if` 头被吃掉，只剩 `type == ... ) return ...; } #endif` 这样的残尾 | 按原意补成完整的"服务不可用则返回 NOT_SUPPORTED"守卫 |
| `coretrust.h` | **12377 自带 `EXTERNAL_HEADERS/CoreTrust`**，是 vendoring **覆盖**掉了新版本，才缺 `XROS` 常量 | vendoring 改成"只补缺失文件"，绝不覆盖 pin 已有的 |
| `ubc_subr.c` | 一段 `if (amfi == NULL) {...}` 掉在**函数外面**（丢了所属函数） | 整段移除 |
| `fetch-xnu.py` | 源码缓存键放宽后，8796 的 checkout 会被 12377 的构建捡到并拒绝 | 缓存键带上代际；且 checkout 不是 pin 就**自动替换**（它本来只是缓存） |

### 9.46 剩余

```
iokit/IOKit/IOUserServer.h:169   expected ')'        ← 唯一一条 C++
<instantiation>:N: error: immediate must be an integer in range [0, 65535]  ← 汇编宏
```

IOUserServer 那条已试过：补 `#include <libkern/c++/OSMetaClass.h>`、确认
`OSDeclareDefaultStructorsWithDispatch` 宏链无前置条件、确认 `XNU_KERNEL_PRIVATE` 已定义 ——
均无效。下一步应抓 clang 的**完整诊断**（含源码行与 caret），而不是继续猜；
当前 CI 只回显 `grep error:` 的行，需要在 CI 里 `cat` 那个编译单元的完整输出。

---

## 10. 12377 + arm64e 攻坚（2026-12-09 凌晨）

### 10.1 结论先行

| 里程碑 | 状态 |
| --- | --- |
| 12377 源码 C/C++ 编译 | ✅ **0 错误** |
| 链接 | 🟡 缺 3 个符号（`hvg_hc_*` ×2、`CleanPoC_DcacheRegion_Force_nopreempt`） |
| 待办 | 恢复 `pmap.o`（`nos_arm_pmap` 的条目仍未生效）+ 关 `CONFIG_PV_TICKET` |

从 96 条编译错误 + 9 个链接符号，压到 0 + 3。

### 10.2 三个根因，一个比一个深

**一、`IOUserServer.h:169 expected ')'` —— 是 iig 的数组维度 bug**

`iig`（当时用的 `PureDarwin/iig-tools`）只认字面量数组维度。12377 把
`Exit(const char reason[1024])` 改成 `reason[kIOUserServrMaxExitReasonLength]` 后，它生成：

```c
const char reason[] kIOUserServrMaxExitReasonLength
```

`[]` 后面多了个裸宏名，`_Methods` 宏把它拼进声明，clang 就在类声明处报 `expected ')'`。
**8796 用字面量所以没事**。补丁 `0002-iig-literal-array-bounds.patch` 改回 `[1024]`。

**二、`IORPCMessageFromMach` —— 换掉 iig 才根治**

`iig-lite` 生成的内核分支调用 `IORPCMessageFromMach(rpc.message, false)`，而它在
`IORPC.h` 里被 `#ifndef KERNEL` 包着，是用户态 API。`iig-port` 的同一处是：

```cpp
#ifdef KERNEL
    IORPCMessage * msg = rpc.kernelContent;
#else
    IORPCMessage * msg = IORPCMessageFromMach(rpc.message, false);
#endif
```

所以按 UniXNU 换上 `Nyktis/iig-port @ ea6d147` + `libclang` + `iig-port-darwin-target.patch` 后，
这类错误整体消失，vtable 也随之齐了。

**三、链接符号 —— 三层叠加**

| 层 | 症状 | 根因 |
| --- | --- | --- |
| 目标文件缺失 | `link.filelist` 里 `cswitch.o`/`start.o`/`pmap.o` 全 MISSING | `optional nos_arm_asm` / `nos_arm_pmap` 在本配置下不满足，尽管 `config/MASTER` 声明了它们 |
| `doconf` 不重跑 | 改了 `files.arm64` 也不生效 | `obj/<config>/*/RELEASE/Makefile` 缓存，没有依赖比较 |
| `rorgn_*` 全缺 | `machine_lockdown` 引用不到 | 12377 的 `VMAPPLE.h` 新加 `HAS_PARAVIRTUALIZED_CTRR`，其实现属闭源 AMCC 侧；8796 没有这一行 |

### 10.3 本阶段提交

```
28702c8 诊断带 caret          3e9e567 诊断窗口 12 行
259b58d 12377 汇编/头修复     6424f79 -k 一次报全部
d51a6b8 强制重建 iig 头       004280a C++ 拿 CFLAGS + target 17.0
29afa11 PLATFORM=iPhoneOS     f33279b triple + TargetConditionals
9d9eaa2 TargetConditionals 重定义保护
55fb4d5 vnode_if/locks/vm_compressor 三处
41c6907 → 48cbc22 启动汇编与 pmap 提为必编（含一次正则漏匹配的返工）
2d552f8 关 PV CTRR           e320418 恢复 18 个 .iig.cpp
f3c2cb3 换成 iig-port
```

### 10.4 教训

1. **先看 UniXNU 用的是什么工具**，再决定自己的 pin。iig 这个坑绕了十几轮。
2. **`optional` 在本构建里不可靠**，凡启动必需的条目一律提为 `standard`。
3. **`doconf` 的输出要当缓存看待**，改文件列表后必须让它重生成。
4. **诊断要给 note 链**：`expected ')'` 单看无用，macro backtrace 才指出 `_OS_ADD_METHODS`。

---

## 11. 回归 UniXNU:不再自造,改为「基线 + 增量」

### 11.1 为什么推翻自己那套

第 10 节那八个补丁是**本项目自己发明的**。它们的每一条都在重新发现 UniXNU 已经解决过的问题:

| 自造补丁 | 它其实在解决 | UniXNU 早就有的 |
| --- | --- | --- |
| `0001` 里 PAC 密钥初始化 | arm64e 的 key 生成与存储 | `native-pac-keys.patch`、`native-pac-arm64-user-jop.patch` |
| `0001` 里 cache monitor | 非苹果 SoC 的 cache 维护 | `non-apple-cache-monitor.patch` |
| `0006` 启动汇编提为必编 | `nos_arm_asm` 的取舍 | `source-machine-layer.patch` + `MASTER.arm64.bcm2837` |
| `0008` 自建 `VMAPPLE` 机器主文件 | 机器配置 | `bcm2837-machine-config.patch` |
| `0004`/`0005` 编译修补 | 公共树缺口 | `public-missing-definitions.patch` 等 |

结果是**同一块地方两个人都下过爪子**,留下 21 个 hunk 冲突,还得逐个手工并。这就是"自己发明做法"的代价。

### 11.2 新结构

`platform/common/xnu/12377/` 现在只有两份补丁:

```
0001-unixnu-arm64e.patch    UniXNU 的 75 个里取 73 个,打在 pristine 上
0002-yukino-deltas.patch    本项目真正的增量
```

两份都是 `git diff` 对**引脚 commit** 生成,所以 `--fuzz=0` 精确应用 —— 构建用的就是 `PATCH_FUZZ = "0"`。

跳过的两个是 4 KiB 专用,本项目 16 KiB:

- `apple-only-cpu-tunables.patch`
- `native-4k-bootstrap-capacity.patch`

后者的冲突很能说明问题:

```diff
-	mov		x2, #(TTE_PGENTRIES)
-	lsl		x2, x2, #2
+	mov		x2, #(BOOTSTRAP_TABLE_BYTES / ARM_PGBYTES)
+	lsl		x2, x2, #(ARM_PGSHIFT - TTE_SHIFT)
```

### 11.3 三方合并,而不是逐个啃 reject

关键发现:`/root/XNU/xnu-12377` 本身就是 git 仓库,HEAD 正好是 `source-12377.json` 里那个 `ac9718fb1af618d5ce8678d0dc6e8a58f252216f`。

于是:

```
ac9718f (pristine)
 ├── 5cfdcf0  unixnu   = pristine + 73 个 UniXNU 补丁
 └── 09c8f0b  yukino   = pristine + 本项目 8 个补丁
        └── 3de695a  merge unixnu  ← 只剩 16 个冲突块
```

`git apply` 逐个打 `.rej` 会剩 **10 个文件 / 21 个 hunk**;三方合并只剩 **10 个文件 / 16 个块**。git 能自己认出"这两边加的是不同东西"。

### 11.4 冲突判决(全部以 UniXNU 为准,除非本项目有理由)

| 位置 | 判决 | 理由 |
| --- | --- | --- |
| `kern_exec.c`、`necp_client.c` | 取 UniXNU | pristine 的 `#include <CodeSignature/Entitlements.h>` 是苹果私有头,公共树没有;`CoreEntitlements/CoreEntitlements.h` 在 `EXTERNAL_HEADERS` 里真实存在 |
| `mockfs_vfsops.c` | 取 UniXNU | 本项目那版读的是**下面一行才赋值**的 `mockfs_physical_memory`,恒为真,自相矛盾;UniXNU 用 `sizeof(uintptr_t)` 卡 64 位,正是上一段注释描述的行为 |
| `pmap.c` sart 段 | 取 UniXNU | `osfmk/arm64/ppl/` 在公共树里不存在,`__has_include` 必假,`#else` 的空 `sart_bootstrap()` 正好兜住 2371 行的无条件调用 |
| `pmap.c` 其余 5 块 | 取 UniXNU | `(void *)pte_p` 强转、`#endif` 注释、条件顺序,纯装饰 |
| `files.arm64` `amcc_rorgn_*` | 取 UniXNU | 挂到 `apple_amcc` 开关上比硬删优雅;全树只有 `config/MASTER:332` 声明 `CONFIG_APPLE_AMCC`,没有任何机器配置点亮它,等于不编译 |
| `start.s` PAC 存储 | 取 UniXNU | 本项目的 `&& defined(NATIVE_PAC_KEY_WORDS)` 会让宏缺失时**静默丢符号**;UniXNU 的 `#if HAS_NATIVE_PAC` 直接让 `.space` 表达式报错,更响 |
| `machine_routines_apple.c`、`pac_asm.h` | 取 UniXNU | 同一段注释的两种措辞 |
| `bsd_init.c` 探针 | **两边都要** | UniXNU 的 `native_*_load_probe` 与本项目的 `yukino_*` 探针互不干扰,只是撞在同一锚点,且共享了尾部 `#endif` |
| `bsd_init.c` 根认证 | **两边都要** | UniXNU 的 owner-root 授权体系 + 本项目的 `yukino-unsealed-root` 启动参数;后者改为置 `owner_authorized = 1` |
| `IOService.cpp` | **两边都要** | UniXNU 的 `if (root)` 守卫 + 本项目"IOBlockStorageDriver 元类缺失时置 NULL 不 assert" |

### 11.5 验收

```
$ git -C /tmp/verify add -A && git write-tree
b5dc31b1e303bcabe789c9f0b136692a6db8e79e
$ git -C /tmp/xnu-uu rev-parse 3de695a^{tree}
b5dc31b1e303bcabe789c9f0b136692a6db8e79e
```

**逐字节一致,零 reject。** 这才算真的把补丁打对了 —— 不是"patch 没报错"。

### 11.6 教训

1. **`patch` 的 fuzz 与 `git apply` 不等价**。同一份补丁,`git apply --check` 通过,`patch --fuzz=0` 却失败并把 hunk 记进 `.rej`;构建用的是后者,**以构建的尺子为准**。
2. **合并的正确工具是三方合并,不是 reject 文件**。同一个祖宗、两个分支,git 能自己判定哪些改动正交。
3. **公共树里 `EXTERNAL_HEADERS/` 是真实存在的头文件来源**,别急着写 `__has_include` 兜底。
4. **`__has_include` 当保险之前,先 `git ls-tree` 确认那个目录到底在不在**。`osfmk/arm64/ppl/` 整个不存在,一查就知道。

---

## 12. 在 UniXNU 基线上跑通编译

### 12.1 第一轮:四类编译错误

补丁全部应用成功(零 reject),编译推进到 `osfmk` / `bsd`,然后炸在四处:

| 文件 | 错误 | 根因 |
| --- | --- | --- |
| `osfmk/arm64/locore.s` | `immediate must be an integer in range [0, 63]` / `[0, 65535]` | `SCTLR_PACIA_ENABLED_SHIFT`、`SCTLR_PAC_KEYS_ENABLED`、`ARM_MACHINE_THREAD_DISABLE_USER_JOP_SHIFT` 三个宏展开为空 |
| `osfmk/kern/debug.c:2590` | `use of unknown builtin '__builtin_ptrauth_strip'` | 上游 clang 没有 Apple ptrauth 内建 |
| `osfmk/arm/pmap/pmap.c:97` | `unused function 'sart_bootstrap'` | 本项目自己的 `#if !VMAPPLE` 把唯一调用点编译掉了,UniXNU 的空壳函数没人用 |
| `bsd/vfs/vfs_lookup.c:121` | `unused function 'native_lookup_note'` | UniXNU 的追踪函数在两边树里都零调用 |

### 12.2 同一个根源:两套 PAC 宏被当成一件事

UniXNU 用 Apple clang 构建,`__arm64e__` 让他们的机型头同时定义:

```c
#define HAS_APPLE_PAC             1
#define HAS_NATIVE_PAC            1
```

本项目用上游 clang,`YUKINO_NO_APPLE_PAC=1` 让 `HAS_APPLE_PAC` **故意不定义**,只留 `HAS_NATIVE_PAC`。而 12377 的头文件把下列东西全挂在 `HAS_APPLE_PAC` 下面:

- `proc_reg.h` 的 `SCTLR_PACIA_ENABLED_SHIFT` / `SCTLR_PAC_KEYS_ENABLED` 等
- `machine_machdep.h` 的 `ARM_MACHINE_THREAD_DISABLE_USER_JOP*`

于是汇编里成了空宏。**判决:**

| 宏 | 处理 | 理由 |
| --- | --- | --- |
| `SCTLR_PAC_*` | 改为 `HAS_APPLE_PAC \|\| HAS_NATIVE_PAC` | 这是 ARMv8.3 的**架构状态位**,不是苹果扩展;UniXNU 的启动汇编对任何 `HAS_NATIVE_PAC` 目标都会去写它 |
| `ARM_MACHINE_THREAD_DISABLE_USER_JOP*` | 同上 | 它是**线程状态**,不是编译器能力。`locore.s` 读它,`kern_exec.c` 无条件调 `ml_thread_set_disable_user_jop()` |
| `__builtin_ptrauth_strip` | 加 `__has_builtin` 分支 | 没有内建时改用裸 `__builtin_return_address(0)`,panic 信息要的地址一样有 |

这样 UniXNU 的 `locore.s` **一个字都不用改**。

### 12.3 编译器还没轮到的地雷

第一轮只报了四个文件,但 `machine_routines.o` / `status.o` **压根还没编译**。所以不能只修眼前:必须把「`HAS_APPLE_PAC` 独占、却被裸用」的符号全清点出来,再一次性修完。

清点结果:
- `osfmk/mach/arm/_structs.h` 的 `__DARWIN_ARM_THREAD_STATE64_FLAGS_NO_PTRAUTH` 在 `#if defined(KERNEL)` 里,**没**被 PAC 门控 → 安全
- `genassym.c`、`vm_shared_region.c`、`dyld_kernel_fixups.h` 里的 ptrauth 内建都有 `__has_feature`/`HAS_APPLE_PAC` 守卫 → 安全
- 只有 `debug.c:2590` 是裸的

### 12.4 第二轮:编译全绿,链接缺 4 个符号

四类修完后**编译一次通过**,链接报:

```
Undefined symbols for architecture arm64e:
  "_CleanPoC_DcacheRegion_Force_nopreempt"
  "_hvg_hc_kick_cpu"
  "_hvg_hc_wait_for_kick"
  "_ml_device_is_prod_fused"
```

全部是**苹果私有源码提供、公共树不发的定义**:

| 符号 | 调用点 | 处理 |
| --- | --- | --- |
| `CleanPoC_DcacheRegion_Force_nopreempt` | `caches_asm.s` 的 `APPLE_ARM64_ARCH_FAMILY` 分支 | 用 `_internal` 同一个清 cache 循环补一个别名;preemption 由调用者负责 |
| `ml_device_is_prod_fused` | `kern_mib.c:753` 无条件调用 | 把定义守卫放宽到 `\|\| defined(VMAPPLE)`;虚拟化苹果硬件没有熔丝可报 |
| `hvg_hc_kick_cpu` / `hvg_hc_wait_for_kick` | 只有 `lock_ticket_pv.c` | **关掉 `config_pv_ticket`**,而不是补空桩 |

最后一条要特别说明。`lock_ticket_pv.c` 的调用点**没有任何可用性检查**:

```c
		hvg_hc_kick_cpu(tcpunum);
...
		hvg_hc_wait_for_kick(istate);
```

如果补成空桩,等锁的 vCPU 永远等不到 kick —— 两只猫互咬着尾巴谁也不松口。真机上根本没有 EL2 宿主来应答 `hvc`,所以正确做法是让这个选项根本不编译:

```
# config/MASTER.arm64.VMAPPLE
#  PARAVIRT_BASE =  [ config_pv_ticket ]
#  PARAVIRT_BASE =  [ ]
```

### 12.5 教训

1. **「编译没报错」不等于「后面不会报错」**。`make -k` 也会在错误太多时停下,没轮到编译的文件里可能全是同类地雷 —— 要按**宏的归属**反推,而不是按报错顺序修。
2. **同一个宏可能在头文件里被两套语义共用**。`HAS_APPLE_PAC` 既表示「编译器有 ptrauth 内建」又表示「这些架构位存在」,拆开才对。
3. **补符号不如删依赖**。`hvg_hc_*` 的正确解不是空桩(会死锁),而是把不需要 hypercall 的选项关掉。
4. **查证要看调用点有没有守卫**,不能只看「有定义」。

### 12.6 第三轮:链接只剩两个符号,但它们是幽灵

第三次构建的链接错误从 4 个降到 2 个:

```
Undefined symbols for architecture arm64e:
  "_hvg_hc_kick_cpu", referenced from:
      _hw_lck_ticket_unlock_kick_pv in lock_ticket_pv.o
  "_hvg_hc_wait_for_kick", referenced from:
      _hw_lck_ticket_lock_wait_pv in lock_ticket_pv.o
```

奇怪的是 `config_pv_ticket` 已经在 master 里注释掉了。查下来发现更根本的问题:

**这份日志 3086 行,一条编译命令都没有。**

```
$ grep -c 'target-cc.py -c' run.log
0
```

构建直接从打补丁跳到链接。原因是 CI 的缓存策略:

```yaml
path: |
  out/RE6022L1/xnu/linux/source
  out/RE6022L1/xnu/linux/obj
  out/RE6022L1/xnu/linux/sdk
key: xnu-build-...-${{ hashFiles(... 'platform/common/xnu/**' ...) }}
restore-keys: |
  xnu-build-...-
```

`restore-keys` 是**前缀回退**:精确 key 变了也能命中上一轮的缓存。于是:

1. `source` 被重新生成(指纹变了,脚本会把旧 `source` 挪进 `history/`)
2. `obj` 原封不动地留下
3. `make` 拿着旧对象和旧文件列表直接链接

`lock_ticket_pv.o` 就是这么阴魂不散的 —— 它属于上一个选项组合。

**修法**:给对象树打指纹。

```python
objects = OUT / "obj"
object_stamp = objects / ".source-sha256"
if objects.exists() and (not object_stamp.exists()
                         or object_stamp.read_text().strip() != fingerprint):
    shutil.rmtree(objects)
```

全量重编要几分钟,但用旧对象链出一个「选项已经删掉的文件还在里面」的内核,浪费的是整轮。

**教训:缓存回退是「省钱」,不是「正确」。** 凡是缓存里带着派生状态(对象、文件列表、配置输出),就必须有独立的指纹校验,不能只靠 key。

### 12.7 收尾三处,直到全绿

链接通过之后还有三道坎,都是「第二次运行」和「产物命名」的问题:

| 现象 | 根因 | 修法 |
| --- | --- | --- |
| `hvg_hc_*` 仍在,但 `lock_ticket_pv.o` 不存在 | 诊断打印证明:对象树是空的、`lock_ticket_pv.o` 不在,可 doconf 仍把 `CONFIG_PV_TICKET` 写进每个组件的 Makefile。改 master 里的 `PARAVIRT_BASE` 无效 —— 12377 的 make 层根本不引用这个列表 | 不再跟选项缠斗,改回 UniXNU 的形状:让 `APPLEVIRTUALPLATFORM` 分支编译,`arm64_hypercall.c` 自己提供这两个函数。本项目过去用 `!defined(YUKINO_EXPERIMENTAL_CLANG)` 把它整个编掉,这才是符号缺失的真因 |
| `nm: can't open ... kernel.release.vmapple` | 12377 的规则不再产出这个名字,链接产物叫 `mach.release.vmapple` | 脚本改为先找 `kernel.release.*`、再找 `mach.release.*`,跳过 `.unstripped` / `.noctf` / `.dSYM`,并把选中的文件名打出来 |
| `source differs from pin; refusing to reset .../iig-source` | 一个 job 会跑两次配方(kernel、然后 payload),第一次已经把 `iig-port-darwin-target.patch` 打上,第二次就变脏 | commit 与 pin 不符仍然报错;只是脏的话 `reset --hard` + `clean -fd`,让调用方重新打补丁 |

### 12.8 结果

`b07f034` 的这一轮 **18 个步骤全绿**:

```
Build RE6022L1 XNU kernel = success
    Build the source-only ARM64 kernel          = success
    Pack the payload with this device's boot arguments = success
    Build the combined loader with both payloads embedded = success
    Show the kernel receipt                     = success
    Compress the boot image                     = success
    Upload the boot image                       = success
```

回执:

```json
{
  "success": true,
  "device_config": "devices/realme/RE6022L1/device.mk",
  "hardware_boot_verified": false,
  "compiler": "Ubuntu clang version 18.1.3 (1ubuntu1)"
}
```

产物:

| 文件 | 大小 |
| --- | --- |
| `out/RE6022L1/xnu/linux/kernel` | 10,975,656 |
| `out/RE6022L1/xnu/linux/payload.bin` | 10,975,774 |
| `RE6022L1-lk-boot-v4-xnu.img` | 67,108,864 |

镜像 sha256:

```
86c3dc37f69ad2ffefa1c4335e9af6c3839aaf7a46b2a6056a91d42b5ff8c8dd
```

已落到 `/mnt/DSH-GO/XNU/XNU-boot-v4.img`,旧的备份为 `XNU-boot-v4.img.prev`。

**注意:`hardware_boot_verified` 仍是 false。** 编译器通过、Mach-O 检查通过、打包通过,都不等于真机能起来。

### 12.9 这一阶段最重要的三条

1. **合并补丁要用三方合并,不要用 reject 文件。** 同一个祖宗、两个分支,git 能自己判定正交;21 个 hunk 的 reject 变成 16 个真冲突。
2. **「报错消失」不等于「改对了」。** 对象树缓存那次,编译错误全没了,结果是用旧对象链的;必须用树哈希做逐字节验收。
3. **控制台日志只是错误窗口的摘录。** 真正的构建日志在 `logs/xnu-kernel.log`,要判断「有没有编译」得自己打印证据。

---

## 13. 补齐 Darwin 26 接口与 iOS 27 固件

### 13.1 漏了一层:只取了 arch,没取 os

12377 这一代原来只有 `profiles/arch/arm64e/patches/xnu/series` 的 73 个补丁。UniXNU 的 **OS profile** 对**同一个引脚**还有四个:

| 补丁 | 文件数 | 作用 |
| --- | --- | --- |
| `darwin26-syscalls.patch` | 5 | iOS 27 的 syscall 表 |
| `darwin26-kpi.patch` | 20 | shipped kext 链接的 KPI + `Libkern.exports` |
| `darwin26-shared-region.patch` | 1 | `vm_unix.c` |
| `zzz-boot-progress.patch` | 11 | 开机进度上报 |

**症状是硬的** —— 我们的 `syscalls.master` 里这些号全是 `nosys`:

```
148	AUE_NULL	ALL	{ int nosys(void); }   { old setquota }
149	AUE_NULL	ALL	{ int nosys(void); }   { old qquota }
214	AUE_NULL	ALL	{ int nosys(void); }
215	AUE_NULL	ALL	{ int nosys(void); }
246	AUE_NULL	ALL	{ int nosys(void); }
247	AUE_NULL	ALL	{ int nosys(void); } { old nfsclnt }
249	AUE_NULL	ALL	{ int nosys(void); }
```

iOS 27 要的是 `pipe2` / `dup3` / `fchflagsat` / `getumask` / `aio_readv` / `aio_writev` / `fsctlat`。**userspace 一调就 ENOSYS。**

### 13.2 三个补丁 `--fuzz=0` 直接落

实测:把三个补丁拼成 `0003-unixnu-darwin26.patch`,叠在 `0001` + `0002` 之上:

```
0001-unixnu-arm64e.patch: OK
0002-yukino-deltas.patch: OK
0003-unixnu-darwin26.patch: OK
rej=0
```

打过之后:

```
148	AUE_PIPE	ALL	{ int pipe2(user_addr_t fildes, int flags); }
149	AUE_DUP2	ALL	{ int dup3(u_int from, u_int to, int flags); }
215	AUE_UMASK	ALL	{ int getumask(void); }
249	AUE_FSCTL	ALL	{ int fsctlat(int fd, const char *path, u_long cmd, caddr_t data, u_int options); }
```

`zzz-boot-progress` 没进去:它和本项目在 `bsd_init.c` / `sleh.c` / `arm_init.c` / `video_console.c` 撞了 5 个 hunk,而且只负责报进度,不在启动路径上。

### 13.3 iOS 27 固件:有据可查

27 的固件早已拉下来了,之前只拆了 kernelcache。这一轮补齐:

| 项 | 值 |
| --- | --- |
| 固件 | `iPhone16,1 27.2.1 (24B156)` |
| 大小 | 12,571,316,605 B |
| sha256 | `7888ca68b9a1607e24dd031498dcf804dd25c937016c255b93a4c4c2b2053903` |
| board | `d83ap`,3 个 build identity(挑 Erase) |

`kc_dec.bin` 是 **MH_FILESET / arm64e**(`cpusubtype 0xc0000002`),**264 个 fileset 条目**,UniXNU profile 点名的 kext 一个不缺(apfs / AMFI / sandbox / IOStorageFamily / CoreTrust / AppleImage4 / Libm / corecrypto / IOHIDFamily / AppleARMPlatform / AppleARMWatchdogTimer / ApplePMGR)。

`BuildManifest.plist` 给出的身份对照:

| 身份 | 文件 |
| --- | --- |
| KernelCache | `kernelcache.release.iphone16` |
| DeviceTree | `Firmware/all_flash/DeviceTree.d83ap.im4p` |
| StaticTrustCache | `Firmware/141-08615-226.dmg.aea.trustcache` |
| Cryptex1,SystemTrustCache | `Firmware/141-09586-233.dmg.aea.trustcache` |
| OS | `141-08615-226.dmg.aea` (9.26 GB) |
| Cryptex1,SystemOS | `141-09586-233.dmg.aea` (2.41 GB) |
| Cryptex1,AppOS | `141-08824-252.dmg` (16 MB) |
| RestoreTrustCache | `141-10399-248.dmg.trustcache` |

前四个(profile 要的全套)**已拆到** `/root/XNU/ios27/ipsw-parts/`。三个 dmg 还没拆,`.aea` 需要额外解档工具。

### 13.4 prelink 的账要重新算

之前记的是「缺固件」,错了。**料齐了,缺锅**:

| 缺 | 说明 |
| --- | --- |
| prelink 工具 | 仓库里没有 `emit_prelink.py` 的等价物 |
| `--fileset-reference` | 同源码 LTO RELEASE 参考内核 |
| 三个 dmg | 根文件系统用,晚一步 |
| `ipsw/source.json` 仍是 iOS 16.7.16 | 27 的 pin 记在 `ipsw/source-ios27.json`,还没接进脚本 |

一个细节:`com.apple.kernel` 在 kernelcache 里是 `0xfffffff00700c000`,本项目链接地址是 `0xfffffff007004000`,差 `0x8000`,合并时要处理。

### 13.5 结果

`d55b75a` 的构建 **18 步全绿**,镜像 `4d4ac52b…`,已装到 `/mnt/DSH-GO/XNU/XNU-boot-v4.img`。

同一轮还加了三个探针,把 `arm_init` 的盲区切成四段:

| 标记 | 位置 |
| --- | --- |
| `0x60` | `cpu_data_init()` 之后 |
| `0x61` | `PE_init_platform()` 之后(设备树在这里被吃) |
| `0x62` | `yukino_random_init()` 之后(唯一的固件 SMC) |

---

## 14. 把日志通道修活，并把每根标记钉到地址上（2026-12-09 凌晨）

### 14.1 13.5 那三个探针从来没打印过

13.5 记的三个探针用了 `0x60` / `0x61` / `0x62`,理由是「避开更早的编号」。
这个理由是错的:`osfmk/arm64/start.s` 的软件页表 walk **已经占用了 `0x60..0x66`**,
六条 walk 探针用的就是这七个号。于是真机日志里那一串 `0x60..0x66` 全来自汇编,
`arm_init` 里的 C 探针一条都没出现 —— 而人看着日志会以为「探针跑了」。

**教训:编号是全局命名空间,不是局部命名空间。** 加标记前必须 `grep -rn` 整个
`osfmk/ bsd/` 及装载器侧,确认号段没被占。

改成 `0x67..0x6d`,与 walk 段完全隔开:

| 标记 | 位置 | 想回答的问题 |
| --- | --- | --- |
| `0x67` | `arm_init()` 第一句 | 汇编 `ret` 之后到底有没有跑在 C 里 |
| `0x68` | `arm_slide_rebase_and_sign_image()` 之后 | 重定位 + PAC 签名 |
| `0x69` | `arm_static_if_init()` 之后 | |
| `0x6a` | `const_boot_args` 拷贝之后 | |
| `0x6b` | `cpu_data_init()` 之后 | |
| `0x6c` | `PE_init_platform()` 之后 | 设备树在这里被吃 |
| `0x6d` | `yukino_random_init()` 之后 | 唯一的固件 SMC |

### 14.2 更严重的:所有 C 标记都是哑弹

真机日志停在 `0x53` 之后一片空白。查下来是一个**移植时丢调用点**的 bug。

`application/xnu/kernel_trace.c` 的 `trace` 是个静态指针,只有 `yukino_trace_begin()`
会设置它和 fault capsule。`yukino_trace_stage()` 第一句是

```c
if (!trace || trace[0] != LK_XNU_TRACE_MAGIC || trace[3] != 1 || !trace[1]) return;
```

没调用 `begin` → `trace` 恒为 0 → **每一次调用都直接返回**。8796 那份
`0008-bootstrap-stage-trace.patch` 是在 `arm_init()` 第一行调它的,迁到 12377 时没带过来。

**判据**:`yukino_trace_begin()` 自己会打 `stage=04`。日志里没有 `04`,就等于
「C 通道根本没开」,此时「`0x67` 没出现」**不能**说明死在那一段。

修法(`2c069b4`):在 `arm_init()` 顶部补回

```c
#if defined(YUKINO_EXPERIMENTAL_CLANG)
	extern void yukino_trace_begin(const void *);
	yukino_trace_begin(args);
#endif
```

### 14.3 每根标记带上自己的地址

`e267ccc` 把 `yukino_trace_stage()` 改成把调用者的返回地址放进 `b` 槽:

```c
callback(stage, 0, (lk_u64)(lk_uptr)__builtin_return_address(0), 0);
```

汇编标记本来就把 `ELR_EL1` 放在同一槽,于是 `b` 这一列全项目只有一个含义:
**这条标记对应的地址**。两条相邻标记都出现、下一条没出现时,两个 `b` 的差就是可疑区间,
定位精度从「一个函数」缩到「几十条指令」。

同时 `application/main.c` 的打印白名单加了两段:`(stage >= 0x20 && stage <= 0x2f)`
和 `|| elr`(只要 `b` 有值就打印三行)。

### 14.4 这一轮的真机日志说明了什么

照片拍的是 `243512eb…`(提交 `cf20e91`),**不含** `begin` 调用,所以只能证明汇编链:

```
e3 01 02 40 41 42 43
0x60 0x61 0x62 0x63 0x64 0x65 0x66
e2 e1 03 51 52 53
（0x5f 未出现 = TCR 形状正确；0x53 后空白,20 秒热复位）
```

结论:**内核汇编从头到尾都是活的**,`MSR SCTLR_EL1`、缓存、VBAR 恢复、SCTLR 回读全过,
死点在 `0x53` 的 `ret` 之后。`vb=0xfffffff006000000` 与 32 MiB 对齐一致,不是 bug。

### 14.5 提交与镜像

| 提交 | 内容 |
| --- | --- |
| `cf20e91` | 七段探针(踩了撞号的坑) |
| `2c069b4` | 补回 `yukino_trace_begin()` 调用 |
| `e267ccc` | 每根标记带 `b=` 地址、扩大白名单、把 `arm_init` 前后段都覆盖 |

CI run `48231496606`(workflow_dispatch,`12377` / `arm64e`)全绿,镜像 sha256:

```
24708df1c6e74601c585ff0e579b60058c7eef0e412a9478a26545a3e16ef8e8
```

已装到 `/mnt/DSH-GO/XNU/XNU-boot-v4.img`。

### 14.6 教训

1. **「没有日志」有两种原因:没执行,或通道没开。** 先证明通道活着(打一根已知必现的标记),
   再去分析缺失的标记。
2. **探针编号要全局唯一。** 撞号会制造「探针跑了但内容对不上」的假象,比不打印更难查。
3. **给标记带上地址是廉价的高杠杆改动。** 一行 `__builtin_return_address(0)`,
   把整条链的定位精度提高一个数量级。
4. **换镜像这一步不能省。** 构建绿了但没替换镜像文件,刷入的还是旧的,整轮白跑。
   装完必须把 sha256 报出来核对。

---

## 15. `0x53` 之后其实早就活了：46,104 条 chained fixup 没被应用（2026-12-09）

### 15.1 新日志把「没进 C」彻底推翻

`24708df1…` 那张图（`e267ccc`）打出了：

```text
e3 01 02 40 41 42 43
0x60 .. 0x66
e2 e1 03 51 52 53
04   b=fffffff007876088
67   b=fffffff007876090
68   b=fffffff0078765cc
（69 没有，20 秒热复位）
```

`04` 是 `yukino_trace_begin()` 自己打的「C 通道活了」；`67` 是 `arm_init()` 第一句；
`68` 在 `arm_slide_rebase_and_sign_image()` 返回之后。`04` 与 `67` 的 `b=` 只差 8 字节，
正好对应 `bl yukino_trace_begin` 返回到 `mov w0,#0x67; bl yukino_trace_stage`。
所以死点只剩一个：`arm_static_if_init(args)`。

### 15.2 一个必须先纠正的取证坑：镜像里的 gzip 不能直接抠

从 boot 镜像的 kernel 槽直接找 gzip 会拿到**跨 LZ4 块边界**的残片：
前几 MB 看着能解，后面全是重复的 16 字节垃圾，CRC/ISIZE 也对不上。
正确顺序是先把 kernel 槽按 LZ4 legacy 解开，再在 `lk.bin` 里取 gzip：

```bash
lz4 -dc /mnt/DSH-GO/XNU/XNU-boot-v4.img  # 跳过 4096 的 boot 头
# 或在 lk.bin 里找 1f 8b 08 08，名字是 payload.bin
```

按这个顺序解出来的才是真内核：`mov w0,#0x67` 一条、fixup 表完整。

### 15.3 根因：内核是 MH_EXECUTE，chained fixup 得由装载器走

`LC_DYLD_CHAINED_FIXUPS` 在镜像里，载荷有 **46,104 条 rebase、0 bind、0 auth**，
格式是 `DYLD_CHAINED_PTR_ARM64E_KERNEL`(7)、链粒度 4 KiB。

`__BOOTDATA,__static_ifinit` 里存的是 `0x001fe86c` —— 一个没加上基址的 vm offset。
它的目标其实是：

```text
0xfffffff007004000 + 0x001fe86c = 0xfffffff00720286c   ← kern_feature_override_apply
```

于是 `static_if_init()` 的 `(*f)(args)` 直接 `blr 0x1fe86c`，缺页，`0x69` 永远不出现。
上一版 `macho.c` 的注释「XNU 自己会应用」只对 `MH_FILESET` 成立；
`MH_EXECUTE` 内核是 iBoot 在装载时走链的，我们越过了 iBoot。

### 15.4 修法

1. 新增 `lk_xnu_apply_fixups()`（`application/xnu/macho.c`）：逐段逐页走链，
   写 `header_address + target`；只接受格式 7、零 bind、零 auth；成功后打印
   `YukinoXNU: XNU fixups=N`。`build/check-xnu.c` 在 ASan/UBSan 下对一份模拟装载的
   副本跑同一个函数，fixup 表存在却一条都没修就直接让构建失败。
2. `boot_args` 升到 12377 的 1152 字节（`CommandLine[1024]`、`bootFlags@1136`、
   `memSizeActual@1144`）。旧 736 字节形状让 `start.s` 的 `BA_BOOT_FLAGS` 与
   `arm_init()` 的整结构拷贝都读到结构外；trace sidecar 因此从 `+768` 挪到 `+1152`。
3. 新标记：`0x54`（entries/entries_end/init_entries）、`0x55`（init_end/CommandLine/条数）、
   `0x56`（初始化器跑完）、`0x57`（icache 刷完）、`0x5d`（bootFlags/memSizeActual）、
   `0x5e`（本轮构建戳，`a=594e5831 b=11`）。

### 15.5 本轮镜像

| 项 | 值 |
| --- | --- |
| 提交 | `9764bc5`（fixup 主体 `9655107`） |
| CI | run `48245568617`，12377 / arm64e，全绿 |
| 镜像 | `/mnt/DSH-GO/XNU/XNU-boot-v4.img` |
| sha256 | `f55f7ae8a74a5801f13c0c0bdf988191dcd745a5df725f83b84704791a046f94` |
| 离线复核 | `fixups=46104`、`__static_ifinit[0]=0xfffffff00720286c`、构建戳在 |

### 15.6 预期与判读

下一张图按顺序看：

| 观察 | 含义 |
| --- | --- |
| `stage=5e a=594e5831 b=0000000b` | 手机上跑的就是本轮内核 |
| `XNU fixups=46104` | 链真的走了（数字随内核变化，不能为 0） |
| `54 55 56 57 69` 连续 | `static_if` 过关，继续看 `6a..6d` |
| `55` 有、`56` 没有 | 初始化器本身出事（指针已修好就只剩 boot-arg 解析） |
| `54` 有、`55` 没有 | 走表崩了（本轮镜像里表是空的，理论上不该发生） |

---

## 16. 0x21 之后：不是页表，是 256 字节的种子（2026-12-09）

### 16.1 fixup 修好后的推进

`f55f7ae8…` 的日志从 `6d` 一路打到 `0x21`：

```text
stage=7a  a=00c65d40 b=00000003      ← 13 MHz 时基，bit_index=3
stage=7c  a=00000001                 ← /cpus 查找成功（kSuccess=1）
stage=7b  a=00000001                 ← 迭代器成功
stage=7d  a=00000001 b=00000001 c=fffffff0071301c0
stage=0c  b=fffffff00732d024         ← 十进制 12，进 arm_vm_init
stage=20  b=fffffff00732d040
stage=21  a=fffffff006000000 b=4a000000 c=0003f4000000
```

`0x21` 之后空白。这一段还在 bootstrap 页表上（换 TTBR 在 `arm_vm_init.c:2294`，
比 `0x21` 晚 300 多行），所以是**真死**，不是日志通道断了。

### 16.2 死点窗口只有 27 行

`arm_vm_init.c`：

```c
yukino_trace_values(0x21, gVirtBase, gPhysBase, mem_size);   /* 1963 */
...
physmap_base = phystokv(args->topOfKernelData);
uint64_t physmap_slide = early_random() & ...;               /* 1986 */
yukino_trace_stage(13);                                      /* 1990 */
```

两条标记之间唯一的函数调用是 `early_random()`。它是本次启动的第一次调用，
因此会走 `early_random_init()` → `bootseed_init()` → `PE_get_random_seed()`。

### 16.3 根因：12377 要 4 × SHA512 = 256 字节

`osfmk/prng/prng_random.c`：

```c
#define SEED_SIZE SHA512_DIGEST_LENGTH          /* 64 */
#if defined(__x86_64__)
  #define BOOTLOADER_ENTROPY_REQUEST_SIZE 64
#else
  #define BOOTLOADER_ENTROPY_REQUEST_SIZE 4*SEED_SIZE   /* 256 */
#endif
```

`bootseed_init_bootloader()` 拿到少于 `request_size` 的字节就 panic：

```c
n = PE_get_random_seed(dst, request_size);
if (n < request_size) panic("Expected %u seed bytes from bootloader, but got %u.\n", ...);
```

而我们的 ADT 只发布 **64** 字节（8796 的 SHA256 时代契约），于是：

```text
Expected 256 seed bytes from bootloader, but got 64
```

panic 没有控制台，看门狗 20 秒后复位——与日志现象完全一致。

**UniXNU 是怎么写的**：他们的 27 profile 也是 12377，`scripts/unixnu/devicetree.py` 里直接就是
`('random-seed', os.urandom(256))`，注释写着
“xnu-12377 takes 4 x 64 seed bytes on ARM and panics with fewer; older kernels read the first 64.”
—— 这就是那条“修复教程”，上一轮曾判断“他们用 SHA256/64”，这是错的，错在照抄了旧世代的 64。
设备记录里那些 64 字节的记载（如 dby-w09 的 `os.urandom(64)`）是旧世代的残留。

### 16.4 修法

1. `LK_XNU_RANDOM_SEED_SIZE = 256`；`main.c` 用 `lk_entropy_fill()` 取 256 字节，
   失败即清零并拒绝交接；`prepare.c` 写满整个属性；
2. 新增 `lk_entropy_clear_bytes()`，按实际长度擦除；
3. 内核侧 `0x58`（`early_random()` 前）/ `0x59`（之后，`a=physmap_slide`）。

### 16.5 判读

| 观察 | 结论 |
| --- | --- |
| `58` 有、`59` 没有 | 种子仍然不够或 DRBG 初始化失败 |
| `59` 有、`13` 有 | 熵这一关过了 |
| `14` 出现 | 控制台映射完成（换 TTBR 之前） |
| `1f` 出现 | `arm_vm_init` 返回，回到 `arm_init` |
