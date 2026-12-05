#pragma once
#include <lk/memory_map.h>

struct lk_fdt;

/* MT6989 UFS host controller window. The live iomem map reports
 * "112b0000-112b29ff : 112b0000.ufshci", and the device tree node
 * ufshci@112b0000 declares reg = <0 0x112b0000 0 0x2a00>, so the window is
 * 0x2a00 bytes rather than MT6985's 0x2300. */
int mt6989_ufs_resources(const struct lk_fdt *tree, struct lk_memory_range *range);
