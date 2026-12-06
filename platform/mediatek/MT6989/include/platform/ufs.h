#pragma once
#include <lk/memory_map.h>
#include <lk/ufs.h>

struct lk_fdt;

/* MT6989 UFS host controller window. The live iomem map reports
 * "112b0000-112b29ff : 112b0000.ufshci", and the device tree node
 * ufshci@112b0000 declares reg = <0 0x112b0000 0 0x2a00>, so the window is
 * 0x2a00 bytes rather than MT6985's 0x2300. */
int mt6989_ufs_resources(const struct lk_fdt *tree, struct lk_memory_range *range);

/* The two syscon windows the link sequence drives are at the same addresses as
 * MT6985: dts/live.dts has syscon@112b8000 "mediatek,mt6989-ufscfg_ao" and
 * syscon@112bb000 "mediatek,mt6989-ufscfg_pdn". The cold-probe sequence below
 * is therefore shared with the MT6985 port instead of duplicated. */
int mt6985_ufs_legacy_mode(const struct lk_dma_io *, lk_u32 *);
int mt6985_ufs_prepare(const struct lk_dma_io *, const struct lk_dma_io *,
                       const struct lk_dma_io *, struct lk_ufs_link_state *, int);
int mt6985_ufs_power(const struct lk_dma_io *, struct lk_ufs_power_state *, unsigned);
