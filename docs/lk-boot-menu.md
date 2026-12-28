# LK boot menu and Android/recovery handoff

The Miuix selector is a two-page menu:

- **Main page**: `Android`, `XNU`, `Advanced`. The first two are the large
  pills; `Advanced` is the gear entry.
- **Advanced page**: `Android`, `Recovery`, `Power off`, `Back`.

Entries are prepared before the menu is opened. Selecting an entry never
discovers, allocates, decompresses or loads anything; the boot callback owns
the final handoff and must not return.

## Platform hooks

The generic loader supplies weak defaults in `application/main.c`:

```c
int lk_platform_android_present(void);
_Noreturn void lk_platform_android_boot(void *fdt, int recovery);
_Noreturn void lk_platform_power_off(void);
```

A platform with a stock Android payload overrides these with strong
definitions. When `lk_platform_android_present()` returns 0, the Android and
Recovery rows are shown as unavailable and cannot be committed. The `fdt`
argument is the live, writable device tree supplied by the bootloader.

The Pearl implementation lives in `application/memu/android.c`; it is the
reference for the layout below.

## Android normal boot

`boot_a` is laid out as:

```text
boot_a = [LK first stage][raw Android Image]
```

The stock bootloader already placed the Android `boot` ramdisk and the
`vendor_boot` ramdisk in the initrd region and described them in the live
FDT. LK does **not** load a ramdisk again.

The boot callback:

1. Validates the embedded Android Image:
   - AArch64 Image entry (`0x91005A4D` and an AArch64 branch, or a raw
     `b`/`bl` entry),
   - ARM64 magic `0x644D5241` at header offset 56,
   - declared image size (`header + 16`) within the embedded payload.
2. Reads `chosen/linux,initrd-start` and `chosen/linux,initrd-end` from the
   live FDT and refuses to boot if there is no initrd.
3. Keeps the live FDT `chosen/bootargs`/bootconfig unchanged for normal boot.
4. Copies the embedded Image to `0x40000000` with a position-independent
   chain stub placed at `0x4A000000`, disables the MMU, and jumps to the
   Image entry with `x0 = live FDT`.

The bootloader's ramdisk and vendor_boot ramdisk therefore remain the
kernel/initrd pair seen by Android; LK only replaces the first-stage payload
with the stock kernel Image.

## Recovery boot

Recovery uses the **same** embedded Android Image and the **same** live
initrd. There is no separate recovery kernel or recovery ramdisk in this
scheme. The difference is the live FDT boot arguments:

- Remove the bootloader bootconfig token and all `androidboot.*` tokens;
  the stock bootconfig contains `androidboot.force_normal_boot=1`, which
  would override recovery after the kernel command line.
- Keep the first `console=` and `root=/dev/ram` pair.
- Add:

```text
androidboot.force_normal_boot=0
androidboot.mode=recovery
androidboot.hardware=mt6895
androidboot.slot_suffix=_a
androidboot.verifiedbootstate=orange
androidboot.boot_devices=bootdevice,soc/112b0000.ufshci,112b0000.ufshci
```

The property is rewritten in place and the unused tail is filled with spaces,
because the kernel consumes the whole FDT property rather than `strlen()`.
The same chain stub then copies the Image and enters the kernel with
`x0 = patched live FDT`.

## XNU path

The XNU entry keeps its existing contract: `lk_xnu_enter()` prepares the XNU
kernel/kext payload and boot arguments and performs the handoff. It is not
affected by the Android/recovery paths.

## Why the menu is generic

`boot_a` layout and the live-FDT initrd are platform facts, not menu facts.
The upstream menu therefore knows only how to call the platform hooks; the
Pearl port supplies the `[LK][Image]` copy and recovery bootargs logic. Other
platforms can provide the same hooks with their own payload layout and
ramdisk source.

## Diagnostic block on the selector page

`application/memu/console.c` draws a 16-row block under the entries, above the
key-hint band (the band erases `H-114..H-30` when it times out, so everything
here has to stay above it):

| rows | content | source |
|---|---|---|
| 2 | first line of the previous kernel's panic | sticky page 30 `+0xA00` (`PAN C`) |
| 1 | fixed storage self-check verdict | sticky page 30 `+0x800` (`STAT`) |
| 11 | the previous kernel's text trace (`TRC1`) | sticky page 30 `+0x200` |
| 1 | boot counter + handoff verdict | sticky slot 31 |

It is controlled by `LK_MENU_DIAG`, **default 1 since v87**: v56 had turned it
off because the persistent `YXNBLOG1` window carried every checkpoint, but a
failed `disk.flush` can freeze that window's header on its first line while the
screen keeps advancing, which leaves the menu as the only readable record.
Build with `-DLK_MENU_DIAG=0` to silence it again.

The trace and status belong to the *previous* kernel: nothing clears page 30 at
boot. Read them together with the boot counter — if the counter advanced but the
trace shows no line past `Td bsd_init`, that boot never reached the kernel.

