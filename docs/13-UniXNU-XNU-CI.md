# 13 UniXNU 编 XNU 内核，YukinoXNU 打包引导镜像（2026-12-26）

> 当前构建状态见 [04 当前任务](04-当前任务.md)。
> **`mt6989-smp` → `build-unixnu-xnu` 历史：run `52300909306`（head `0118d582`，
> device `3575cc4`）kernel/image 两 job 成功；产物为独立 `boot.gz` + `RE6022L1-xnu-unixnu`
> 全 `.gz`（详见 [03 · 2026-12-28 CI 与真机状态](03-修复过程.md#6-2026-12-28-ci-与真机状态历史)）。`6ccac5a` 修正 `SHA256SUMS` 自包含问题。
> 以下为历史记录：五轮成功、均只有诊断包，不可试机。E1 目标已由用户确认为
> iPhone16,1 / D83AP 24B156；首次配置运行 `51823060854` 在预链接因 D83 kernelcache 的
> `__DATA_CONST` 布局重叠失败；已保留 D83 身份、恢复 24B156 iPhone18,2 donor。
> [51829152731](https://github.com/aaabbk/YukinoXNU/actions/runs/51829152731)（`32cd7bc`）、
> 第四轮 [51904950220](https://github.com/aaabbk/YukinoXNU/actions/runs/51904950220)（`c1dbb8e`，P2 单核交接）
> 与第五轮 [51952639834](https://github.com/aaabbk/YukinoXNU/actions/runs/51952639834)
> （`bc063e9`，P3 只读根驱动 `NativeMtkUfs`）两 job 均成功。**
> [51806769032](https://github.com/aaabbk/YukinoXNU/actions/runs/51806769032) 见 §13.5–13.6；
> [51811798740](https://github.com/aaabbk/YukinoXNU/actions/runs/51811798740) 与 E1 见 §13.7；
> [51904950220](https://github.com/aaabbk/YukinoXNU/actions/runs/51904950220) 见 §13.8；
> P3 见 §13.9。
> [主机复核命令](05-构建刷机与取证.md) · [源码适配顺序](14-XNU源码适配计划.md)

## 13.1 方向

- **引导器回到 YukinoXNU**，不再把 UniXNU 的 UEFI `DarwinBoot` 作为启动链。
- **XNU 内核部分交给 UniXNU 构建**：UniXNU 负责源码、补丁、配置、fdext 和
  prelink；YukinoXNU 只负责 loader、Android 链式引导载荷和 boot-v4 封装。
- 目标 OS 版本：**iOS 27.2.1 / 24B156**。
- 这里没有直接使用任何“现成可下载的 27.2.1 kernel.macho”：
  - `dddqmmx/UniXNU-diting` 虽说明 27.2.1 能到用户态，但 GitHub 上没有公开
    的已编译 `kernel.macho` artifact；它的内核构建依赖本地
    `scripts/build-diting-ios27.py` 和本地还原输入。
  - diting 的 Kernel 面向 SM8475 + 4 KiB 页，realme Neo7 是 MT6989 +
    16 KiB 页，不能把 diting 的二进制直接当 realme 内核。
  - 因此本流水线复用 diting 的 **iOS 27.2.1 / 24B156 OS profile** 和 24B156
    kernelcache 作为 prelink 基线，用 UniXNU 为 realme 重新编 XNU。

## 13.2 工作流位置与版本

- 工作流：`YukinoXNU/.github/workflows/build-unixnu.yml`
- 使用 `mt6989-smp`（`828b6d7` 起）。匹配引导器或工作流路径的 push / PR
  自动运行此流程。旧 `build-lk` 在本分支只用于手动对比。
- 早期开发分支 `unixnu-xnu` 和默认登记分支 `ios27-lk` 不含这次切换。
  手动运行必须选择 `mt6989-smp`，不要在 `ios27-lk` 重跑旧任务。
- `yukino_ref` 留空，默认检出此次运行的 `github.sha`，不会回退到
  `v234-macos26`。`build-info.txt` 记录 UniXNU、设备、profile 和引导器提交。

手工触发：

```bash
gh workflow run build-unixnu.yml -R aaabbk/YukinoXNU --ref mt6989-smp \
  -f unixnu_ref=484b8a6c688ff05271750ee98a81ebfb4a422453 \
  -f device_repository=aaabbk/UniXNU-realme-neo7 \
  -f device_ref=main \
  -f profile_repository=dddqmmx/UniXNU-diting \
  -f profile_ref=54b7cd546edd1124323e92cfff363812d05beaa9 \
  -f yukino_ref='' \
  -f runner=macos-26-intel
```

## 13.3 两个 job

### kernel — UniXNU 产出 XNU 内核

1. 检出：
   - UniXNU `484b8a6c688ff05271750ee98a81ebfb4a422453`
   - realme 设备仓库 `aaabbk/UniXNU-realme-neo7` 的 `main`
   - profile 仓库 `dddqmmx/UniXNU-diting` 的 `54b7cd5`，仅取
     `os-profiles/ios-27.2.1-24B156`
2. 复用设备仓库 `package.yml` 的宿主准备：Xcode 26.x、预编译 LLVM 19.1.7
   （宿主工具，不替换 XNU 的 Apple clang）、dtc/unifdef/mtools/ipsw。
3. 把 27.2.1 profile 放进 `UniXNU/profiles/os/ios-27.2.1-24B156`；在装配的 profile
   series 头部补 `zzz-boot-progress.patch`，否则 realme 的
   `patches/xnu/post-series/realme-neo7-ramoops-console.patch` 无法应用。
4. 自 `83f4a2c` 起，独立 LLVM 只作主机工具：`actions/cache/restore@v4` 先从
   `llvm-19.1.7-macOS-${{ runner.arch }}` 恢复；未命中才下载
   LLVM 19.1.7，并在下载后立即用 `actions/cache/save@v4` 保存，避免后续
   编译失败导致工具链缓存不落盘。XNU 仍由 Xcode 的 Apple clang 编译。
   Actions 缓存按仓库隔离，设备仓库已有的同名缓存不能直接在本仓库恢复。
5. 对 realme 做 OS override：
   - 移除绑定 24A446 kernelcache 的 `kernel.prelink.regression_policy`；
   - `config_fragments` 改为 `arch:common`、`soc:mt6989`、`os:configs/ios.config`；
   - prelink 参数改为 `--fileset-reference ... --allow-missing`。

   当前 UniXNU 484b 使用的 XnuPrelink 版本没有 diting profile 中的
   `--fileset-no-reference-order` 选项，所以不能原样使用该参数。
6. 执行 `unixnu fetch` → `unixnu defconfig realme-neo7_defconfig --os
   ios-27.2.1-24B156` → `unixnu build kernel`。
7. 读取 `unixnu status --json` 的 `output`，从其 `kernel/` 目录取文件，
   不按目录层级猜测。核对 `realme-neo7`、MT6989、24B156、arm64e、
   16 KiB 页及 `kernel.json` 中的 `candidate_bytes`、`candidate_sha256`。
   若归档失败，诊断包也收集已生成的 `kernel.macho`。
8. 首轮产物：`unixnu-xnu-kernel-ios-27.2.1` artifact，含
   `kernel.macho`、`kernel.json`、`kernel.args`、`build-info.txt`、`SHA256SUMS`。

### image — YukinoXNU 组装镜像

1. 检出当前八核分支的触发提交。`YUKINO_XNU_SOURCE=12377`、
   `YUKINO_XNU_ARCH=arm64e` 用来选择引导交接格式，不决定内核来自哪个仓库。
2. 使用 `debug-noxnu --xnu-bootstrap --set XNU_COLLECTION=1 --target all`
   只编 loader，不执行 `xnu-linux`、`xnu-ufs-payload` 或 `--xnu-bundle`。
3. 用 `build/pack-xnu.py` 把 UniXNU 的 `kernel.macho` 打成 `YUKXNU01` 容器；
   kernel 命令行取 realme 设备 `payload.kernel_args`，并在末尾补 `cpus=1`。
   本分支 loader 保留 `profile.single_cpu=1`，`application/xnu/prepare.c`
   会拒绝没有恰好一个 `cpus=1` 的 payload；而 `board.toml` 的
   `payload.kernel_args` 本身不含它（`lk.mk` 只在自己打包
   `xnu-ufs-payload` 时注入 `cpus=$(XNU_CPU_COUNT)`）。
4. 用 `build/augment-payload.py` 给 loader 镜像追加 `YKCOL001` LZMA trailer
   （大内核走 trailer，不把 80 MiB 级集合塞进 boot 镜像前部）。
5. 用 `build/pack-boot-v4.py` 按 realme 的 `boot.header` / `vendor_boot.img`
   生成 64 MiB boot-v4；Android 的既有 lz4 载荷仍由 loader 编入。
6. 从最终 boot-v4 的内核槽反解 LZ4、`YKCOL001` 和 LZMA，核对容器中的
   内核与 `kernel` job 的 `kernel.macho` 逐字节相同。
7. 首轮产物：`RE6022L1-xnu-unixnu` artifact，含
   `RE6022L1-lk-boot-v4-unixnu.img`、同名 JSON、`container.bin`、
   `lk-aug.bin`、`lk.bin`、`kernel.macho`、`kernel.json` 和校验文件。
   **2026-12-28（`5acec41`）起**：boot 镜像独立为 `boot.gz` artifact（文件
   `boot.gz`），`RE6022L1-xnu-unixnu` 不再含 `.img`，其余输出全部改为 `.gz`
   （`container.bin.gz`、`lk.bin.gz`、`kernel.macho.gz`、`*-json.gz`、
   `build-info.txt.gz` 等）并附重算的 `SHA256SUMS`。

## 13.4 适配边界与未验证项

**已套用**

- realme 设备的 `configs/realme-neo7_defconfig`：16 KiB 页、arm64e、
  `CONFIG_XNU_NATIVE_CS_HASH_CACHE=n`、source corecrypto/pthread 等。
- UniXNU 的 arm64e 架构补丁序列，以及 realme 设备仓库的 XNU 补丁和
  post-series。
- 24B156 kernelcache 作为 prelink 参考。首次 `33fa991` 尝试 D83 的 kernelcache
  （`0e727024…`、early init `0xfffffff00919c840`）时，pinned XnuPrelink 无法
  容纳原生 `__DATA_CONST`（§13.7）；`4a6541f` 恢复已验证的 24B156 iPhone18,2
  donor（`f6f31ac4…`、early init `0xfffffe000927b430`）并显式固定，15 个 root 保留。
- 本机对 `xnu-12377.121.6@ac9718f` 源码树做过补丁应用检查：27.2.1+realme
  全序列可应用，但必须补 `zzz-boot-progress.patch`；否则 post-series 报
  `arm_init.c` / `serial_console.c` 上下文不匹配。

**尚未完成 / 不能据此宣称可启动**

- **引导器与内核分开验收**：`mt6989-smp` 从 `6b046fd` 起按实机设备树的
  8 个 affinity（`0x000` 到 `0x700`、步长 `0x100`）通过 PSCI SMC 启动从核。
  真机需检查 `SMP online=8/8 selftest=8/8` 和交接前从核退出结果。
  `XNU_CPU_COUNT := 1`、`profile.single_cpu = 1` 和唯一的 `cpus=1` 保持不变。
- 上游 27.2.1 profile 是 diting 的 **iPhone18,2** 配置：根卷 UUID
  `2913A3C9-CACD-44DB-A47E-90F19C3610A5`、SystemOS UUID
  `C78313FC-73C7-461D-A8A7-D3273E1B2B7B`，ADT 型号也是 iPhone18,2。
  设备仓库 `33fa991`/`4a6541f` 的 `[os_overrides]` 已在解析后的配置中把产品、ADT、
  两卷换为 D83（kernelcache 仍是 iPhone18,2 donor，§13.7），不再混入这些值；
  上游 profile 文件未改。loader 的运行时 ADT 已在第四轮（§13.8）对齐为 D83。
- prelink 使用 `--allow-missing`，只足以做编译/诊断；不能当成“已适配可启动”
  的验收，未配对槽位会在后续启动中暴露。
- 尚未做 realme 27.2.1 的真机启动；没有启动日志、没有准入结论。

**D83 候选核对**：`work/unixnu-e0/candidate-d83/identity.json` 记录
`iPhone16,1_27.2.1_24B156_Restore.ipsw` 的 `Customer Erase Install (IPSW)`：
`iPhone16,1` / `d83ap`，chip-id `0x8130`、board-id `0x04`（IPSW 身份，不是 MT6989 硬件 ID）。
两份明文 DMG 的 SHA-384 均匹配 BuildManifest；下表取同目录同基名 `.fsapfsinfo`
中 **Volume: 1** 的 Identifier，不是 Container Identifier，也不证明设备已挂载。

| 组件 / 镜像 | APFS 卷名 | 卷 UUID |
|---|---|---|
| OS · `141-08615-226.dmg` | `RaveB24B156.D83OS` | `67A26DB8-3EEB-461F-ADB1-98A968E4BA7F` |
| Cryptex1,SystemOS · `141-09586-233.dmg` | `RaveB24B156.D83SystemCryptex` | `A463D200-9507-4331-A640-2DA7B3CCF88C` |

## 13.5 E0 构建与缓存（时间均为 UTC，2026-12-25）

证据根目录 `work/unixnu-e0/<run-id>/`。首轮 `51806769032` 的 `run.json`：
`kernel`（`160162277053`）16:12:58、`image`（`160181053118`）16:18:07 均 `success`。
`RE6022L1-xnu-unixnu/build-info.txt` 固定了 YukinoXNU `828b6d7`、UniXNU `484b8a6`、
realme `main` 实际检出的 `ecaceb6da69945708a84db1e62fe0ded7db13d13` 和 diting `54b7cd5`；
`run.log:284` 确认 XnuPrelink 是 `c9082c97af3e5445dbce5e1739d24dfa225c0042`。

| `artifacts.json` 中的首轮归档名 | artifact ID | 7ed1ddb 起的工作流名 |
|---|---|---|
| `unixnu-xnu-kernel-ios-27.2.1` | `17858343592` | `unixnu-xnu-kernel-ios-27.2.1-diagnostic` |
| `RE6022L1-xnu-unixnu` | `17858583823` | `RE6022L1-xnu-unixnu-diagnostic` |

7ed1ddb 把镜像和报告改为 `RE6022L1-lk-boot-v4-unixnu-diagnostic.{img,json}`，
在 `build-info.txt` 标注 `diagnostic_only=true`，将 `verification.json` 纳入镜像包校验清单。
首两轮 `51806769032`、`51811798740` 都早于 7ed1ddb，归档名和镜像名仍是旧名；首轮
`verification.json` 是在主机生成的，位于 run 目录，不在归档内。

LLVM 主机工具缓存键 `llvm-19.1.7-macOS-X64`：

- `51806769032`：旧 `actions/cache@v4` 未命中（`run.log:708`），post 步骤在 16:12:43 保存（`:1523`）。
- `51811798740`（`83f4a2c`）：最终成功。恢复步骤 8 success，`run.log:670` 为
  `Cache hit for: llvm-19.1.7-macOS-X64`，`:730–731` 为 restored；保存步骤 skipped
  （`run.json:67–71`）。00:44:59 的 `jobs-20261226T004459+0800.json` 只是中途快照。
  本轮产物与终态见 §13.7。

**历史对照**：

- `51796301847`：旧流程在归档时错误地查找第二层目录，镜像任务跳过。
  诊断包 `17854369389` 只保留回执，内核为 94,126,080 字节，SHA-256
  `47f184ead8810dbdb046d0c0d81cd95b5433de48d3945b3084cd7fb932ff052d`。
  按组件计数，缺失 17 个目标、18 处引用；桩替代 184 个目标、184 处引用。
  `mapping_complete`、`runtime_qualified` 和 `loadable` 均为 `false`。
- `51802279462`：旧 `build-lk` 成功，仅证明八核分支可与原生源码内核一起编译。

## 13.6 首轮实物与资格分账

`51806769032/verification.json`、两包 `SHA256SUMS` 和 `run.log:1445–1448,2206–2218`
相符。下列是**文件**的 SHA-256，不是 `artifacts.json` 里的 ZIP 摘要，也不是历史同尺寸内核的摘要。

| 文件 | 字节 | SHA-256 |
|---|---:|---|
| `kernel.macho` | 94,126,080 | `373297e3c21be987b17bdb6d04d0a071eeb674a555328acfe24abf064af47c9c` |
| `container.bin` | 94,126,268 | `78052a3adac6a22bb0be46cd3642d603e07b02a253136e8e030a499f5aa5c6fe` |
| `RE6022L1-lk-boot-v4-unixnu.img` | 67,108,864 | `5d35634fdf555010d3a8d840b17c35bd72ebd23ae6b138ecea99c063f731403a` |

boot-v4 无 ramdisk，LZ4 槽 36,029,913 B；解出 loader 18,010,432 B + `YKCOL001`
尾包 17,878,684 B。LZMA 解出 `YUKXNU01`，内核（arm64e `MH_FILESET`、16 KiB 页）和
参数与独立 kernel job 逐字节相同，只有一个 `cpus=1`。这只证明封装一致。

| `kernel.json` | 组件数 | 组件×目标对（CI targets） | 跨组件去重地址 | 引用处（sites） |
|---|---:|---:|---:|---:|
| missing | 11 | 17 | 10 | 18 |
| stubbed | 24 | 184 | 120 | 184 |

`kernel.json:174–214` 的 missing 属于 **output collection** 地址空间，不能当原始 kernelcache 地址。
例如 `0xfffffff007f055d0` 被 IOHIDFamily、IOReportFamily、IOStorageFamily、IOSurface 共用，
计 4 对、1 个地址；apfs 的 `0xfffffff00b770680` 是 1 对、2 处。完整分组见该回执。

`candidate_written=true`、`allow_missing=true`，但 `mapping_complete=false`、
`runtime_qualified=false`、`loadable=false`。固定版 `UniXNU/kits/XnuPrelink/fileset_emit.py:753`
只用 missing 是否为空计算 `mapping_complete`，另两项**固定为 False**；`:772–782` 的
`--allow-missing` 只允许写出不完整候选。即使清零 missing 也不会自动获得运行资格。
须补齐真实映射、核清桩并建立有证据的资格判定，不能改布尔值放行。当前校验器还会拒绝任何
非空 stubbed；`diagnostic_only=true`、`device_tested=false`，不可刷写或试启动。

## 13.7 第二轮成功与 E1 目标配置（2026-12-26）

**第二轮 `51811798740`**（`83f4a2c`）在 00:55:21 CST 成功：
`kernel` job `160183127422` 00:18:13–00:52:36 CST，`image` job `160196707263`
00:52:40–00:55:20 CST（`work/unixnu-e0/51811798740/run.json`）。两包
`SHA256SUMS` 分别 4/4、11/11 OK；`verify-unixnu.py` exit 0，结果仅诊断
（`verification.json`）。文件 SHA-256：

| 文件 | 字节 | SHA-256 |
|---|---:|---|
| `kernel.macho` | 94,126,080 | `afec387bffffbd9ab388ffb3eb1f31d21884b98fdcf2957ebee6bb60d394fa07` |
| `container.bin` | 94,126,268 | `13e60f39f70032a0e8de64ae3bb03a58eb243d644871bd1574f30c737001b55a` |
| `RE6022L1-lk-boot-v4-unixnu.img` | 67,108,864 | `519a43fe76257a1117cadc7b58c9b3074fee136e74793f6ef743513be5fa69e1` |

missing/stubbed 与首轮同为 11 owners / 17 targets / 10 unique / 18 sites 和
24 / 184 / 120 / 184；`allow_missing=true`，`mapping_complete`、`runtime_qualified`、
`loadable` 均为 false。与首轮逐字段比较，`kernel.json` 只变
`inputs.native_sha256`、`reference_sha256`、`candidate_sha256`；`kernelcache_sha256`
仍为 iPhone18,2 的 `f6f31ac4…`。也就是说第二轮只证明改用缓存后仍能成功构建，
目标身份尚未切换——这是本轮之前的状态。

**E1 目标确认**：用户于 2026-12-26 确认采用 `iPhone16,1` / `D83AP` 的 24B156
OS 与 SystemOS 作为目标根与产品身份。证据在
`work/unixnu-e0/candidate-d83/confirmed-target.json`：目标 IPSW 为
`iPhone16,1_27.2.1_24B156_Restore.ipsw`，本地 SHA-256
`7888ca68b9a1607e24dd031498dcf804dd25c937016c255b93a4c4c2b2053903`，清单给出
`d83ap`、chip-id `0x8130`、board-id `0x04`；AEA 解密后的 OS 和 SystemOS IMG
全量 SHA-384 都与清单相等。`Firmware/all_flash/DeviceTree.d83ap.im4p` 解析得到
根 `model=iPhone16,1`、`compatible=D83AP`、`target-type=D83`、`target-sub-type=D83AP`，
`/product` 为 `iPhone 15 Pro`、artwork-device-subtype 2556、artwork-display-gamut P3、
compatible-device-fallback `iPhone15,2` 等；见同目录 `dtree.json`。

设备仓库 `33fa991` 的 `[os_overrides."ios-27.2.1-24B156"]` 固定：

- `[ipsw]` 为 iPhone16,1 的 24B156 URL、`product=iPhone16,1`、`device_class=d83ap`、
  `chip_id=0x8130`、`board_id=0x04`（URL 已 HEAD 200，Content-Length 12,571,316,605）；
- `[root]` 的 OS / SystemOS 分别为 `67A26DB8-3EEB-461F-ADB1-98A968E4BA7F` 和
  `A463D200-9507-4331-A640-2DA7B3CCF88C`；`payload.adt.root_match_volume_uuid`
  用 OS 卷，`payload.adt.chip_id=8130`；
- `[adt]` 的 model/compatible/target-type、chosen `board-id=4`、product 名称与 UI
  值取目标 DeviceTree；
- `[kernel.prelink]` 的首次尝试（`33fa991`）固定 D83 kernelcache：压缩件 SHA-384
  `8e722d80…`（IPSW 清单），解压后 73,351,168 B、SHA-256
  `0e72702415481c9b9c7b0a8c4fffe440790cc8e00abf2ce3b47b71723d284d10`；
  `early_security_init` 为 `com.apple.driver.AppleMobileFileIntegrity=0xfffffff00919c840`
  （D83 AMFI `__TEXT_EXEC` 起始 `0xfffffff00918dff0`、vmsize `0x2c000` 内 `+0xe850`
  的包装；反汇编证据 `candidate-d83/early-security-init.disasm.txt` 和 `.json`）。
  **当前（`4a6541f`）** 恢复已验证的 24B156 iPhone18,2 donor：
  `kernelcache_sha256=f6f31ac427bed2cdcf1353a6d84e3c2897354a86b2cc708f0e330a99be9a5939`，
  early init `com.apple.driver.AppleMobileFileIntegrity=0xfffffe000927b430`；
  `--fileset-reference` 与 15 个 roots 保留，`--allow-missing` 仍在。

工作流 `7ed1ddb` 移除了运行时向 `board.toml` 追加覆盖的旧代码；`unixnu status`
后新增断言，要求解析结果中的 D83 产品、两卷、ADT、kernelcache pin 与 early init
都相符。主机真实解析（`work/unixnu-e0/p1-status.json`）通过，且其中不含
`iPhone18,2`、`V54`、旧根卷 UUID、旧 early init 或 `f6f31ac`。原默认
`ipados-27.0.1-24A446` profile 仍能解析，不受此覆盖影响。

**边界**：本次只收敛 UniXNU 的解析配置，未改 loader。YukinoXNU
`application/include/lk/ios_identity.h` 仍是 `iPhone10,3` / `D22AP`（在
`yukino-ios-userland=1` 时生效），当前命令行没有该参数；把运行时 ADT 与目标
D83 身份逐项对齐属于 P2，不能把本节的 P1 配置通过写成 `xnu status` / 真机通过。

**首次配置结果（失败）**：`51823060854`（`7ed1ddb`）于 01:37:24 CST 触发，
02:22:16 CST 在 “Build and prelink the XNU kernel” 失败，image job 被 skip。
profile 断言步骤 success；诊断包 `unixnu-xnu-kernel-failure`（`17864308686`）在
`work/unixnu-e0/51823060854/`。错误来自 pinned XnuPrelink `fileset_layout.py`：
`Native __DATA_CONST (0xfffffff007cf0000..0xfffffff007e28000) overlaps a retained segment`。
原生 `__DATA_CONST` 为 `0x138000`（首轮 `kernel.json`），预链接把它放在 collection
`__DATA_CONST` 起始；D83 24B156 首个保留段前只有 `0x11b578`，iPhone18,2 有
`0x192230`，所以同一原生内核换回 iPhone18,2 donor 可通过。定量对照见
`work/unixnu-e0/51823060854/prelink-overlap-analysis.json`。

**修复**：设备仓库 `4a6541f` 保留 D83 产品、ADT 与两卷，恢复 iPhone18,2 24B156
donor；工作流 `32cd7bc` 新增 `ipsw extract --kernel --remote` 只取该 donor、
校验 `f6f31ac…`，通过 `UNIXNU_KERNELCACHE` 传给 `unixnu build kernel`，并把
donor 身份与哈希写入 `build-info.txt`。

**修复后运行 `51829152731`（`32cd7bc`，`4a6541f`）成功**：02:27:24 CST 触发；
`kernel` job `160233676077` 02:27:27–03:01:20 CST，`image` job `160246670228`
03:01:24–03:06:39 CST，两个 job 均 success（`work/unixnu-e0/51829152731/run.json`）。
第 13 步 donor 获取日志确认写入
`f6f31ac427bed2cdcf1353a6d84e3c2897354a86b2cc708f0e330a99be9a5939`；第 14 步
profile 断言全部通过（产品 `iPhone16,1` / `d83ap`、chip-id `0x8130` / board-id `0x04`、
OS 与 SystemOS 两卷、URL 后缀）；`build-info.txt` 记录 `unixnu_ref=484b8a6…`、
`device_ref=4a6541f…`、`yukino_ref=32cd7bc…`、`profile_ref=54b7cd5…`、
`diagnostic_only=true` 与 donor 名称/哈希。两包 `SHA256SUMS` 分别 4/4、11/11 OK；
主机 `verify-unixnu.py` exit 0，`--require-qualified` exit 2，`verification.json`
仍为 `allow_missing=true`、`mapping_complete=false`、`loadable=false`、
`runtime_qualified=false`（missing 11/17/10/18，stubbed 24/184/120/184）、
`device_tested=false`。产物（`artifacts.json`：kernel `17867330914`、
image `17867287758`）SHA-256：

| 文件 | 字节 | SHA-256 |
|---|---:|---|
| `kernel.macho` | 94,126,080 | `9ea962e8bb39feee627045b513238839e94cd619b4bd0039c1b7f9a9b9643fa8` |
| `container.bin` | 94,126,268 | `d20fa12c403814b6881240869368e578e3fb0db9e502557eb498064f40c00ba0` |
| `RE6022L1-lk-boot-v4-unixnu-diagnostic.img` | 67,108,864 | `b6328b5d1a7236fd55cfb133edd4cba75f3a40ffd9caa09627d006d7e47b3ccf` |

`kernel.json` 的 `inputs.kernelcache_sha256` 仍为 `f6f31ac…`（iPhone18,2 donor），
`native_sha256=0053668f…`、`reference_sha256=78a65e70…`。也就是说本轮只证明
D83 身份配置经 `32cd7bc` 完整构建与封装，并未解除诊断边界，也仍未把 D83
kernelcache 作为 prelink donor；E1 的 loader 运行时 ADT 对齐仍属 P2。

## 13.8 第四轮：P2 单核交接（2026-12-26）

**`51904950220`**（`c1dbb8e`，判据与主机证据见 [15 P2 报告](15-P2单核交接与只读根审计.md)）
13:47:10 CST 触发；`kernel` job `160476801827` 13:47:10–14:26:46 CST，`image` job
`160490010509` 14:26:54–14:32:39 CST，两个 job 均 success
（`work/unixnu-e0/51904950220/run.json`）。`build-info.txt` 固定 UniXNU `484b8a6…`、
realme `4a6541f…`、diting `54b7cd5…`、`yukino_ref=c1dbb8e…` 与 iPhone18,2 donor
`f6f31ac…`；`kernel.args` 与第三轮相同（唯一 `cpus=1`）。artifact：kernel `17896294267`
（27,849,064 B）、image `17896887860`（137,925,473 B）。两包 `SHA256SUMS` 分别 5/5、13/13 OK
（`work/unixnu-e0/p2/51904950220/kernel-sums.log`、`image-sums.log`）。文件 SHA-256：

| 文件 | 字节 | SHA-256 |
|---|---:|---|
| `kernel.macho` | 94,126,080 | `8ffe03a24795a89f36cd788108f6ad0cf3619f910acdad25c3e27ad277589396` |
| `container.bin` | 94,126,268 | `7f1c774b2a650c2a7aaaa5ccb15916b7e0f1fc9ab8ad56af948379956218e853` |
| `RE6022L1-lk-boot-v4-unixnu-diagnostic.img` | 67,108,864 | `b0d971fb63bba7d9b2fc67ae89130a3199aa2fed7d952c5b15db572c81de7bcd` |
| `lk.bin` | 17,964,672 | `ef6141d2322d18544314fa6383d3995297d4de85c55952c733398f5bdef526aa` |
| `host-reference.adt`（kernel 包） | 14,160 | `b6ab0776e8aa2feb0e0fcd1850f041e893cf2a5f47cc6d29927d93118ea22d29` |
| `host-handoff.json`（image 包） | 174 | `25ca2bdcd441e937961a8d48447b4cd9e66f14c5c4b483159c31e43a7e0f6a04` |

`kernel.json` 的 `inputs.kernelcache_sha256` 仍为 `f6f31ac…`，`native_sha256=61324cc6…`、
`reference_sha256=da880ceb…`、`candidate_sha256=8ffe03a2…`；`statistics` 与 `51829152731`
逐项相同，missing 11/17/10/18、stubbed 24/184/120/184，`allow_missing=true`，
`mapping_complete`、`loadable`、`runtime_qualified` 仍为 false。与第三轮相比只有
`inputs.native_sha256`、`reference_sha256`、`candidate_sha256` 三个哈希不同：两版
`kernel.macho` 的 `VERSION` 字符串分别是 `Fri Dec 25 18:38:28 UTC 2026` 与
`Sat Dec 26 06:04:16 UTC 2026`（`strings` 查得），字节不跨轮可复现，统计量未变。

本轮 CI 新增（`c1dbb8e`）：kernel job 用解析后的板级配置生成 `dist/host-reference.adt`；
image job 用刚编译的 loader 回放真实容器（`build/tests/unixnu-handoff.sh` +
`check_unixnu_adt.py`），输出 `host-handoff.json` 并纳入镜像包 `SHA256SUMS`。
CI 日志 `run.log:2232–2241` 为 `Host replay: source=0x60000000, window=[0x52000000,0x60000000),
reserved=37, ADT=14528 bytes` 与 75 项参考属性、`cpu_count=1`、
`timebase_hz=13000000`、`model=iPhone16,1`、`adt_bytes=14528`、`host_replay=true`、
`device_tested=false`。主机 `bash work/unixnu-e0/p2/replay.sh 51904950220` 复放
（`work/unixnu-e0/p2/51904950220/`）：`verify-unixnu.py` exit 0、`--require-qualified`
exit 2，`ci-reference-check.json` 与包内及主机 `host-handoff.json` 逐字节相同。
仍为诊断包，无真机证据。

## 13.9 第五轮：P3 只读根驱动进诊断内核（2026-12-26）

**`51952639834`**（`bc063e9`）`kernel` job 13:12:31–13:56:15 UTC、`image` job
13:56:19–13:58:57 UTC，两 job success（`work/unixnu-e0/51952639834/run.json`）。
`build-info.txt`：`device_ref=bc063e9…`、`yukino_ref=c1dbb8e…`、`unixnu_ref=484b8a6…`、
`profile_ref=54b7cd5…`、donor `f6f31ac…`；`kernel.args` 与 P2 相同（唯一 `cpus=1`）。
测试参数 `runner=macos-26-intel`。文件 SHA-256：

| 文件 | 字节 | SHA-256 |
|---|---:|---|
| `kernel.macho` | 94,142,464 | `bc24b47d61f11dc51a660e79913ee4fb3bc5c7e01d7ce199489526f57b737f08` |
| `kernel.json` | 14,625 | `61dd6298e72dbb96070dbb10470c7d3697c7300d7298b437886f9ace0185a791` |
| `container.bin` | 94,142,652 | `ab8ecdaf45e2dccb1052f02e894c3122420c616a0b70d880823723426a7efdc5` |
| `RE6022L1-lk-boot-v4-unixnu-diagnostic.img` | 67,108,864 | `e1f59d5ac16c3d443a13ee0824859547459a29e2e6068053d5df2fe3af4b95e4` |
| `host-reference.adt`（kernel 包） | 14,160 | `18bc117e6d09c68d3bfe44320a91c49182a527e1f7456668fcfd09a6c52d5521` |
| `host-handoff.json`（image 包） | 174 | `25ca2bdcd441e937961a8d48447b4cd9e66f14c5c4b483159c31e43a7e0f6a04` |

`kernel.macho` 比 P2（`8ffe03a2…`，94,126,080 B）多 16,384 B（一页）。
`kernel.json`：`allow_missing=true`，missing 11 targets / 18 sites、stubbed 24 / 184，
`mapping_complete`、`loadable`、`runtime_qualified` 均为 false，与 P2 统计量逐项相同；
`inputs.kernelcache_sha256` 仍为 donor `f6f31ac…`。`kernel.macho` 含
`NativeMtkUfs` 人格表字符串（`IOClass = NativeMtkUfs`、`IOMatchCategory = NativeMtkUfs`、
`IOProviderClass = IOResources`）、62 处 `_ZN12NativeMtkUfs` 符号、`REALME-P3` 与
`xnu layout verified` 字符串。CI step 15 日志：`run.log:1216` 应用
`native-mtk-ufs-personality.patch`，`run.log:1345` 跑
`tree/scripts/build-native-mtk-ufs.py`（exit 0 即 `-Werror` 编译与 `check_object` 通过），
随后 `build-xnu-4k-baseline.sh` 用 `CONFIG_XNU_EXTRA_LD_ARCHIVES` 的 `-force_load` 链接。

本轮之前三次失败与修正（均同输入、`device_ref` 不同）：

- `51932681173`（`df34f5d`）取消：step 8 `actions/cache/restore@v4` 卡 35 分钟，缓存
  `llvm-19.1.7-macOS-X64`（id `12749181047`）的 `last_accessed_at` 停在 10:10:45Z；
  取消并删缓存；该 run 阻塞同 concurrency 组，曾用同提交临时分支 `ci/p3-dispatch`
  重派（分支已删）。
- `51936859220`（`df34f5d`）失败于 step 15：`archive-08` 报
  `.../tree/drivers/NativeMtkUfs/NativeMtkUfs.cpp` 不存在（UniXNU v2 的 `tree/drivers`
  只链接 `components.toml` 中被选中的模块；`NativeMtkUfs` 不在目录）。`0ce3f35`
  改为从 `UNIXNU_DEVICE` 读设备仓库源码，补 rothko 的 `-Wno-unknown-warning-option
  -Wno-missing-field-initializers -Wno-macro-redefined`，`kCryptexVolumeUUID` 标
  `[[maybe_unused]]`。
- `51946614872`（`0ce3f35`）失败于 step 15：`-Werror,-Wunused-variable` 10 个 rothko 残留
  （`gUnixnuDataFirstLba`/`gUnixnuDataBlocks`/`gCryptexPublished`/`gLogNote`/
  `kLogWindowBlocks`/`gLogFirstLba`/`gLogBlocks`/`gLogOpen`/
  `native_mtkufs_log_open_attempts`/`native_mtkufs_log_writes`）；`bc063e9` 删除。
- 误填 `device_ref` 的 `51946538613` 已取消。

主机复核 `bash work/unixnu-e0/p2/replay.sh 51952639834`（`work/unixnu-e0/p2/51952639834/`）
exit 0：两包 `SHA256SUMS` OK、`verify-unixnu.py` exit 0、`--require-qualified` exit 2
（`strict.exit=2`）；`ci-reference-check.json` 与包内 `host-handoff.json` 及主机
`host-handoff.json` 一致（75 项、`cpu_count=1`、13 MHz、`model=iPhone16,1`、ADT 14,528 B、
`host_replay=true`、`device_tested=false`）。仍为诊断包，无真机证据，P4 资格门未变。

## 13.10 P4 严格闭合与 CI 门禁（2026-12-28，主机）

- 主机用 CI `51973226273`（`f8dc15f` + device `6ebe18e`）的 native/reference 与固定 donor
  `f6f31ac…` 重跑匹配：`functions 17021/21843`、`data 1315`、reviewed `118` 函数 +
  `10` 数据（`double-bind` 160 不变）。
- 严格 `emit_prelink`（无 `--allow-missing`）：`missing={}`、`stubbed={}`、
  `allow_missing=false`、`mapping_complete=true`、`candidate_written=true`；
  候选 `94,142,464 B` `19f9ff87…`（主机产物）。详见 [17](17-P4严格闭合与资格门.md)。
- 资格口径：上游 `fileset_emit.py:753` 固定 `loadable/runtime_qualified=false`；同 24B156
  diting `require_complete_prelink` 口径为严格零残差 + `mapping_complete=true` +
  `allow_missing=false`。未改发射器布尔值。
- 提交：realme `4aee11b`（fixture + `board.toml` 去 `--allow-missing`）、YukinoXNU
  `mt6989-smp` `aeafd4d`（工作流严格门禁、去 `-diagnostic` 命名、`verify-unixnu.py`
  按 diting 口径改 blockers）、`dc644e9`（docs）。
- 严格 CI **`52210372950`**（event push，`dc644e9`）kernel job `161452642868` 与 image job
  `161472720184` 均 success：`device_ref=4aee11b`、`unixnu_ref=484b8a6`、
  `diagnostic_only=false`、`prelink_gate=strict-complete`；`kernel.macho` 94,142,464 B
  `6e45560d…`；`RE6022L1-lk-boot-v4-unixnu.img` 67,108,864 B `67f20e35…`；
  `verification.json` blockers `[]`、`diagnostic_only=false`；主机复跑
  `verify-unixnu.py --require-qualified` exit 0；`device_tested=false`。
