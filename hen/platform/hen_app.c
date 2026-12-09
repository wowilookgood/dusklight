// Start-up and shutdown around main for an app on Switch 2 (libnx calls
// userAppInit before static constructors and main, userAppExit after main
// returns): make SD card files behave as POSIX says (hen_fs.c), mount romfs
// (SDL's base path, romfs:/), start sockets, and, when
// the app was sent with nxlink, send stdout and stderr to the nxlink host,
// line-buffered so the last line before a crash still gets there (crashes
// leave no other trace on kaiHEN). Linked into Dusklight only; the test
// programs set this up themselves.
//
// Program options handled here, in every build (taken out of argv, the game's
// own parser does not know them):
//   --hen-log-file PATH       the log also goes to PATH on the SD card
//   --hen-output-height N     docked output height (default 2160), e.g. 1080
// Started without arguments (from hbmenu), the words in
// /switch/Dusklight/hen-args.txt are the arguments. Development builds
// (HEN_DEV) add the test options of hen_dev.c.
#include <switch.h>

#include <netinet/in.h>

#include <sys/iosupport.h>
#include <sys/socket.h>

#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

extern int __system_argc;
extern char** __system_argv;

#include "hen_app.h"

int hen_fs_posix_sdmc(void);

// Takes `flag` (and the value after it, if it has one) out of argv. Returns the value, "1" for
// a flag without one, or NULL when the flag was not given (or its value is missing).
const char* hen_app_take_option(const char* flag, int hasValue) {
	for (int i = 1; i + hasValue < __system_argc; ++i) {
		if (strcmp(__system_argv[i], flag) != 0) {
			continue;
		}
		const char* value = hasValue ? __system_argv[i + 1] : "1";
		const int n = 1 + hasValue;
		for (int j = i; j < __system_argc - n; ++j) {
			__system_argv[j] = __system_argv[j + n];
		}
		__system_argc -= n;
		__system_argv[__system_argc] = NULL;
		return value;
	}
	return NULL;
}

// Dusklight's data folder (SDL's pref path for "Dusklight").
#define HEN_DATA_DIR "/switch/Dusklight/"

// Started without arguments (from hbmenu: undocked there is no network to send any with): the
// options are the words in HEN_DATA_DIR "hen-args.txt", when that file is there. Arguments
// that were sent always win.
static int args_from_file(void) {
	static char text[1024];
	static char* argv[34];
	if (__system_argc > 1) {
		return 0;
	}
	const int fd = open(HEN_DATA_DIR "hen-args.txt", O_RDONLY);
	if (fd < 0) {
		return 0;
	}
	const ssize_t n = read(fd, text, sizeof(text) - 1);
	close(fd);
	text[n > 0 ? n : 0] = 0;
	int argc = 0;
	argv[argc++] = __system_argc > 0 ? __system_argv[0] : (char*) "dusklight.nro";
	for (char* word = strtok(text, " \t\r\n"); word != NULL && argc < 33; word = strtok(NULL, " \t\r\n")) {
		argv[argc++] = word;
	}
	argv[argc] = NULL;
	__system_argv = argv;
	__system_argc = argc;
	return argc - 1;
}

// --hen-log-file PATH: what the app writes to stdout and stderr also goes to this file on the
// SD card (added at its end), for runs without a network: the LAN port is in the dock. The text
// collects in memory and a thread writes it out once a second (write + fsync), so no frame
// waits for the card and a kill or a sleep loses a second at most. With the file on, the
// nxlink host still gets every line, but without waiting for it (a line is left out when the
// connection is gone or full: the game must not stop for the log after undocking).
static int s_nxlinkSock = -1;
static int s_logFd = -1;
static char s_logText[2][256 * 1024];  // one fills while the other is written
static int s_logFilling;
static size_t s_logLen, s_logDropped;
static Mutex s_logLock;
static pthread_t s_logThread;
static volatile int s_logStop;

static void log_file_add(const char* text, size_t len) {
	if (s_logFd < 0) {
		return;
	}
	mutexLock(&s_logLock);
	if (len <= sizeof(s_logText[0]) - s_logLen) {
		memcpy(s_logText[s_logFilling] + s_logLen, text, len);
		s_logLen += len;
	} else {
		s_logDropped += len;
	}
	mutexUnlock(&s_logLock);
}

// (By the log thread, or at exit once that thread has ended.)
static void log_file_flush(void) {
	if (s_logFd < 0) {
		return;
	}
	mutexLock(&s_logLock);
	const char* text = s_logText[s_logFilling];
	const size_t len = s_logLen, dropped = s_logDropped;
	s_logFilling ^= 1;
	s_logLen = s_logDropped = 0;
	mutexUnlock(&s_logLock);
	if (len == 0 && dropped == 0) {
		return;
	}
	write(s_logFd, text, len);
	if (dropped != 0) {
		char note[64];
		write(s_logFd, note, snprintf(note, sizeof(note), "hen: log file: %lu bytes left out\n", (unsigned long) dropped));
	}
	fsync(s_logFd);
}

static void* log_file_thread(void* arg) {
	(void) arg;
	while (!s_logStop) {
		for (int i = 0; i < 4 && !s_logStop; i++) {
			svcSleepThread(250000000);
		}
		log_file_flush();
	}
	return NULL;
}

// stdout and stderr while the file is on: a device that passes the text to both.
static int log_dev_open(struct _reent* r, void* fileStruct, const char* path, int flags, int mode) {
	(void) r, (void) fileStruct, (void) path, (void) flags, (void) mode;
	return 0;
}
static int log_dev_close(struct _reent* r, void* fd) {
	(void) r, (void) fd;
	return 0;
}
static ssize_t log_dev_write(struct _reent* r, void* fd, const char* ptr, size_t len) {
	(void) r, (void) fd;
	if (s_nxlinkSock >= 0) {
		send(s_nxlinkSock, ptr, len, MSG_DONTWAIT);
	}
	log_file_add(ptr, len);
	return (ssize_t) len;
}
static const devoptab_t s_logDev = {
	.name = "henlog", .open_r = log_dev_open, .close_r = log_dev_close, .write_r = log_dev_write};

// Called once stdout goes where it would without the file.
static const char* log_file_if_asked(void) {
	const char* path = hen_app_take_option("--hen-log-file", 1);
	if (path == NULL) {
		return NULL;
	}
	const int file = open(path, O_WRONLY | O_CREAT | O_APPEND, 0666);
	const int dev = file >= 0 && AddDevice(&s_logDev) >= 0 ? open("henlog:", O_WRONLY) : -1;
	if (dev < 0) {
		if (file >= 0) {
			close(file);
		}
		printf("hen: --hen-log-file %s: FAILED to open (file %d, device %d)\n", path, file, dev);
		return NULL;
	}
	fflush(stdout);
	s_logFd = file;
	dup2(dev, STDOUT_FILENO);
	dup2(dev, STDERR_FILENO);
	close(dev);
	setvbuf(stdout, NULL, _IOLBF, 0);
	pthread_create(&s_logThread, NULL, log_file_thread, NULL);
	return path;
}

// At exit, before the threads still alive are counted: the log thread ends; what is written
// after that goes to the card with the flushes in last_cleanup and userAppExit.
static void log_file_stop_thread(void) {
	if (s_logFd >= 0 && !s_logStop) {
		s_logStop = 1;
		pthread_join(s_logThread, NULL);
	}
}

// Exit diagnostics. newlib closes stdout during exit, before userAppExit, so
// the later markers go straight to the nxlink socket (and to --hen-log-file).
void hen_app_trace(const char* msg) {
	if (s_nxlinkSock >= 0) {
		send(s_nxlinkSock, msg, strlen(msg), 0);
	}
	log_file_add(msg, strlen(msg));
}

static void atexit_marker(void) { hen_app_trace("hen: exit: atexit handlers done\n"); }

// Threads still alive at exit (hen_thread.c tracks pthreads by start routine):
// the HEN loader runs the next app in this process, so they keep running this
// app's code. Addresses are module offsets (aarch64-none-elf-addr2line -fCe,
// nm -C): the start routine, and the first word of its argument, which for a
// std::thread is the vtable of the callable's state (naming its type).
int hen_thread_live(void* (**funcs)(void*), void** args, int max);

u64 hen_app_module_base(void) {
	MemoryInfo info;
	u32 page;
	return R_SUCCEEDED(svcQueryMemory(&info, &page, (u64) (uintptr_t) &hen_app_module_base)) ? info.addr : 0;
}

static void report_threads(const char* when) {
	void* (*funcs[32])(void*);
	void* args[32];
	const int n = hen_thread_live(funcs, args, 32);
	const u64 base = hen_app_module_base();
	char line[1024];
	int len = snprintf(line, sizeof(line), "hen: threads %s: %d still running (base 0x%lx), routine/arg[0]:", when, n,
	                   base);
	for (int i = 0; i < n && i < 32 && len < (int) sizeof(line) - 48; i++) {
		const u64 vtable = args[i] ? *(const u64*) args[i] : 0;
		len += snprintf(line + len, sizeof(line) - len, " 0x%lx/0x%lx", (u64) (uintptr_t) funcs[i] - base,
		                vtable ? vtable - base : 0);
	}
	snprintf(line + len, sizeof(line) - len, "\n");
	hen_app_trace(line);
}

// The app's main, wrapped (-Wl,--wrap=main): report the display's state when
// it returns (a Vulkan swapchain still attached to the default NWindow would
// keep the next app, hbmenu, from showing anything).
int __real_main(int argc, char** argv);
void hen_vulkan_open_counts(int* instances, int* devices);
void hen_vulkan_destroy_leftovers(void);

int __wrap_main(int argc, char** argv) {
	const int rc = __real_main(argc, argv);
	NWindow* win = nwindowGetDefault();
	int instances = 0, devices = 0;
	hen_vulkan_open_counts(&instances, &devices);
	printf("hen: main returned %d; default window connected %d, slots configured 0x%lx, requested 0x%lx, %ux%u; "
	       "Vulkan instances open %d, devices open %d\n",
	       rc, win->is_connected, win->slots_configured, win->slots_requested, win->width, win->height, instances,
	       devices);
	// Destroy Vulkan objects the app left open now, before the atexit handlers:
	// Mesa's (in OunceVK) stops the driver's threads, and an instance still
	// open then leaves the GPU unusable for the next app in this process
	// (measured: destroyed here, the next app gets the GPU; destroyed later, or
	// left to OunceVK's exit, it doesn't).
	if (instances != 0 || devices != 0) {
		hen_vulkan_destroy_leftovers();
	}
#if HEN_DEV
	hen_dev_main_returned();
#endif
	return rc;
}

// Last cleanup at exit. libounce's exit doesn't run .fini_array (stock libnx
// does), so C++ static destructors never run, and the HEN loader then runs the
// next app (hbmenu) in this process: a thread still running keeps executing
// this app's code in memory now holding hbmenu's (aurora's DVD worker did,
// and hbmenu came up black), and a Vulkan instance still open keeps the GPU
// from the next app. Running all static destructors here threw or crashed,
// so the app stops its threads itself (m_Do_main.cpp closes the disc); this
// waits for threads still alive and reports them. Registered first in
// userAppInit, so it runs after every other atexit handler.

// The stacks of threads nobody joined are left to the loader, which releases them itself
// (kaiHEN 0.0.4 and later). Development builds can release them here instead, as older
// loaders needed (--hen-release-stacks, hen_dev.c).
static void release_thread_stacks(void) {
#if HEN_DEV
	if (hen_dev_release_stacks()) {
		return;
	}
#endif
	hen_app_trace("hen: exit: thread stacks left to the loader\n");
}

// hen_mod_release.c: absent in builds without code mods.
__attribute__((weak)) void hen_release_mod_code(void);

int hen_cond_end_waiting(void);    // hen_cond.c
void hen_file_defer_finish(void);  // hen_file_defer.c

static void last_cleanup(void) {
	// (Vulkan objects left open are destroyed when main returns: __wrap_main.)
	log_file_stop_thread();
	hen_file_defer_finish();  // (what the driver's cache still had queued is on the card now)
	// Threads still alive get a second to end by themselves; then those waiting on a condition
	// variable are woken and end inside the wait (hen_cond.c says why they must not stay).
	void* (*funcs[32])(void*);
	void* args[32];
	int running = 0;
	for (int waited = 0; waited < 1000 && (running = hen_thread_live(funcs, args, 32)) != 0; waited += 10) {
		svcSleepThread(10000000);
	}
	if (running != 0) {
		const int woken = hen_cond_end_waiting();
		for (int waited = 0; waited < 500 && hen_thread_live(funcs, args, 32) != 0; waited += 10) {
			svcSleepThread(10000000);
		}
		svcSleepThread(20000000);  // (a thread that has just left the list is on its last instructions)
		char line[160];
		snprintf(line, sizeof(line),
		         "hen: exit: %d thread(s) were still running; %d condition variable(s) signalled, %d thread(s) left\n",
		         running, woken, hen_thread_live(funcs, args, 32));
		hen_app_trace(line);
	}
	report_threads("at exit");
	// Mod code: unmapped only when every thread has stopped, so nothing runs in a mod image or a hook trampoline.
	// hen_release_mod_code also refuses while a hook is still installed (game .text would branch into an arena).
	if (hen_release_mod_code != NULL) {
		const int alive = hen_thread_live(funcs, args, 32);
		if (alive != 0) {
			char line[96];
			snprintf(line, sizeof(line), "hen: exit: mod code left mapped: %d thread(s) alive\n", alive);
			hen_app_trace(line);
		} else {
			hen_release_mod_code();
		}
	}
	release_thread_stacks();
	log_file_flush();
}

void userAppInit(void) {
	const int fs = hen_fs_posix_sdmc();  // POSIX read/write/ftruncate on the SD card (hen_fs.c)
	const int fileArgs = args_from_file();
#if HEN_DEV
	hen_dev_options();
#endif
	// aurora's pipeline compile threads: 5 measured a little ahead of 4 on the console.
	setenv("AURORA_PIPELINE_WORKERS", "5", 0);
	atexit(last_cleanup);  // first registered, so it runs last
	atexit(atexit_marker);
	const char* outputHeight = hen_app_take_option("--hen-output-height", 1);
	if (outputHeight != NULL) {
		setenv("AURORA_OPT_OUTPUT_HEIGHT", outputHeight, 1);  // read by aurora (lib/hen_opts.hpp)
	}
	const Result romfs = romfsInit();
	const Result sockets = socketInitializeDefault();
	if (R_SUCCEEDED(sockets) && __nxlink_host.s_addr != 0) {
		s_nxlinkSock = nxlinkStdio();
		setvbuf(stdout, NULL, _IOLBF, 0);
	}
	const char* logFile = log_file_if_asked();
	printf("hen: starting%s%s; romfs 0x%x, sockets 0x%x, sdmc POSIX fixes %s\n", __system_argc > 0 ? " " : "",
	       __system_argc > 0 ? __system_argv[0] : "", romfs, sockets, fs == 0 ? "on" : "FAILED");
	if (fileArgs > 0) {
		printf("hen: %d argument(s) from " HEN_DATA_DIR "hen-args.txt\n", fileArgs);
	}
	if (logFile != NULL) {
		printf("hen: --hen-log-file %s\n", logFile);
	}
	if (outputHeight != NULL) {
		printf("hen: --hen-output-height %s\n", outputHeight);
	}
#if HEN_DEV
	hen_dev_report();
#endif
}

void userAppExit(void) {
	hen_app_trace("hen: exit: userAppExit\n");
	log_file_flush();
	if (s_logFd >= 0) {
		close(s_logFd);  // (the next program runs in this process: it must find the file closed)
		s_logFd = -1;
	}
	socketExit();
	romfsExit();
}
