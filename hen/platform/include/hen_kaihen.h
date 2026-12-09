#pragma once
/* kaiHEN code memory (protocol 14+) for the mod loader: the one place that talks to RO.
 * Every function returns a Horizon Result (0 = success) unless noted. */
#include <stddef.h>
#include <stdint.h>
#include <switch.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 1 if kaiHEN reports protocol >= 14 and the RO session works; decided once. */
int hen_kaihen_ready(void);
/* Why it is not ready (or "ready"). Never NULL. */
const char *hen_kaihen_status(void);

/* kaihenMapJitImage of one RX range: `size` bytes of `source` (page-aligned heap) appear at `destination`.
 * The source is inaccessible until hen_unmap_image. */
Result hen_map_image_rx(void *destination, void *source, size_t size);
/* A whole ELF image: pages of `source` with their final permissions (Perm_R/W/X), ascending; uncovered pages are R. */
typedef struct hen_image_range {
	uint64_t offset, size;
	uint32_t perm;
} hen_image_range;
Result hen_map_image(void *destination, void *source, size_t size, const hen_image_range *ranges, size_t count);
Result hen_unmap_image(void *destination, void *source, size_t size);

/* kaihenWriteCode: replace `size` (<= 0x1000) bytes at `address`, published to every core. With `expected` the
 * write happens only if the bytes match (mismatch: 0x35c, nothing written). */
Result hen_write_code(void *address, const void *expected, const void *replacement, size_t size);

/* Address ranges this process has reserved for code images (arenas, mod images) and ranges the kernel refused.
 * A reserved range is not mapped yet, so an svcQueryMemory walk cannot see it: ask here too.
 * `token` is what the owner releases with (hen_claim_remove); permanent claims (bad gaps) are never removed. */
int hen_claim_overlaps(uint64_t base, uint64_t size);
int hen_claim_add(uint64_t base, uint64_t size, const void *token, int permanent);
void hen_claim_remove(const void *token);
/* 1 if [base, base+size) lies inside the ASLR region and outside the heap, alias and stack regions. */
int hen_range_usable(uint64_t base, uint64_t size);

#ifdef __cplusplus
}
#endif
