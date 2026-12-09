#pragma once
#include <lk/types.h>
#include <lk/simplefb.h>

/* The loader writes Apple's boot_args, so its shape follows the pinned kernel
 * generation. xnu-12377 sets BOOT_LINE_LENGTH to 1024 (1152 bytes) and reads
 * BA_BOOT_FLAGS at +1136; xnu-8796 still uses 608 (736 bytes, +720). The
 * legacy shape left the 12377 kernel reading bootFlags/memSizeActual past the
 * end of the structure, so 12377 is the default and 8796 is the opt-in.
 * build/lk.mk passes -DYUKINO_XNU_8796=1 for that generation. */
#if defined(YUKINO_XNU_8796)
#define LK_XNU_COMMAND_LINE_SIZE 608U
#define LK_XNU_BOOT_ARGS_BYTES 736U
#define LK_XNU_BOOT_FLAGS_OFFSET 720U
#define LK_XNU_ACTUAL_MEMORY_OFFSET 728U
#else
#define LK_XNU_COMMAND_LINE_SIZE 1024U
#define LK_XNU_BOOT_ARGS_BYTES 1152U
#define LK_XNU_BOOT_FLAGS_OFFSET 1136U
#define LK_XNU_ACTUAL_MEMORY_OFFSET 1144U
#endif
#define LK_XNU_METADATA_SIZE 65536ULL
#define LK_XNU_ADT_OFFSET 4096ULL
#define LK_XNU_STACK_OFFSET 49152ULL

/* ABI for pexpert/arm64/boot.h (revision/version 2) of the pinned generation.
 * Fixed-width physical/virtual values, independent of the build host ABI.
 * The pointer in device_tree is VIRTUAL; x0 at entry is PHYSICAL boot_args.
 */
struct lk_xnu_video {
    lk_u64 base, display, row_bytes, width, height, depth;
};
struct lk_xnu_boot_args {
    __UINT16_TYPE__ revision, version;
    lk_u64 virtual_base, physical_base, memory_size, top_of_kernel_data;
    struct lk_xnu_video video;
    lk_u32 machine_type;
    lk_u64 device_tree;
    lk_u32 device_tree_size;
    char command_line[LK_XNU_COMMAND_LINE_SIZE];
    lk_u64 boot_flags, actual_memory_size;
};
_Static_assert(sizeof(struct lk_xnu_boot_args) == LK_XNU_BOOT_ARGS_BYTES, "XNU boot_args size");
_Static_assert(__builtin_offsetof(struct lk_xnu_boot_args, virtual_base) == 8, "XNU virtual base");
_Static_assert(__builtin_offsetof(struct lk_xnu_boot_args, video) == 40, "XNU Boot_Video");
_Static_assert(__builtin_offsetof(struct lk_xnu_boot_args, device_tree) == 96, "XNU tree pointer");
_Static_assert(__builtin_offsetof(struct lk_xnu_boot_args, command_line) == 108, "XNU command line");
_Static_assert(__builtin_offsetof(struct lk_xnu_boot_args, boot_flags) ==
               LK_XNU_BOOT_FLAGS_OFFSET, "XNU boot flags");
_Static_assert(__builtin_offsetof(struct lk_xnu_boot_args, actual_memory_size) ==
               LK_XNU_ACTUAL_MEMORY_OFFSET, "XNU actual memory size");

struct lk_xnu_args_input {
    lk_u64 virtual_base, physical_base, memory_size, actual_memory_size;
    lk_u64 top_of_kernel_data, adt_base;
    lk_u32 adt_size;
    const char *command_line;
    const struct lk_framebuffer *framebuffer;
};
/* No MMIO or allocation. Failed construction clears the output. */
int lk_xnu_build_args(const struct lk_xnu_args_input *input, struct lk_xnu_boot_args *args);
int lk_xnu_check_args(const struct lk_xnu_boot_args *args);
