/* kaiHEN code memory for the mod loader. See hen_kaihen.h. */
#include "hen_kaihen.h"

#include <kaihen.h>
#include <stdio.h>
#include <string.h>

#define HEN_MIN_PROTOCOL 14

static Service s_ro;
static Mutex s_lock;
static int s_state;  /* 0 not decided, 1 ready, -1 not available */
static char s_status[96] = "not checked";

static void decide(void)
{
	Service hen;
	HenStatus st;
	memset(&st, 0, sizeof st);
	Result rc = kaihenGetRoSession(&s_ro);
	if (R_SUCCEEDED(rc)) {
		rc = kaihenOpenHomebrewSession(&s_ro, &hen);
		if (R_SUCCEEDED(rc)) {
			rc = henGetStatus(&hen, &st);
			serviceClose(&hen);
		}
	}
	if (R_FAILED(rc)) {
		snprintf(s_status, sizeof s_status, "kaiHEN is not available (result 0x%x)", rc);
		s_state = -1;
	} else if (st.protocol_version < HEN_MIN_PROTOCOL) {
		snprintf(s_status, sizeof s_status, "kaiHEN protocol %u is older than %d", (unsigned)st.protocol_version,
			HEN_MIN_PROTOCOL);
		s_state = -1;
	} else {
		snprintf(s_status, sizeof s_status, "kaiHEN protocol %u", (unsigned)st.protocol_version);
		s_state = 1;
	}
}

int hen_kaihen_ready(void)
{
	mutexLock(&s_lock);
	if (s_state == 0) {
		decide();
	}
	const int ready = s_state > 0;
	mutexUnlock(&s_lock);
	return ready;
}

const char *hen_kaihen_status(void)
{
	return s_status;
}

Result hen_map_image_rx(void *destination, void *source, size_t size)
{
	if (!hen_kaihen_ready()) {
		return MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
	}
	const KaihenJitImageRange range = {0, size, Perm_Rx, 0};
	return kaihenMapJitImage(destination, source, size, &range, 1);
}

Result hen_map_image(void *destination, void *source, size_t size, const hen_image_range *ranges, size_t count)
{
	KaihenJitImageRange r[32];
	if (count == 0 || count > 32) {
		return MAKERESULT(Module_Libnx, LibnxError_BadInput);
	}
	if (!hen_kaihen_ready()) {
		return MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
	}
	for (size_t i = 0; i < count; i++) {
		r[i] = (KaihenJitImageRange){ranges[i].offset, ranges[i].size, ranges[i].perm, 0};
	}
	return kaihenMapJitImage(destination, source, size, r, count);
}

Result hen_unmap_image(void *destination, void *source, size_t size)
{
	if (!hen_kaihen_ready()) {
		return MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
	}
	return kaihenUnmapJitImage(destination, source, size);
}

Result hen_write_code(void *address, const void *expected, const void *replacement, size_t size)
{
	if (address == NULL || replacement == NULL || size == 0 || size > 0x1000) {
		return MAKERESULT(Module_Libnx, LibnxError_BadInput);
	}
	if (!hen_kaihen_ready()) {
		return MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
	}
	unsigned char payload[0x2000];
	size_t payload_size = 0;
	KaihenCodeWrite write = {(u64)(uintptr_t)address, (u32)size, 0};
	if (expected != NULL) {
		write.flags = KaihenCodeWriteFlag_CheckExpected;
		memcpy(payload, expected, size);
		payload_size = size;
	}
	memcpy(payload + payload_size, replacement, size);
	payload_size += size;
	u32 written = 0;
	mutexLock(&s_lock);
	const Result rc = kaihenWriteCode(&s_ro, &write, 1, payload, payload_size, &written);
	mutexUnlock(&s_lock);
	return rc;
}

#define HEN_CLAIMS 320
static struct {
	uint64_t base, size;
	const void *token;
	int permanent;
} s_claims[HEN_CLAIMS];
static Mutex s_claim_lock;

int hen_claim_overlaps(uint64_t base, uint64_t size)
{
	int hit = 0;
	mutexLock(&s_claim_lock);
	for (int i = 0; i < HEN_CLAIMS && !hit; i++) {
		hit = s_claims[i].size != 0 && base < s_claims[i].base + s_claims[i].size && s_claims[i].base < base + size;
	}
	mutexUnlock(&s_claim_lock);
	return hit;
}

int hen_claim_add(uint64_t base, uint64_t size, const void *token, int permanent)
{
	int ok = 0;
	mutexLock(&s_claim_lock);
	for (int i = 0; i < HEN_CLAIMS && !ok; i++) {
		if (s_claims[i].size == 0) {
			s_claims[i].base = base;
			s_claims[i].size = size;
			s_claims[i].token = token;
			s_claims[i].permanent = permanent;
			ok = 1;
		}
	}
	mutexUnlock(&s_claim_lock);
	return ok;
}

void hen_claim_remove(const void *token)
{
	mutexLock(&s_claim_lock);
	for (int i = 0; i < HEN_CLAIMS; i++) {
		if (s_claims[i].size != 0 && !s_claims[i].permanent && s_claims[i].token == token) {
			s_claims[i].size = 0;
		}
	}
	mutexUnlock(&s_claim_lock);
}

static int overlaps(uint64_t a, uint64_t asz, uint64_t b, uint64_t bsz)
{
	return bsz != 0 && a < b + bsz && b < a + asz;
}

int hen_range_usable(uint64_t base, uint64_t size)
{
	static uint64_t aslr[2], heap[2], alias[2], stack[2];
	static int known;
	if (!known) {
		svcGetInfo(&aslr[0], InfoType_AslrRegionAddress, CUR_PROCESS_HANDLE, 0);
		svcGetInfo(&aslr[1], InfoType_AslrRegionSize, CUR_PROCESS_HANDLE, 0);
		svcGetInfo(&heap[0], InfoType_HeapRegionAddress, CUR_PROCESS_HANDLE, 0);
		svcGetInfo(&heap[1], InfoType_HeapRegionSize, CUR_PROCESS_HANDLE, 0);
		svcGetInfo(&alias[0], InfoType_AliasRegionAddress, CUR_PROCESS_HANDLE, 0);
		svcGetInfo(&alias[1], InfoType_AliasRegionSize, CUR_PROCESS_HANDLE, 0);
		svcGetInfo(&stack[0], InfoType_StackRegionAddress, CUR_PROCESS_HANDLE, 0);
		svcGetInfo(&stack[1], InfoType_StackRegionSize, CUR_PROCESS_HANDLE, 0);
		known = 1;
	}
	if (aslr[1] != 0 && (base < aslr[0] || base + size > aslr[0] + aslr[1])) {
		return 0;
	}
	return !overlaps(base, size, heap[0], heap[1]) && !overlaps(base, size, alias[0], alias[1]) &&
	       !overlaps(base, size, stack[0], stack[1]) && !hen_claim_overlaps(base, size);
}
