#!/usr/bin/env python3
"""Decode the RE6022L1 display sweep report out of a ramoops console dump.

The sweep image copies four register blocks verbatim into sticky pstore slots
and records one text line per submission variant. This tool finds those blocks
by magic, prints the registers that are actually set, and shows the text lines,
so a single boot produces a complete picture with no host-side guessing.

Usage: decode-display.py console-ramoops-0 [--all]
"""
import argparse
import struct
import sys

# Register names for the blocks this loader dumps. Offsets not listed are still
# printed (as raw words) because an unknown name is more honest than a guess.
OVL = {
    0x004: "OVL_IO_CMD", 0x008: "OVL_INTEN", 0x00C: "OVL_EN",
    0x010: "OVL_CFG", 0x014: "OVL_RESET", 0x020: "ROI_SIZE",
    0x024: "DATAPATH_CON", 0x028: "ROI_BGCLR", 0x02C: "LAYER_EN",
    0x030: "L0_CON", 0x038: "L0_SRC_SIZE", 0x03C: "L0_OFFSET",
    0x040: "L0_PITCH_MSB", 0x044: "L0_PITCH", 0x04C: "L0_CLIP",
    0x050: "L1_CON", 0x058: "L1_SRC_SIZE", 0x05C: "L1_OFFSET",
    0x060: "L1_PITCH_MSB", 0x064: "L1_PITCH", 0x06C: "L1_CLIP",
    0x0C0: "L0_EN", 0x0E0: "L1_EN", 0x1F4: "OVL_MISC", 0x208: "OVL_INTCLR",
    0x2A0: "OVL_MISC2", 0x2D0: "LAYER_SEL", 0x324: "LAYER_EXT",
    0x740: "ROI_HEIGHT_80", 0xF40: "L0_ADDR", 0xF4C: "L0_ADDR_MSB",
    0xF60: "L1_ADDR", 0xF6C: "L1_ADDR_MSB",
}
DSI = {
    0x000: "DSI_START", 0x008: "DSI_INTEN", 0x00C: "DSI_INTSTA",
    0x010: "DSI_COM_CTRL", 0x014: "DSI_MODE_CTRL", 0x018: "DSI_TXRX_CTRL",
    0x01C: "DSI_PSCTRL", 0x02C: "DSI_VACT_NL", 0x060: "DSI_CMDQ_SIZE",
    0x064: "DSI_CFG64", 0x06C: "DSI_FRAME_TRIGGER", 0x104: "DSI_LANE",
    0x300: "DSI_TARGET_LINE", 0xD00: "DSI_CMDQ0",
}
OVL_HI = {
    0x040: "L0_ADDR_HI", 0x04C: "L0_ADDR_MSB", 0x060: "L1_ADDR_HI",
    0x06C: "L1_ADDR_MSB", 0x0C0: "L0_EN", 0x0E0: "L1_EN",
}
DSI_CMDQ = {0x000: "CMDQ0", 0x004: "CMDQ1", 0x008: "CMDQ2", 0x00C: "CMDQ3"}
RDMA = {
    0x000: "RDMA_GLB_CTRL", 0x004: "RDMA_INTSTA", 0x010: "RDMA_CON",
    0x014: "RDMA_SIZE0", 0x018: "RDMA_SIZE1", 0x024: "RDMA_M_CON",
    0x02C: "RDMA_SRC_PITCH", 0xF00: "RDMA_S_ADDR", 0xF10: "RDMA_S_ADDR_MSB",
}
MUTEX = {0x008: "MUTEX_CFG", 0x02C: "MUTEX_SOF", 0x030: "MUTEX_MOD",
         0x034: "MUTEX_MOD2"}

BLOCKS = {
    0x31474552: ("OVL0", OVL),
    0x32474552: ("DSI0", DSI),
    0x33474552: ("RDMA0@14014000", RDMA),
    0x35474552: ("OVL0+f00", OVL_HI),
    0x36474552: ("DSI0+d00", DSI_CMDQ),
    0x37474552: ("UFS HCI 0x000", {}),
    0x38474552: ("UFS ufscfg_ao", {}),
    0x39474552: ("UFS ufscfg_pdn", {}),
    0x41474552: ("GPIO data-in", {}),
    0x42474552: ("UFS HCI 0x100", {}),
    0x43474552: ("ufscfg_ao after", {}),
    0x44474552: ("UFS HCI 0x000 after", {}),
    0x45474552: ("UFS UTRD (request)", {}),
    0x46474552: ("UFS response UPIU", {}),
}

TEXT = ("YXNU:cap ", "YXNU:verdict", "YXNU:full", "YXNU:nomutex",
        "YXNU:notrig", "YXNU:nostage2", "YXNU:repeat", "YXNU:refus",
        "YXNU:resv", "YXNU:dtresv", "YXNU:present", "YXNU:build")


def find_blocks(data):
    """Locate {magic, count, base_lo, base_hi, words...} runs."""
    found = []
    for magic, (name, names) in BLOCKS.items():
        tag = struct.pack("<I", magic)
        at = data.find(tag)
        while at >= 0:
            count, lo, hi = struct.unpack_from("<III", data, at + 4)
            if 0 < count <= 250 and at + 16 + count * 4 <= len(data):
                words = struct.unpack_from("<%dI" % count, data, at + 16)
                found.append((name, (hi << 32) | lo, words, names))
            at = data.find(tag, at + 4)
    # Mutex banks: {magic, 64, base_lo, base_hi} repeated four times.
    tag = struct.pack("<I", 0x34474552)
    at = data.find(tag)
    if at >= 0 and at + 10 + 4 * 64 * 4 <= len(data):
        banks = []
        for b in range(4):
            lo, hi = struct.unpack_from("<II", data, at + 8 + b * 8)
            # {magic,count} + 8 base words, then 4x64 register words.
            words = struct.unpack_from("<64I", data, at + 40 + b * 64 * 4)
            banks.append(((hi << 32) | lo, words))
        found.append(("MUTEX", 0, banks, MUTEX))
    return found


def dump_block(name, base, words, names, show_all):
    print("\n== %s base=0x%x words=%d" % (name, base, len(words)))
    for index, value in enumerate(words):
        offset = index * 4
        if not value and not show_all:
            continue
        label = names.get(offset, "")
        print("  %03x  %08x  %s" % (offset, value, label))


def dump_mutex(banks, names, show_all):
    """Decode the stock per-instance layout (BL2_EXT ddp_mutex_set).

    i < 5, stride 0x20: EN=0x20, RST=0x28, SOF=0x2c, MOD=0x30, MOD2=0x34.
    SOF packs bits[2:0]=SOF, bit5=WAIT, bits[8:6]=EOF.
    """
    labels = {0: "disp0", 1: "disp1", 2: "ovl0", 3: "ovl1"}
    print("\n== MUTEX instances (EN 0x20, RST 0x28, SOF 0x2c, MOD 0x30, MOD2 0x34)")
    in_use = {}
    for bank, (base, words) in enumerate(banks):
        print("  bank%d %s base=0x%x" % (bank, labels.get(bank, "?"), base))
        for ident in range(5):
            step = ident * 0x20
            en, rst = words[(0x20 + step) // 4], words[(0x28 + step) // 4]
            sof, mod, mod2 = (words[(0x2c + step) // 4], words[(0x30 + step) // 4],
                              words[(0x34 + step) // 4])
            if not (en or rst or sof or mod or mod2) and not show_all:
                continue
            print("    id=%d en=%d rst=%d sofield=0x%03x (sof=%d wait=%d eof=%d) "
                  "mod=0x%08x mod2=0x%08x%s"
                  % (ident, en, rst, sof, sof & 7, (sof >> 5) & 1, (sof >> 6) & 7,
                     mod, mod2, "  <- in use" if (mod or mod2) else ""))
            if mod or mod2:
                in_use.setdefault(ident, []).append(bank)
    if in_use:
        print("  instance(s) holding a module mask: %s"
              % ", ".join("id=%d on %s" % (ident, ",".join(labels.get(b, "?") for b in bks))
                          for ident, bks in sorted(in_use.items())))
    else:
        print("  no module mask programmed in any bank")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("capture")
    parser.add_argument("--all", action="store_true",
                        help="print zero registers too")
    args = parser.parse_args()
    try:
        data = open(args.capture, "rb").read()
    except OSError as error:
        parser.exit(1, "%s\n" % error)

    print("== text verdicts")
    lines = 0
    for raw in data.split(b"\n"):
        try:
            text = raw.decode("utf-8")
        except UnicodeDecodeError:
            continue
        for head in TEXT:
            at = text.find(head)
            if at >= 0:
                print("  " + text[at:].replace("\x00", "").strip())
                lines += 1
                break
    if not lines:
        print("  (none: this dump predates the sweep image)")

    for name, base, words, names in find_blocks(data):
        if name == "MUTEX":
            dump_mutex(words, names, args.all)
        else:
            dump_block(name, base, words, names, args.all)
    return 0


if __name__ == "__main__":
    sys.exit(main())
