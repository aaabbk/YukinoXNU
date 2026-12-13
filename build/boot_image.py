"""Bounded boot-image metadata helpers; no device access or signature bypass."""
import hashlib
import struct
import zlib


def align(value, page):
    return (value + page - 1) // page * page


def region(data, offset, size):
    if offset < 0 or size < 0 or offset > len(data) or size > len(data) - offset:
        raise ValueError("image component extends beyond its input")
    return data[offset:offset + size]


def fdt_info(data):
    if len(data) < 40:
        raise ValueError("truncated FDT header")
    magic, total, structure, strings, reserve, version, compatible, _, names_size, tree_size = struct.unpack_from(
        ">10I", data)
    if (magic != 0xD00DFEED or not 40 <= total <= 2 * 1024 * 1024 or total > len(data) or
            version < 17 or compatible > 17 or compatible > version or reserve < 40 or reserve % 8 or
            structure < 40 or structure % 4 or tree_size % 4 or strings < 40):
        raise ValueError("invalid or unsupported FDT header")
    tree = region(data[:total], structure, tree_size)
    names = region(data[:total], strings, names_size)
    end = reserve
    while True:
        address, size = struct.unpack(">QQ", region(data[:total], end, 16))
        end += 16
        if size > (1 << 64) - 1 - address: raise ValueError("FDT reservation overflows")
        if not address and not size: break
    ranges = ((structure, structure + tree_size), (strings, strings + names_size), (reserve, end))
    for i, a in enumerate(ranges):
        for b in ranges[i + 1:]:
            if a[0] < b[1] and b[0] < a[1] and a[0] != a[1] and b[0] != b[1]:
                raise ValueError("overlapping FDT blocks")
    at, depth, root, finished = 0, 0, False, False
    properties = [False] * 64
    root_compatible = []
    while at < len(tree):
        token, = struct.unpack(">I", region(tree, at, 4)); at += 4
        if token == 1:
            end = tree.find(b"\0", at)
            if end < 0 or depth >= 64 or (not depth and (root or end != at)):
                raise ValueError("invalid FDT node")
            if depth: properties[depth - 1] = False
            else: root = True
            properties[depth] = True
            depth += 1
            at = align(end + 1, 4)
        elif token == 2:
            if not depth: raise ValueError("unbalanced FDT")
            depth -= 1
        elif token == 3:
            if not depth or not properties[depth - 1]: raise ValueError("invalid FDT property order")
            size, name = struct.unpack(">II", region(tree, at, 8)); at += 8
            value = region(tree, at, size)
            if name >= len(names) or names.find(b"\0", name) < 0: raise ValueError("invalid FDT string")
            if depth == 1 and names[name:names.find(b"\0", name)] == b"compatible":
                if root_compatible or not value.endswith(b"\0"): raise ValueError("invalid root compatible")
                try: root_compatible = [part.decode("ascii") for part in value[:-1].split(b"\0")]
                except UnicodeDecodeError as error: raise ValueError("non-ASCII root compatible") from error
                if any(not part for part in root_compatible): raise ValueError("empty root compatible")
            at = align(at + size, 4)
        elif token == 4:
            continue
        elif token == 9:
            if depth or not root or at != len(tree): raise ValueError("invalid FDT end")
            finished = True
            break
        else:
            raise ValueError("invalid FDT token")
    if not finished: raise ValueError("unterminated FDT")
    return {"size": total, "sha256": hashlib.sha256(data[:total]).hexdigest(),
            "compatible": root_compatible}


def dt_image_info(data):
    if data[:4] == b"\xd0\x0d\xfe\xed":
        info = fdt_info(data)
        if info["size"] != len(data): raise ValueError("unexpected data after raw DTB")
        return {"kind": "fdt", "entries": [{"offset": 0, **info}]}
    if len(data) < 32: raise ValueError("missing DT image")
    magic, total, header, entry_size, count, entries, page, version = struct.unpack_from(">8I", data)
    if (magic != 0xD7B7AB1E or total != len(data) or header != 32 or entry_size != 32 or
            not 1 <= count <= 128 or entries < header or version != 0 or
            page < 512 or page > 65536 or page & (page - 1)):
        raise ValueError("invalid or unsupported Android DT table")
    region(data, entries, count * entry_size)
    table_end = entries + count * entry_size
    result, occupied = [], []
    for index in range(count):
        size, offset, identity, revision, *custom = struct.unpack_from(">8I", data, entries + index * entry_size)
        if offset < table_end: raise ValueError("DTB overlaps DT table")
        payload = region(data, offset, size)
        for start, end in occupied:
            if offset < end and start < offset + size: raise ValueError("overlapping DT entries")
        occupied.append((offset, offset + size))
        info = fdt_info(payload)
        if info["size"] != size: raise ValueError("DT entry size differs from FDT size")
        result.append({"offset": offset, "id": identity, "revision": revision, "custom": custom, **info})
    return {"kind": "android-dt-table", "version": version, "page_size": page, "entries": result}


def vendor_info(data):
    if len(data) < 2112 or data[:8] != b"VNDRBOOT": raise ValueError("vendor_boot image required")
    version, page, kernel, ramdisk, ramdisk_size = struct.unpack_from("<5I", data, 8)
    header, dtb_size, dtb_address = struct.unpack_from("<IIQ", data, 2096)
    if (version not in (3, 4) or header != (2128 if version == 4 else 2112) or
            page < header or page > 65536 or page & (page - 1) or not dtb_size):
        raise ValueError("invalid vendor_boot layout")
    region(data, 0, header)
    dtb_offset = align(header, page) + align(ramdisk_size, page)
    dtb = region(data, dtb_offset, dtb_size)
    return {"version": version, "page_size": page, "kernel_address": kernel,
            "ramdisk_address": ramdisk, "tags_address": struct.unpack_from("<I", data, 2076)[0],
            "dtb_address": dtb_address, "dtb_offset": dtb_offset, "dtb_size": dtb_size,
            "dtb": dt_image_info(dtb)}


def gzip_payload(data):
    """Deterministic gzip with no optional header fields (MTK's simple decoder)."""
    compressor = zlib.compressobj(9, zlib.DEFLATED, -15)
    compressed = compressor.compress(data) + compressor.flush()
    return b"\x1f\x8b\x08\0\0\0\0\0\x02\xff" + compressed + struct.pack("<II", zlib.crc32(data), len(data))


def empty_vbmeta():
    """A minimal valid AVB vbmeta blob, padded to the conventional 4 KiB.

    The stock loader parses the vbmeta at the captured offset even on an
    unlocked device, and zeros there abort the boot before LK ever runs.
    An empty blob - algorithm NONE, no descriptors, no signature blocks -
    parses cleanly, and with the device unlocked nothing further is
    verified: the same reason kernels whose hashes stopped matching the
    stock vbmeta have always booted. Writing it also repairs partitions
    whose stock vbmeta was already zeroed by an earlier overlong image.
    The 4 KiB length matches what a device vbmeta region conventionally
    holds, so the footer we pair with it never disagrees with the stock
    footer's idea of the region size.
    """
    blob = bytearray(4096)
    blob[0:4] = b"AVB0"
    struct.pack_into("<II", blob, 4, 1, 1)  # required libavb version
    release = b"yukino empty vbmeta"
    blob[128:128 + len(release)] = release
    return bytes(blob)


def empty_footer(image_data_size, vbmeta_offset, vbmeta_size):
    """The AVB footer that pairs with our vbmeta blob (avb_footer.h layout).

    The footer lives in the last 64 bytes of the partition and tells the
    loader where the vbmeta is and how long it is; without a matching one
    the stock footer keeps describing the stock vbmeta, and a replaced
    blob then fails whatever size or hash check the loader performs.
    image_data_size follows avbtool's semantics: the length of the image
    data that precedes the vbmeta.
    """
    footer = bytearray(64)
    footer[0:4] = b"AVBf"
    struct.pack_into("<II", footer, 4, 1, 0)
    struct.pack_into("<QQQ", footer, 12, image_data_size, vbmeta_offset, vbmeta_size)
    return bytes(footer)


def avb_footer(image):
    """Parse the AVB footer in the last 64 bytes of a partition image.

    Returns (original_image_size, vbmeta_offset, vbmeta_size) exactly as the
    stock footer encodes them (avb_footer.h, big-endian). This footer is the
    authoritative description of where the OEM vbmeta lives, and it is the
    one metadata blob the device loader will actually accept.
    """
    if len(image) < 64 or bytes(image[-64:-60]) != b"AVBf":
        raise ValueError("base image carries no AVB footer")
    data_size, vbmeta_offset, vbmeta_size = struct.unpack_from(">QQQ", image, len(image) - 64 + 12)
    if not vbmeta_size or vbmeta_offset + vbmeta_size > len(image) - 64:
        raise ValueError("base AVB footer describes an impossible vbmeta range")
    return data_size, vbmeta_offset, vbmeta_size


def overlay_on_base(base, front, trailer=None, trailer_offset=None):
    """Overlay a packed boot front (and optional trailer) onto a factory
    partition image, keeping its stock AVB vbmeta and footer byte-for-byte.

    The loader verifies this partition's vbmeta against the OEM key, so a
    re-signed blob (avbtool test key or an empty one) is rejected outright;
    the only metadata that has ever booted is the stock one. Starting from
    the factory image preserves it untouched. The Android trailer rides past
    the vbmeta in the partition's spare space, where the loader never hashes
    it but LK reads it back over UFS at the compiled-in offset.
    """
    image = bytearray(base)
    data_size, vbmeta_offset, vbmeta_size = avb_footer(image)
    if len(front) > vbmeta_offset:
        raise ValueError("boot front collides with the stock vbmeta")
    # Clear the signed data region so no partial stock kernel remains, then
    # write the new boot header, kernel slot, ramdisk and DTB at the front.
    image[:vbmeta_offset] = bytes(vbmeta_offset)
    image[:len(front)] = front
    if trailer:
        if trailer_offset is None:
            raise ValueError("a trailer needs an explicit offset")
        end = trailer_offset + len(trailer)
        vbmeta_end = vbmeta_offset + vbmeta_size
        footer_start = len(image) - 64
        if trailer_offset < len(front):
            raise ValueError("trailer overlaps the boot front")
        if not (end <= vbmeta_offset or trailer_offset >= vbmeta_end):
            raise ValueError("trailer overlaps the stock vbmeta")
        if end > footer_start:
            raise ValueError("trailer reaches the stock AVB footer")
        image[trailer_offset:end] = trailer
    return bytes(image), {"image_data_size": data_size, "vbmeta_offset": vbmeta_offset,
                          "vbmeta_size": vbmeta_size}


def avbtool_resign(image, vbmeta_offset, trailer_offset, trailer_size, key_path,
                   partition_size, salt="00000000000000000000000000000000"):
    """Replace the empty vbmeta/footer pair with a self-signed AVB chain.

    Runs the AOSP avbtool over the image data preceding the vbmeta offset
    (the boot header, kernel, ramdisk and dtb - everything the loader
    parses), which appends a real SHA256_RSA2048-signed vbmeta with a
    hash descriptor for this very data at that offset and writes the
    matching footer at the end of the partition. The Android trailer
    rides after the vbmeta and stays outside the signed range, exactly
    like before. A fixed salt keeps the build deterministic.
    """
    import subprocess, sys, tempfile
    from pathlib import Path
    root = Path(__file__).resolve().parent.parent
    avbtool = root / "build/tools/avbtool.py"
    trailer = bytes(image[trailer_offset:trailer_offset + trailer_size])
    base = bytes(image[:vbmeta_offset])
    with tempfile.TemporaryDirectory(prefix="avb-sign-") as temporary:
        target = Path(temporary) / "base.img"
        target.write_bytes(base)
        subprocess.run([sys.executable, str(avbtool), "add_hash_footer",
                        "--image", str(target), "--partition_name", "boot",
                        "--partition_size", str(partition_size),
                        "--key", str(key_path),
                        "--algorithm", "SHA256_RSA2048", "--salt", salt],
                       check=True, stdout=subprocess.DEVNULL)
        signed = bytearray(target.read_bytes())
    if len(signed) != partition_size:
        raise ValueError("avbtool produced an unexpected image size")
    if trailer:
        signed[trailer_offset:trailer_offset + trailer_size] = trailer
    return bytes(signed)


def lz4_legacy_payload(data):
    """LZ4-legacy stream of literal-only blocks, 4 MiB per block.

    The stock bootloader decodes this exact container for its own kernel;
    literal-only blocks are the simplest stream a conforming LZ4 decoder
    accepts, and the payload is already incompressible bundle data. 4 MiB is
    the block size the reference `lz4 -l` encoder emits, so a vendor decoder
    that only ever met its own firmware never sees an unfamiliar block."""
    out = bytearray(struct.pack("<I", 0x184C2102))
    for offset in range(0, len(data), 4 * 1024 * 1024):
        block = data[offset:offset + 4 * 1024 * 1024]
        literals = len(block)
        sequence = bytearray()
        if literals < 15:
            sequence.append(literals << 4)
        else:
            sequence.append(15 << 4)
            remaining = literals - 15
            while remaining >= 255:
                sequence.append(255)
                remaining -= 255
            sequence.append(remaining if remaining > 0 else 0)
        sequence += block
        out += struct.pack("<I", len(sequence)) + sequence
    return bytes(out)


def empty_ramdisk():
    # Deterministic newc trailer in gzip; non-empty payload for diagnostic boots.
    name = b"TRAILER!!!\0"
    fields = [0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, len(name), 0]
    cpio = b"070701" + b"".join(f"{value:08x}".encode() for value in fields) + name
    return gzip_payload(cpio + bytes((-len(cpio)) % 4))


def pack_v2(header, kernel, vendor, live_fdt=None, ramdisk=None, compression="gzip",
            partition_size=None, trailer=None, initramfs=None, trailer_offset=None,
            vbmeta_offset=None):
    if (len(header) < 1584 or header[:8] != b"ANDROID!" or
            struct.unpack_from("<I", header, 40)[0] != 4 or
            struct.unpack_from("<I", header, 20)[0] != 1584 or
            not struct.unpack_from("<I", header, 8)[0] or struct.unpack_from("<I", header, 12)[0]):
        raise ValueError("expected the captured kernel-only boot v4 header, not init_boot")
    if (len(kernel) < 68 or len(kernel) >= 1 << 32 or kernel[56:60] != b"ARM\x64" or
            struct.unpack_from("<Q", kernel, 16)[0] != len(kernel) or
            struct.unpack_from("<I", kernel)[0] & 0xFC000000 != 0x14000000):
        raise ValueError("invalid raw lk Image")
    branch, reserved, offset, size, flags, r2, r3, r4, _, pe = struct.unpack_from("<IIQQQQQQII", kernel)
    displacement = branch & 0x3ffffff
    if displacement & (1 << 25): displacement -= 1 << 26
    if (not 64 <= displacement * 4 < len(kernel) or offset != 0x80000 or flags != 8 or
            any((reserved, r2, r3, r4, pe))):
        raise ValueError("unsupported lk entry header")
    source = vendor_info(vendor)
    if live_fdt is not None:
        live = set(fdt_info(live_fdt)["compatible"])
        if not live or not any(live.intersection(entry["compatible"]) for entry in source["dtb"]["entries"]):
            raise ValueError("vendor DTB does not match live FDT compatible")
    dtb = region(vendor, source["dtb_offset"], source["dtb_size"])
    ramdisk = empty_ramdisk() if ramdisk is None else ramdisk
    if not ramdisk or len(ramdisk) >= 1 << 32: raise ValueError("non-empty bounded ramdisk required")
    kernel_address, ramdisk_address, dtb_address = (source[key] for key in (
        "kernel_address", "ramdisk_address", "dtb_address"))
    if kernel_address % source["page_size"]: raise ValueError("kernel load address must be page aligned")
    loaded = ((kernel_address, len(kernel)), (ramdisk_address, len(ramdisk)), (dtb_address, len(dtb)))
    for index, (base, size) in enumerate(loaded):
        if not base or size > (1 << 64) - 1 - base: raise ValueError("invalid load range")
        for other, length in loaded[index + 1:]:
            if base < other + length and other < base + size: raise ValueError("overlapping load ranges")
    if compression == "gzip": kernel = gzip_payload(kernel)
    elif compression == "lz4": kernel = lz4_legacy_payload(kernel)
    elif compression != "none": raise ValueError("unsupported kernel compression")
    command = header[44:1580].split(b"\0", 1)[0] + b" " + vendor[28:2076].split(b"\0", 1)[0]
    command = command.strip()
    if len(command) >= 1536: raise ValueError("combined stock command line exceeds v2 capacity")
    result = bytearray(1660)
    result[:8] = b"ANDROID!"
    struct.pack_into("<10I", result, 8, len(kernel), kernel_address, len(ramdisk), ramdisk_address,
                     0, 0, source["tags_address"], source["page_size"], 2,
                     struct.unpack_from("<I", header, 16)[0])
    result[48:64] = vendor[2080:2096]
    result[64:576] = command[:512].ljust(512, b"\0")
    result[608:1632] = command[512:].ljust(1024, b"\0")
    digest = hashlib.sha1()
    for payload in (kernel, ramdisk, b"", b"", dtb):
        digest.update(payload); digest.update(struct.pack("<I", len(payload)))
    result[576:608] = digest.digest().ljust(32, b"\0")
    struct.pack_into("<I", result, 1644, 1660)
    struct.pack_into("<IQ", result, 1648, len(dtb), dtb_address)
    page = source["page_size"]
    for payload in (kernel, ramdisk, dtb):
        result.extend(bytes((-len(result)) % page)); result.extend(payload)
    front = len(result)
    result.extend(bytes((-len(result)) % page))
    # The Android Image trailer sits past every header-declared range: the
    # stock loader never maps it, and LK reads it back through UFS by GPT name.
    # It is deliberately excluded from the digest above.
    if trailer is not None:
        if not trailer or len(trailer) >= 1 << 32:
            raise ValueError("non-empty bounded trailer required")
        if partition_size is None:
            raise ValueError("trailer requires the captured partition size")
        if trailer_offset is not None:
            # The stock loader verifies this partition's AVB footer and
            # vbmeta, so the image must end before the captured vbmeta
            # offset. Both offsets divide evenly into 2 MiB, so the trailer
            # is simply placed at a fixed, page-aligned offset far below it.
            if initramfs is not None:
                raise ValueError("trailer_offset and initramfs are exclusive")
            if trailer_offset < len(result) or trailer_offset + len(trailer) > partition_size:
                raise ValueError("trailer offset exceeds the boot partition")
            result.extend(bytes(trailer_offset - len(result)))
            result.extend(trailer)
        elif initramfs is not None:
            # The loader also caps the ramdisk it will map, so both the stock
            # initramfs and the Android Image ride past the boot image. A
            # 24-byte descriptor directly before the payload carries the
            # partition offset and length LK must read back through UFS.
            if not initramfs or len(initramfs) >= 1 << 32:
                raise ValueError("non-empty bounded initramfs required")
            padded = initramfs + bytes((-len(initramfs)) % 4096)
            total = len(padded) + 24 + len(trailer)
            pad = partition_size - len(result) - total
            if pad < 0:
                raise ValueError("boot image, initramfs and payload exceed the partition")
            offset = len(result) + pad
            result.extend(bytes(pad))
            result.extend(padded)
            result.extend(b"YINI" + struct.pack("<IQQ", 0, len(initramfs), offset))
            result.extend(trailer)
        else:
            # Pin the trailer to the end of the partition: LK reads a fixed
            # tail window, so the payload must not straddle its start.
            pad = partition_size - len(result) - len(trailer)
            if pad < 0:
                raise ValueError("boot image plus trailer exceeds the partition")
            if vbmeta_offset is not None:
                raise ValueError("an end-pinned trailer leaves no room for the AVB footer")
            result.extend(bytes(pad))
            result.extend(trailer)
    # The loader parses the vbmeta at the captured offset even on unlocked
    # devices, so every image long enough to reach it must carry a valid
    # blob there - and writing one also repairs a partition whose stock
    # vbmeta an earlier overlong image zeroed out.
    if vbmeta_offset is not None:
        blob = empty_vbmeta()
        end = vbmeta_offset + len(blob)
        if vbmeta_offset < front:
            raise ValueError("vbmeta offset collides with the image front")
        if partition_size is not None and end > partition_size:
            raise ValueError("vbmeta offset exceeds the boot partition")
        if trailer is not None and trailer_offset is not None and not (
                end <= trailer_offset or trailer_offset + len(trailer) <= vbmeta_offset):
            raise ValueError("trailer overlaps the vbmeta blob")
        if len(result) < end:
            result.extend(bytes(end - len(result)))
        result[vbmeta_offset:vbmeta_offset + len(blob)] = blob
        # Pair the blob with our own footer in the last 64 bytes of the
        # partition: the stock footer still describes the stock vbmeta's
        # extent, and any size or hash check against it fails on our blob.
        # This is the full AVB convention - the footer points at the vbmeta
        # this very image wrote, so every number the loader reads is ours.
        if partition_size is not None:
            footer = empty_footer(vbmeta_offset, vbmeta_offset, len(blob))
            if len(result) > partition_size - len(footer):
                raise ValueError("image data exceeds the footer position")
            result.extend(bytes(partition_size - len(footer) - len(result)))
            result.extend(footer)
    if partition_size is not None and (partition_size <= 0 or len(result) > partition_size):
        raise ValueError("boot image exceeds the device boot partition size")
    return bytes(result), source


# Written into the boot partition's spare tail by pack_v4 so the loader can
# say whether the whole image survived in RAM (see lk_boot_image_scan).
BOOT_IMAGE_MARKER = b"YKBOOT01"


def pack_v4(header, kernel, vendor, live_fdt=None, ramdisk=None, compression="gzip",
            partition_size=None, pad_to_partition=False):
    """Preserve the stock v4 boot header and replace kernel/ramdisk.

    v4 boot images carry no load addresses or DTB; the bootloader takes those
    from the stock vendor_boot. No AVB signature is copied or forged, so the
    target must accept unsigned images (verified unlocked/orange state)."""
    if (len(header) < 1584 or header[:8] != b"ANDROID!" or
            struct.unpack_from("<I", header, 40)[0] != 4 or
            struct.unpack_from("<I", header, 20)[0] != 1584 or
            not struct.unpack_from("<I", header, 8)[0]):
        raise ValueError("expected the captured boot v4 header")
    branch, reserved, offset, size, flags, r2, r3, r4, _, pe = struct.unpack_from("<IIQQQQQQII", kernel)
    displacement = branch & 0x3ffffff
    if displacement & (1 << 25): displacement -= 1 << 26
    if (len(kernel) < 68 or len(kernel) >= 1 << 32 or kernel[56:60] != b"ARM\x64" or
            size != len(kernel) or branch & 0xFC000000 != 0x14000000 or
            not 64 <= displacement * 4 < len(kernel) or offset != 0x80000 or flags != 8 or
            any((reserved, r2, r3, r4, pe))):
        raise ValueError("invalid raw lk Image")
    source = vendor_info(vendor)
    if live_fdt is not None:
        live = set(fdt_info(live_fdt)["compatible"])
        if not live or not any(live.intersection(entry["compatible"]) for entry in source["dtb"]["entries"]):
            raise ValueError("vendor DTB does not match live FDT compatible")
    # An empty ramdisk is a real configuration, not a mistake: the stock MTK
    # v4 boot partition carries ramdisk_size = 0 and keeps the generic ramdisk
    # in init_boot. Anything non-empty is bounded so the header field fits.
    ramdisk = b"" if ramdisk is None else ramdisk
    if len(ramdisk) >= 1 << 32:
        raise ValueError("ramdisk exceeds the header field")
    # Android enters the kernel at the vendor_boot kernel_addr, and the stock
    # Image declares text_offset 0 for exactly that reason. The lk Image is
    # linked for QEMU's loader, which wants 0x80000, so the copy that goes
    # into the boot image is re-stamped: the vendor LK computes kernel_addr +
    # text_offset, and 0x80000 lands past the 406 KB image.
    kernel = bytearray(kernel)
    struct.pack_into("<Q", kernel, 8, 0)
    kernel = bytes(kernel)
    # The stock bootloader decompresses this slot through the format the
    # vendor image ships: LZ4-legacy on the v4 GKI path, gzip on the
    # legacy v2 path. A raw Image would be rejected before any entry.
    if compression == "gzip": kernel = gzip_payload(kernel)
    elif compression == "lz4": kernel = lz4_legacy_payload(kernel)
    elif compression != "none": raise ValueError("unsupported kernel compression")

    page = 4096  # boot header v3/v4 fixes the page size at 4096.
    result = bytearray(header[:page])
    struct.pack_into("<I", result, 8, len(kernel))
    struct.pack_into("<I", result, 12, len(ramdisk))
    struct.pack_into("<I", result, 20, 1584)
    struct.pack_into("<I", result, 40, 4)
    struct.pack_into("<I", result, 1580, 0)  # no signature is copied
    result[1584:page] = bytes(page - 1584)
    result.extend(bytes((-len(result)) % page)); result.extend(kernel)
    result.extend(bytes((-len(result)) % page)); result.extend(ramdisk)
    result.extend(bytes((-len(result)) % page))
    if partition_size is not None and (partition_size <= 0 or len(result) > partition_size):
        raise ValueError("boot image exceeds the device boot partition size")
    if pad_to_partition:
        if partition_size is None:
            raise ValueError("padding requires a captured partition size")
        result.extend(bytes(partition_size - len(result)))
    # Verification marker in the spare tail. The loader parses only the front
    # the header describes, so bytes 4 KiB before the end of the partition are
    # never read by it; if they still read back as this marker from RAM, the
    # loader kept the whole image (including the tail) in memory and a boot
    # payload can replace a read over the loader's slow UFS driver.
    if pad_to_partition and partition_size is not None and partition_size > 0x10000:
        marker_at = partition_size - 0x1000
        while len(result) < marker_at + len(BOOT_IMAGE_MARKER):
            result.append(0)
        result[marker_at:marker_at + len(BOOT_IMAGE_MARKER)] = BOOT_IMAGE_MARKER
    return bytes(result), source
