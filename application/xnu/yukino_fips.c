/* SPDX-License-Identifier: MIT
 *
 * The 32-byte POST HMAC field Apple's kernel carries in __fips_hmacs.
 *
 * XnuPrelink folds this kernel into a kernel collection and, after moving
 * __TEXT_EXEC,__text, reseals that text with
 *
 *   HMAC-SHA256(key = one zero byte, message = the first __TEXT_EXEC,__text)
 *
 * and stores the digest in the single 32-byte section named __fips_hmacs
 * (fileset_segmented.patch_entry_header). A source-built kernel has to carry
 * the field for the same contract; UniXNU's seal-source-crypto-kernel.py fills
 * it the same way after linking.
 *
 * This port links BearSSL rather than Apple's FIPS corecrypto provider, so no
 * boot path reads the field: it exists so the prelink emitter can place and
 * seal it exactly where the collection layout expects it. Keep it 32 bytes and
 * keep exactly one of them.
 */
#define YUKINO_FIPS_HMACS_BYTES 32

__attribute__((used, section("__DATA_CONST,__fips_hmacs"), aligned(32)))
const unsigned char yukino_fips_hmacs[YUKINO_FIPS_HMACS_BYTES] = { 0 };

/* The emitter and the sealer look the section up by name and size through the
 * Mach-O tables, so a stray reference from C would only risk dead-stripping the
 * whole thing. used + a named section is enough; no symbol export. */
