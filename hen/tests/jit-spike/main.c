// kaiHEN JIT / code-patch spike for Switch 2 (spec: hen/MODS-PORT-PLAN.md, section 4).
// Tests T0..T6. One result line per test on screen and in sdmc:/switch/jit-spike.log:
//   Tn.name: PASS|FAIL rc=0x... detail
// Each line is also written with fflush + fsync + fclose, so a crash keeps it. "Tn.start" goes first.
// Touches only this NRO's own .text, the JIT arenas it creates and images it maps itself.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <switch.h>

#include <kaihen.h>

#define LOG_PATH "sdmc:/switch/jit-spike.log"

typedef int (*fn_t)(void);

// A function in our own .text with a known 8-byte body: mov w0,#1; ret.
extern int jit_victim(void);
__asm__(".text\n.balign 16\n.global jit_victim\n.type jit_victim,%function\njit_victim:\n"
        "mov w0,#1\nret\n");

#define A64_MOV_W0(n) (0x52800000u | ((u32)(n) << 5))
#define A64_RET 0xD65F03C0u
#define A64_NOP 0xD503201Fu

static void logLine(const char* fmt, ...) {
	char buf[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	printf("%s\n", buf);
	consoleUpdate(NULL);
	FILE* f = fopen(LOG_PATH, "ab");
	if (f) {
		fprintf(f, "%s\n", buf);
		fflush(f);
		fsync(fileno(f));
		fclose(f);
	}
}

static const char* permStr(u32 p) {
	switch (p & 7) {
	case Perm_R: return "R";
	case Perm_Rw: return "RW";
	case Perm_Rx: return "RX";
	case 0: return "-";
	default: return "?";
	}
}

int main(void);

static void put32(void* base, size_t off, u32 v) { memcpy((char*)base + off, &v, 4); }

static Service g_ro;
static Jit g_jit;
static int g_t1ok, g_t3ok;

// ---------------------------------------------------------------- T0
static void t0(void) {
	logLine("T0.start");
	HenStatus st = {0};
	Service hen;
	Result rc = kaihenGetRoSession(&g_ro);
	if (R_SUCCEEDED(rc)) rc = kaihenOpenHomebrewSession(&g_ro, &hen);
	int ownHandle = 0;
	if (R_SUCCEEDED(rc)) {
		rc = henGetStatus(&hen, &st);
		Handle h = INVALID_HANDLE;
		if (R_SUCCEEDED(henGetProcessHandle(&hen, &h)) && h != INVALID_HANDLE) {
			ownHandle = 1;
			svcCloseHandle(h);
		}
		serviceClose(&hen);
	}
	MemoryInfo mi = {0};
	u32 pi;
	svcQueryMemory(&mi, &pi, (u64)(uintptr_t)&main);
	logLine("T0.env: %s rc=0x%x protocol=%u text=%lx-%lx hinted73=%d hinted77=%d hinted4B=%d ownHandle=%d",
	        R_SUCCEEDED(rc) ? "PASS" : "FAIL", rc, st.protocol_version, (unsigned long)mi.addr,
	        (unsigned long)(mi.addr + mi.size), envIsSyscallHinted(0x73), envIsSyscallHinted(0x77),
	        envIsSyscallHinted(0x4B), ownHandle);
}

// ---------------------------------------------------------------- T1
static void t1(void) {
	logLine("T1.start");
	Result rc = jitCreate(&g_jit, 0x10000);
	if (R_FAILED(rc)) {
		logLine("T1.jit: FAIL rc=0x%x jitCreate failed", rc);
		return;
	}
	void* rw = jitGetRwAddr(&g_jit);
	void* rx = jitGetRxAddr(&g_jit);
	KaihenJitRange r = {0, 8};
	put32(rw, 0, A64_MOV_W0(42));
	put32(rw, 4, A64_RET);
	rc = kaihenJitPublishRanges(&g_jit, &r, 1);
	int first = -1, stale = -1, after = -1;
	if (R_SUCCEEDED(rc)) {
		first = ((fn_t)rx)();
		put32(rw, 0, A64_MOV_W0(43));
		stale = ((fn_t)rx)();  // not published: expect 42
		rc = kaihenJitPublishRanges(&g_jit, &r, 1);
		if (R_SUCCEEDED(rc)) after = ((fn_t)rx)();
	}
	g_t1ok = R_SUCCEEDED(rc) && first == 42 && stale == 42 && after == 43;
	logLine("T1.jit: %s rc=0x%x rx=%p rw=%p first=%d stale=%d after=%d", g_t1ok ? "PASS" : "FAIL", rc, rx, rw, first,
	        stale, after);
}

// ---------------------------------------------------------------- T2
static void t2(void) {
	logLine("T2.start");
	u32* src = aligned_alloc(0x1000, 0x3000);
	if (!src) {
		logLine("T2.image: FAIL rc=0x0 aligned_alloc failed");
		return;
	}
	memset(src, 0, 0x3000);
	src[0] = 0x10010000;  // adr x0, #0x2000  (page 2)
	src[1] = 0xB9400000;  // ldr w0, [x0]
	src[2] = A64_RET;
	src[0x1000 / 4] = 0x1234;  // page 1: rodata constant
	src[0x2000 / 4] = 0x1111;  // page 2: data
	armDCacheFlush(src, 0x3000);
	KaihenJitImageRange ranges[3] = {{0x0, 0x1000, Perm_Rx, 0}, {0x1000, 0x1000, Perm_R, 0}, {0x2000, 0x1000, Perm_Rw, 0}};
	// virtmemFindCodeMemory returns NULL unless this thread holds the virtmem lock.
	virtmemLock();
	void* dst = virtmemFindCodeMemory(0x3000, 0);
	Result rc = dst ? kaihenMapJitImage(dst, src, 0x3000, ranges, 3) : MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
	virtmemUnlock();
	int v1 = -1, v2 = -1, ro = 0, permOk = 0;
	char perms[16] = "", types[24] = "";
	Result urc = 0;
	if (R_SUCCEEDED(rc)) {
		armICacheInvalidate(dst, 0x1000);
		v1 = ((fn_t)dst)();
		ro = *(volatile u32*)((char*)dst + 0x1000) == 0x1234;
		*(volatile u32*)((char*)dst + 0x2000) = 0x2222;
		v2 = ((fn_t)dst)();
		u32 pv[3];
		unsigned ty[3];
		for (int i = 0; i < 3; i++) {
			MemoryInfo mi;
			u32 pi;
			svcQueryMemory(&mi, &pi, (u64)(uintptr_t)dst + 0x1000 * i);
			pv[i] = mi.perm;
			ty[i] = mi.type & 0xFF;
		}
		permOk = pv[0] == Perm_Rx && pv[1] == Perm_R && pv[2] == Perm_Rw;
		snprintf(perms, sizeof(perms), "%s/", permStr(pv[0]));
		snprintf(perms + strlen(perms), sizeof(perms) - strlen(perms), "%s/%s", permStr(pv[1]), permStr(pv[2]));
		snprintf(types, sizeof(types), "%x/%x/%x", ty[0], ty[1], ty[2]);
		urc = kaihenUnmapJitImage(dst, src, 0x3000);
	}
	int srcBack = 0;
	if (R_SUCCEEDED(rc) && R_SUCCEEDED(urc)) {
		src[0x2000 / 4] = 0x3333;  // heap is ours again: write and read back
		srcBack = src[0x2000 / 4] == 0x3333;
	}
	int ok = R_SUCCEEDED(rc) && R_SUCCEEDED(urc) && v1 == 0x1111 && v2 == 0x2222 && ro && permOk && srcBack;
	logLine("T2.image: %s rc=0x%x dst=%p call=0x%x afterWrite=0x%x perms=%s types=%s unmap=0x%x srcBack=%d rodata=%d",
	        ok ? "PASS" : "FAIL", R_FAILED(rc) ? rc : urc, dst, v1, v2, perms, types, urc, srcBack, ro);
	if (R_FAILED(urc) || R_FAILED(rc)) return;  // on failure the image may still be mapped: keep src (leak is fine)
	free(src);
}

// ---------------------------------------------------------------- T3
static void t3(void) {
	logLine("T3.start");
	volatile fn_t v = jit_victim;
	int before = v();
	u32 pay[4] = {A64_MOV_W0(1), A64_RET, A64_MOV_W0(2), A64_RET};
	KaihenCodeWrite w = {(u64)(uintptr_t)jit_victim, 8, KaihenCodeWriteFlag_CheckExpected};
	u32 n = 0;
	Result rc = kaihenWriteCode(&g_ro, &w, 1, pay, sizeof(pay), &n);
	int after = v();
	// Wrong expected bytes: RO must refuse and write nothing.
	u32 bad[4] = {A64_MOV_W0(7), A64_RET, A64_MOV_W0(9), A64_RET};
	u32 n2 = 0;
	Result mm = kaihenWriteCode(&g_ro, &w, 1, bad, sizeof(bad), &n2);
	int after2 = v();
	g_t3ok = R_SUCCEEDED(rc) && before == 1 && after == 2 && n == 1 && mm == KAIHEN_RESULT_CODE_MISMATCH && after2 == 2;
	logLine("T3.writecode: %s rc=0x%x before=%d after=%d written=%u mismatch=0x%x afterMismatch=%d",
	        g_t3ok ? "PASS" : "FAIL", rc, before, after, n, mm, after2);
}

// ---------------------------------------------------------------- T4
static void t4(void) {
	logLine("T4.start");
	long long dMiB = 0;
	volatile fn_t vf = jit_victim;
	int inB = 0, inADRP = 0, called = -1, expect = vf();
	Result rc = 0;
	if (g_t1ok) {
		char* rx = jitGetRxAddr(&g_jit);
		char* rw = jitGetRwAddr(&g_jit);
		long long d = (long long)((intptr_t)rx - (intptr_t)jit_victim);
		dMiB = d / (1024 * 1024);
		long long ad = d < 0 ? -d : d;
		inB = ad < (128LL << 20);
		inADRP = ad < (4LL << 30);
		u64 pc = (u64)(uintptr_t)rx + 16, tgt = (u64)(uintptr_t)jit_victim;
		u32 code[4] = {A64_NOP, A64_NOP, A64_NOP, A64_NOP};
		if (inB) {
			code[0] = 0x14000000u | (u32)(((long long)(tgt - pc) >> 2) & 0x3FFFFFF);
		} else if (inADRP) {
			long long pg = (long long)(tgt >> 12) - (long long)(pc >> 12);
			code[0] = 0x90000010u | (u32)((pg & 3) << 29) | (u32)(((pg >> 2) & 0x7FFFF) << 5);  // adrp x16
			code[1] = 0x91000210u | (u32)((tgt & 0xFFF) << 10);                                  // add x16,x16,#lo12
			code[2] = 0xD61F0200u;                                                               // br x16
		} else {
			code[0] = 0x58000050u;  // ldr x16, #8
			code[1] = 0xD61F0200u;  // br x16
			memcpy(&code[2], &tgt, 8);
		}
		memcpy(rw + 16, code, 16);
		KaihenJitRange r = {16, 16};
		rc = kaihenJitPublishRanges(&g_jit, &r, 1);
		if (R_SUCCEEDED(rc)) called = ((fn_t)(rx + 16))();
	} else {
		logLine("T4.note: JIT call skipped, T1 failed");
	}
	// Distance of 8 more arenas.
	Jit js[8];
	int made = 0;
	long long mn = 0, mx = 0;
	for (int i = 0; i < 8; i++) {
		if (R_FAILED(jitCreate(&js[i], 0x10000))) break;
		long long m = ((long long)((intptr_t)jitGetRxAddr(&js[i]) - (intptr_t)jit_victim)) / (1024 * 1024);
		if (!made || m < mn) mn = m;
		if (!made || m > mx) mx = m;
		made++;
	}
	for (int i = 0; i < made; i++) jitClose(&js[i]);
	// Near map: first unmapped region after our own image (find_code_space_near).
	Result nearMap = MAKERESULT(Module_Libnx, LibnxError_NotFound), nearWc = nearMap, nearPub = nearMap;
	u64 nearDst = 0;
	MemoryInfo mi;
	u32 pi;
	u64 a = (u64)(uintptr_t)jit_victim;
	svcQueryMemory(&mi, &pi, a);
	a = mi.addr + mi.size;
	for (int i = 0; i < 256 && a; i++) {
		if (R_FAILED(svcQueryMemory(&mi, &pi, a))) break;
		if (mi.type == MemType_Unmapped && mi.size >= 0x20000) {
			nearDst = mi.addr + 0x10000;
			break;
		}
		a = mi.addr + mi.size;
	}
	if (nearDst) {
		u32* src = aligned_alloc(0x1000, 0x3000);
		u32* stage = aligned_alloc(0x1000, 0x3000);
		if (src && stage) {
			memset(src, 0, 0x3000);
			memset(stage, 0, 0x3000);
			src[0] = A64_MOV_W0(5);
			src[1] = A64_RET;
			armDCacheFlush(src, 0x3000);
			KaihenJitImageRange rg[1] = {{0x0, 0x1000, Perm_Rx, 0}};
			nearMap = kaihenMapJitImage((void*)nearDst, src, 0x3000, rg, 1);
			if (R_SUCCEEDED(nearMap)) {
				// Is it our own code to RO? Try WriteCode; and publish through a hand-made Jit.
				KaihenCodeWrite w = {nearDst, 8, 0};
				u32 pay[2] = {A64_MOV_W0(6), A64_RET};
				nearWc = kaihenWriteCode(&g_ro, &w, 1, pay, sizeof(pay), NULL);
				Jit fj = {0};
				fj.type = JitType_CodeMemory;
				fj.size = 0x3000;
				fj.src_addr = stage;
				fj.rw_addr = stage;
				fj.rx_addr = (void*)nearDst;
				stage[0] = A64_MOV_W0(7);
				stage[1] = A64_RET;
				KaihenJitRange r = {0, 8};
				nearPub = kaihenJitPublishRanges(&fj, &r, 1);
				Result u = kaihenUnmapJitImage((void*)nearDst, src, 0x3000);
				if (R_FAILED(u)) logLine("T4.note: near unmap rc=0x%x", u);
			}
		}
	}
	int ok = g_t1ok && R_SUCCEEDED(rc) && called == expect;
	logLine("T4.reach: %s rc=0x%x d=%lld inB=%d inADRP=%d called=%d expect=%d jitMin=%lld jitMax=%lld nearMap=0x%x "
	        "nearDst=0x%lx nearWriteCode=0x%x nearPublish=0x%x",
	        ok ? "PASS" : "FAIL", rc, dMiB, inB, inADRP, called, expect, mn, mx, nearMap, (unsigned long)nearDst, nearWc,
	        nearPub);
}

// ---------------------------------------------------------------- T5
static struct {
	volatile int stop, expected, inval;
	volatile u64 total, stale;
	fn_t fn;
	void* rx;
} g_b;

static void bThread(void* arg) {
	(void)arg;
	while (!g_b.stop) {
		int e = g_b.expected;
		if (g_b.inval) armICacheInvalidate(g_b.rx, 8);
		int r = g_b.fn();
		int e2 = g_b.expected;
		g_b.total++;
		if (e >= 0 && e == e2 && r != e) g_b.stale++;
	}
}

// 50 patches, 100 ms apart, with thread B running fn on another core. victim: patch through WriteCode.
static Result t5phase(int inval, int viaWriteCode, u64* stale, u64* total) {
	Result rc = 0;
	g_b.stop = 0;
	g_b.stale = g_b.total = 0;
	g_b.inval = inval;
	g_b.expected = -1;
	g_b.fn = viaWriteCode ? jit_victim : (fn_t)jitGetRxAddr(&g_jit);
	g_b.rx = g_b.fn;
	Thread th;
	int core = (int)((svcGetCurrentProcessorNumber() + 1) % 3);
	rc = threadCreate(&th, bThread, NULL, NULL, 0x10000, 0x2C, core);
	if (R_SUCCEEDED(rc)) rc = threadStart(&th);
	if (R_FAILED(rc)) return rc;
	for (int i = 0; i < 50; i++) {
		int val = 42 + i % 3;
		g_b.expected = -1;
		u32 code[2] = {A64_MOV_W0(val), A64_RET};
		Result r;
		if (viaWriteCode) {
			KaihenCodeWrite w = {(u64)(uintptr_t)jit_victim, 8, 0};
			r = kaihenWriteCode(&g_ro, &w, 1, code, sizeof(code), NULL);
		} else {
			memcpy(jitGetRwAddr(&g_jit), code, 8);
			KaihenJitRange rg = {0, 8};
			r = kaihenJitPublishRanges(&g_jit, &rg, 1);
		}
		if (R_FAILED(r)) {
			rc = r;
			break;
		}
		g_b.expected = val;
		svcSleepThread(100000000ULL);
	}
	g_b.stop = 1;
	threadWaitForExit(&th);
	threadClose(&th);
	*stale = g_b.stale;
	*total = g_b.total;
	return rc;
}

static void t5(void) {
	logLine("T5.start");
	u64 s1 = 0, t1v = 0, s2 = 0, t2v = 0, s3 = 0, t3v = 0;
	Result r1 = 0, r2 = 0, r3 = 0;
	if (g_t1ok) {
		logLine("T5.start jitNoInval");
		r1 = t5phase(0, 0, &s1, &t1v);
		logLine("T5.start jitInval");
		r2 = t5phase(1, 0, &s2, &t2v);
	} else {
		logLine("T5.note: jit phases skipped, T1 failed");
	}
	if (g_t3ok) {
		logLine("T5.start writeCode");
		r3 = t5phase(0, 1, &s3, &t3v);
	} else {
		logLine("T5.note: writeCode phase skipped, T3 failed");
	}
	int ran = g_t1ok || g_t3ok;
	Result rc = r1 ? r1 : r2 ? r2 : r3;
	logLine("T5.icache: %s rc=0x%x jitNoInval stale=%llu/%llu jitInval stale=%llu/%llu writeCode stale=%llu/%llu",
	        ran && R_SUCCEEDED(rc) ? "PASS" : "FAIL", rc, (unsigned long long)s1, (unsigned long long)t1v,
	        (unsigned long long)s2, (unsigned long long)t2v, (unsigned long long)s3, (unsigned long long)t3v);
}

// T6 removed: reading cntvct_el0 (kaiHEN 20261201.1) and writing tpidr_el0 (20261128.1)
// each crashed the process. Mod code must not touch either register.

// ---------------------------------------------------------------- main
int main(void) {
	consoleInit(NULL);
	padConfigureInput(1, HidNpadStyleSet_NpadStandard);
	PadState pad;
	padInitializeDefault(&pad);

	FILE* f = fopen(LOG_PATH, "wb");  // start a fresh log
	if (f) {
		fprintf(f, "jit-spike log\n");
		fflush(f);
		fsync(fileno(f));
		fclose(f);
	} else {
		printf("cannot open %s\n", LOG_PATH);
	}

	// Which spike build and which kaiHEN release run: the owner checks these first.
	char kaihen[32] = "unknown";
	FILE* sj = fopen("sdmc:/kaihen/system.json", "r");
	if (sj) {
		char buf[256];
		size_t n = fread(buf, 1, sizeof(buf) - 1, sj);
		buf[n] = 0;
		fclose(sj);
		char* v = strstr(buf, "\"version\"");
		if (v && (v = strchr(v + 9, '"')))
			sscanf(v + 1, "%31[^\"]", kaihen);
	}
	logLine("jit-spike v%s (built %s %s), kaiHEN %s", SPIKE_VERSION, __DATE__, __TIME__, kaihen);

	t0();
	t1();
	t2();
	t3();
	t4();
	t5();

	logLine("Cleanup");
	// The near image is unmapped inside T4 and the T2 image inside T2; only the JIT arena is left.
	if (g_t1ok || g_jit.size) jitClose(&g_jit);
	logLine("Done. Press + to exit.");
	while (appletMainLoop()) {
		padUpdate(&pad);
		if (padGetButtonsDown(&pad) & HidNpadButton_Plus) break;
		consoleUpdate(NULL);
	}
	consoleExit(NULL);
	return 0;
}
