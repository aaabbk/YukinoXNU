#pragma once
#include <lk/types.h>
#include <platform/pmif.h>

/* MT6989 SPMI/PMIF: spmi@1cc04000 with reg-names "pmif"/"spmimst", and the
 * PMIC hangs off it as pmic@4 (compatible "mediatek,mt6363"). The PMIF block
 * is the same software-interface layout the MT6985 helper drives, only the
 * base differs (0x1cc04000 here, 0x1c804000 there).
 */
int mt6989_pmif_open(struct lk_pmif *bus);
/* MT6363_TOPSTATUS (0x1e) as the key driver reads it: a bit reads 0 while the
 * key is held. Mask 0x1 is the power key, mask 0x3 is the home key, which this
 * product wires to volume-up (mediatek,sw-rstkey = KEY_VOLUMEUP). */
#define MT6989_PMIC_SLAVE 4
#define MT6989_TOPSTATUS  0x1e
int mt6989_pmic_topstatus(struct lk_pmif *bus, unsigned char *status);
