/* MT6989 inherited-UFS glue for XNU. The kernel must find the controller in
 * exactly the state the bootloader left it in; the loader never re-probes it on
 * this path (that cold probe is what broke the stock kernel's ufshcd).
 *
 * The link sequence itself is the MT6985 adaptation of MiCode's ufs-mediatek
 * driver and drives the same two syscon windows, which live at the same
 * addresses on this SoC: live.dts syscon@112b8000 "mediatek,mt6989-ufscfg_ao"
 * and syscon@112bb000 "mediatek,mt6989-ufscfg_pdn". Everything SoC-specific is
 * the controller window and its compatible string.
 */
#include <lk/xnu_storage.h>
#include <platform/ufs.h>

int lk_xnu_platform_ufs_resource(const char *compatible, lk_u64 address, lk_u64 size)
{
    const char expected[]="mediatek,mt8183-ufshci";
    /* dts/live.dts ufshci@112b0000: compatible "mediatek,mt8183-ufshci",
     * reg = <0 0x112b0000 0 0x2a00>. The live iomem map agrees:
     * "112b0000-112b29ff : 112b0000.ufshci". */
    if (!compatible || address!=0x112b0000 || size!=0x2a00) return LK_BLOCK_UNSUPPORTED;
    for (unsigned i=0;i<sizeof(expected);++i)
        if (compatible[i]!=expected[i]) return LK_BLOCK_UNSUPPORTED;
    return 0;
}
int lk_xnu_platform_ufs(const char *compatible, lk_u64 address, lk_u64 size,
                        const struct lk_dma_io *io, lk_u32 *mode)
{
    int error=lk_xnu_platform_ufs_resource(compatible,address,size);
    /* Legacy single-doorbell mode: UFS_UIC_BASE(0x28) bit0 must be clear. The
     * MCQ check is controller-version independent, so the MT6985 helper is
     * reused instead of duplicated. */
    return error ? error:mt6985_ufs_legacy_mode(io,mode);
}

static lk_u32 power_read(void *context,lk_u32 offset)
{return *(volatile lk_u32 *)((lk_uptr)context+offset);}
static void power_write(void *context,lk_u32 offset,lk_u32 value)
{
    *(volatile lk_u32 *)((lk_uptr)context+offset)=value;
#if defined(__aarch64__)
    __asm__ volatile("dsb sy" ::: "memory");
#endif
}
int lk_xnu_platform_ufs_prepare(const struct lk_dma_io *io,lk_u64 (*map)(lk_u64,lk_u64),
                                 struct lk_ufs_link_state *state,int recover)
{
    if(!map)return LK_BLOCK_INVALID;
    lk_u64 ao=map(0x112b8000,0x1000),pdn=map(0x112bb000,0x1000);
    if(!ao || !pdn)return LK_BLOCK_IO;
    struct lk_dma_io a={.context=(void *)(lk_uptr)ao,.read32=power_read,.write32=power_write};
    struct lk_dma_io p={.context=(void *)(lk_uptr)pdn,.read32=power_read,.write32=power_write};
    return mt6985_ufs_prepare(io,&a,&p,state,recover);
}
int lk_xnu_platform_ufs_power(const struct lk_dma_io *io,struct lk_ufs_power_state *state,unsigned gear)
{return mt6985_ufs_power(io,state,gear);}
