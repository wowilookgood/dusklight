# Port plan: native ELF mod loader, Switch 1 fork to Switch 2 (kaiHEN)

Status: research only, no code changed. Date: 2026-12-04.

| Item | Value |
|---|---|
| Target | `D:\git\dev\dusklight-switch2`, branch `fix/ouncevk-icd-wrap`, upstream `77705f8bb` (v2.0.3) + Switch 2 port |
| Reference (read-only) | `D:\git\dev\dusklight-nx2`, commit `e3a88db` (Alek's Ultimate NX Edition v1.1.6), same base |
| kaiHEN headers | WSL `/opt/devkitpro/portlibs/switch2/include/kaihen.h`, `/opt/devkitpro/portlibs/switch2/include/kaihen/protocol.h` |
| libounce JIT header | WSL `/opt/devkitpro/libounce/include/switch/kernel/jit.h` |
| Built target ELF used for checks | WSL `/home/xhr/dusk-s2/build/dusklight.elf` (code mods OFF, RelWithDebInfo, BuildID present) |
| Mod packages | `D:\Games\Dusklight-v1.3.1-win32-x86_64\data\mods\*.dusk` (each has `lib/linux-aarch64/mod.so`) |

Words used below: **verified** = read in a header or measured on the ELF. **spike** = must be measured on the console (section 4).

```mermaid
flowchart LR
  A[.dusk on SD] --> B[elf_loader: stage + relocate in heap]
  B --> C[kaihenMapJitImage: R / RW / RX]
  C --> D[imports: game .dynsym + shims]
  D --> E[mod_initialize]
  E --> F[hook service: funchook]
  F --> G[trampoline: JIT arena + kaihenJitPublishRanges]
  F --> H[entry patch: kaihenWriteCode on game .text]
```

## 1. Kernel and memory-permission touch points, and the kaiHEN replacement

All paths in column 1 are under `D:\git\dev\dusklight-nx2\`.

### 1.1 Mod image (the loaded `mod.so`)

| Reference file:line | What it does | kaiHEN replacement |
|---|---|---|
| `src/dusk/switch_elf_memory.cpp:63,66` | Gate: `envIsSyscallHinted(0x77)`, `(0x73)` | Gate: `kaihenGetRoSession` succeeds and `henGetStatus(...).protocol_version >= 14` |
| `src/dusk/switch_elf_memory.cpp:70` | Needs a real own-process handle | Not needed. kaiHEN commands send the PID (`.in_send_pid = true`) |
| `src/dusk/switch_elf_memory.cpp:86` | `std::aligned_alloc` staging heap, page aligned | Keep. `kaihenMapJitImage` wants "page-aligned heap pages" as `source` |
| `src/dusk/switch_elf_memory.cpp:91-94` | `virtmemLock` + `virtmemFindCodeMemory(size, 0x1000)` + `virtmemAddReservation` | Keep. The header says `destination` comes from `virtmemFindCodeMemory` |
| `src/dusk/switch_elf_memory.cpp:110` | `armDCacheFlush(heap, size)` | Keep ("Clean the source's data cache before") |
| `src/dusk/switch_elf_memory.cpp:115` | `svcMapProcessCodeMemory(self, code, heap, size)` | `kaihenMapJitImage` (one call maps and sets permissions) |
| `src/dusk/switch_elf_memory.cpp:123` | `svcSetProcessMemoryPermission` per range | Same call: pass the ranges as `KaihenJitImageRange[]` |
| `src/dusk/switch_elf_memory.cpp:131` | `armICacheInvalidate` on RX ranges | Keep ("invalidate the code's instruction cache after"). Calling thread only: see 1.4 |
| `src/dusk/switch_elf_memory.cpp:147` | `svcUnmapProcessCodeMemory` at exit (`aleks2_release_mod_images`) | `kaihenUnmapJitImage`. Required: the HEN loader reuses the process for the next app (see `hen/platform/hen_thread.c` comments) |

Signatures (verified, `kaihen.h`):

```c
Result kaihenGetRoSession(Service* out);                       // borrowed handle, do not close
Result kaihenMapJitImage(void* destination, void* source, size_t size,
                         const KaihenJitImageRange* ranges, size_t count);   // RO command 65017
Result kaihenUnmapJitImage(void* destination, void* source, size_t size);    // RO command 65011
typedef struct { u64 offset; u64 size; u32 permission; u32 reserved; } KaihenJitImageRange; // Perm_R, Perm_Rw or Perm_Rx
```

Rules to respect (verified): ranges are page-aligned, ascending, not overlapping. Pages that no range covers are R. The source pages are not accessible until unmap. Only R, RW and RX exist: the loader's `Protection` list (`src/dusk/mods/loader/elf_loader.hpp:288`) must be sorted and must hold no RWX entry (the reference never makes one).

Result: `switch_elf_memory.cpp` becomes a new `hen/platform` file of about 100 lines. It is the smallest part of the port.

### 1.2 Hook trampolines (funchook pages)

| Reference file:line | What it does | kaiHEN replacement |
|---|---|---|
| `platforms/switch/source/funchook_os_switch.c:52` | Gate: `envIsSyscallHinted(0x4B)`, `(0x4C)` | Protocol 14 gate as in 1.1 |
| `funchook_os_switch.c:137` | `svcCreateCodeMemory` (one object per 256 KiB arena) | `jitCreate(&jit, 64 * 0x1000)` |
| `funchook_os_switch.c:151,157` | `svcControlCodeMemory` MapOwner / UnmapOwner (RW view, a live alias) | `jitGetRwAddr(&jit)`. It is a **staging buffer**, not an alias |
| `funchook_os_switch.c:163,169` | `svcControlCodeMemory` MapSlave / UnmapSlave (RX view) | `jitGetRxAddr(&jit)`, mapped for the life of the Jit |
| `funchook_os_switch.c:183-229` (`find_code_space_near`), `:233-236` | `svcQueryMemory` walk: picks an RX address within ±4 GiB of the hooked function | **No direct replacement.** `jitCreate` picks the address. See 1.5 |
| `funchook_os_switch.c:245-248` | `virtmemFindAslr` for the RW view | Not needed |
| `funchook_os_switch.c:266,272` | `armDCacheFlush` / `armICacheInvalidate` | Publish does both for the calling thread |
| `platforms/switch/source/code_arena.c:297` (`code_arena_commit`), `:321` (`code_arena_begin_write`), `:99,114` (map / unmap writable) | Slot allocator. Reaches the kernel only through `code_arena_ops` | Keep the allocator. `commit` must call `kaihenJitPublishRanges` with the slot's `{offset, CODE_ARENA_SLOT}`. `begin_write` returns `rw + offset` (no mapping step) |

Signatures (verified):

```c
Result jitCreate(Jit* j, size_t size);                     // libounce jit.h
void*  jitGetRwAddr(Jit* j);  void* jitGetRxAddr(Jit* j);
Result jitTransitionToExecutable(Jit* j);                  // publishes the WHOLE staging buffer
Result jitClose(Jit* j);
Result kaihenJitPublishRanges(Jit* code, const KaihenJitRange* ranges, size_t count);   // RO command 65015
typedef struct { u64 offset; u64 size; } KaihenJitRange;
```

Consequences of "staging, not alias":
- Code that reads a trampoline back must read the RX address or the staging copy, and the two differ until publish. Check every `code_arena_rw_of` / `code_arena_rx_of` use (`code_arena.c:75,87`).
- Use `kaihenJitPublishRanges` per slot. Never use `jitTransitionToExecutable` after the first hook: it republishes all slots while other trampolines run.
- "Do not modify a running block" (header note). The reference rule "a freed slot is not reused while a thread can be inside" already covers this.

### 1.3 Patch of the game's own `.text` (hook entry)

| Reference file:line | What it does | kaiHEN replacement |
|---|---|---|
| `platforms/switch/source/code_patch_switch.c:52` | Gate: `envIsSyscallHinted(0x74)`, `(0x75)` + own handle | Protocol 14 gate |
| `code_patch_switch.c:79-82` | `virtmemFindAslr` scratch address | Not needed |
| `code_patch_switch.c:87` | `svcMapProcessMemory(alias, self, page, span)` second RW mapping of `.text` | `kaihenWriteCode` |
| `code_patch_switch.c:102-105` | `memcmp(expected)` then `memcpy(replacement)` | Same call with `KaihenCodeWriteFlag_CheckExpected`. Mismatch returns `KAIHEN_RESULT_CODE_MISMATCH` (0x35c), nothing written |
| `code_patch_switch.c:111-112` | `armDCacheFlush` + `armICacheInvalidate` | Done by RO for every core ("RO publishes the code to every core's instruction fetch") |
| `code_patch_switch.c:115` | `svcUnmapProcessMemory` | Not needed |

Signature (verified):

```c
Result kaihenWriteCode(Service* ro, const KaihenCodeWrite* writes, size_t count,
                       const void* payload, size_t payload_size, u32* out_written);   // RO command 65018, protocol 14
typedef struct { u64 address; u32 size; u32 flags; } KaihenCodeWrite;   // flags: KaihenCodeWriteFlag_CheckExpected = BIT(0)
// Limits: 64 ranges, 0x1000 bytes per range, 0x10000 bytes payload. Payload per range: expected bytes, then replacement.
```

`commit_code_patch(target, expected, replacement, size)` (`code_patch_switch.c:61`) maps 1:1 to one `KaihenCodeWrite`. The caller still makes sure that no thread executes the range during the write (same duty as on Switch 1).

### 1.4 Other touch points

| Reference file:line | What it does | Switch 2 |
|---|---|---|
| `platforms/switch/source/own_process_handle.c:34` (`envGetOwnProcessHandle`), `:44,24,54` (IPC self-send fallback) | Real own-process handle | Skip the file. If a handle is ever needed: `Result henGetProcessHandle(Service* s, Handle* out);` after `kaihenOpenHomebrewSession(&ro, &hen)` |
| `src/dusk/switch_jit.cpp:122-190` | `jitCreate` self-test and diagnostics | Replace with the spike result (section 4). Skip the file |
| `src/dusk/switch_jit.cpp:226,233` | Handle and `svcQueryMemory` probes | Skip |
| `src/dusk/mods/loader/elf_tls_aarch64.S:18,21,108,132` | Reads `TPIDRRO_EL0 + 0x1F8` (game TLS) and `TPIDR_EL0` (module register) | Works unchanged. Verified: libounce `__aarch64_read_tp` is `mrs x0, tpidrro_el0; ldr x0, [x0, #504]`. `TPIDR_EL0` has 0 uses in `libnx.a` and in the game ELF |
| `src/dusk/mods/loader/elf_tls.cpp:244` | `pthread_key_create` for thread-exit cleanup | Works (libounce pthreads). No kernel call |
| `src/dusk/mods/loader/elf_loader.hpp:307` (comment) | Twilit Essentials reads `cntvct_el0` directly | **spike**: confirm EL0 can read `CNTVCT_EL0` on Switch 2 |

icache rule (verified in headers): `kaihenJitPublishRanges` and `armICacheInvalidate` after `kaihenMapJitImage` cover **the calling thread only**. `kaihenWriteCode` covers every core. Plan: load and publish everything before any other thread can enter it, and have every thread that enters fresh JIT code go through a point that calls `armICacheInvalidate(rx, size)` once. The spike measures if this is needed in practice.

### 1.5 Flagged: no direct replacement

| # | Gap | Why it matters | Options, in order |
|---|---|---|---|
| G1 | No control of the JIT RX address (`jitCreate`) | funchook's arm64 entry patch is `adrp x9; (add x9;) br x9`: the trampoline must be within ±4 GiB of the hooked function. `.text` is 37.5 MB | (a) spike shows `jitCreate` always lands in reach: do nothing. (b) Map a trampoline pool with `kaihenMapJitImage` at an address from `find_code_space_near`, if `kaihenWriteCode` or `kaihenJitPublishRanges` can then update it (spike). (c) Change the entry patch to an absolute jump `ldr x16, #8; br x16; .quad addr` (16 bytes) in `cmake/PatchFunchookSlots.cmake`; no reach limit, needs functions of 16 bytes or more |
| G2 | RW side is not a live alias | Every write needs a publish (1.2) | Adapt `code_arena_commit` |
| G3 | icache invalidation is per thread for JIT | A worker thread can fetch stale code | Rule in 1.4 + spike test 5 |
| G4 | Live permission change (`svcSetProcessMemoryPermission` after map) | The reference does not use it after `publish` | None needed |
| G5 | kaiHEN JIT hooks must be linked | `jitCreate` on Switch 2 goes through `__nx_jit_map_alias` etc. in libkaihen | Link `-lkaihen` (and `/opt/devkitpro/portlibs/switch2/lib/kaihen-jit.o` if the linker drops the hooks). The current ELF does not link it |

## 2. Files to bring from `D:\git\dev\dusklight-nx2` to `D:\git\dev\dusklight-switch2`

Size of the reference against the base (`git diff --stat 77705f8bb e3a88db`): `src/` 428 files, +62 996 / −1 251. `src/dusk/mods` + `switch_elf_memory` + `switch_jit`: 82 files, +14 946 / −211. The target's `src/dusk/mods` is untouched upstream, so the reference files drop in whole. `__SWITCH__` is defined in the Switch 2 build (plus `__SWITCH2__`), so the reference `#ifdef __SWITCH__` blocks compile. The CMake variable differs: `DUSK_PLATFORM_SWITCH` (reference) against `NINTENDO_SWITCH` (target).

### (a) Loader core: first milestone (mods copied by hand to SD)

| Group | Files (relative to the repo root) | Notes |
|---|---|---|
| ELF loader | `src/dusk/mods/loader/elf_loader.{cpp,hpp}`, `elf_runtime_policy.{cpp,hpp}`, `elf_image_runtime.{c,h}`, `image_symbols.{cpp,hpp}` | Pure, no kernel calls |
| glibc ABI shims | `src/dusk/mods/loader/glibc_abi.{cpp,hpp}`, `glibc_abi_table.inc`, `linux_ctype.cpp` | Table was measured for devkitA64 newlib. Re-run `platforms/switch/tools/glibc-abi/abi_probe.py` against libounce's newlib |
| Dynamic TLS (`ALEKS2_MOD_TLS`) | `src/dusk/mods/loader/elf_tls.{cpp,hpp}`, `elf_tls_aarch64.S`, `elf_tls_once.cpp` | **Required**: Twilit Essentials 3.0.2 (16 TLSDESC relocations) and TPTracker 0.4.53 (2) |
| glibc file streams (`ALEKS2_MOD_LINUX_STREAMS`) | `src/dusk/mods/loader/linux_fstream.cpp`, `platforms/switch/cmake/LinuxStreams.cmake`, `platforms/switch/tools/linux_streams_rename.py` | **Required** for Twilit (12 imports) and TPTracker (8 imports) of `std::basic_filebuf` |
| `dl_iterate_phdr` etc. | `src/dusk/mods/loader/elf_dl.{cpp,hpp}` | **Required** for Twilit (`dl_iterate_phdr` import) |
| Driver | `src/dusk/switch_native_loader.{cpp,hpp}` (677 lines), `src/dusk/mods/loader/mod_services.{cpp,hpp}`, `lib_cache.{cpp,hpp}`, `same_path.hpp` | Driver includes selftests, `dev_mode`, `benchmark`, `switch_net`: cut those includes |
| Loader front end (replace upstream copies) | `src/dusk/mods/loader/natives.{cpp,hpp}`, `native_module.hpp`, `loader.cpp` (+728), `packages.{cpp,hpp}`, `bundle_disk.cpp`, `src/dusk/switch_native_module.cpp` (replaces `native_module.cpp` in the build, reference `CMakeLists.txt:476-477`) | `natives.cpp` pulls `boot_guard`, `switch_builtin_mods.hpp`: keep `boot_guard`, stub the built-in table |
| Crash safety net | `src/dusk/mods/loader/boot_guard.{cpp,hpp}` | Cheap, turns a crashing mod off at next start |
| Memory back end (rewrite, do not copy) | `src/dusk/switch_elf_memory.hpp` (interface) + new `hen/platform/hen_mod_memory.cpp` | Section 1.1 |
| Hook service | `src/dusk/mods/svc/hook.{cpp,hpp}` (+600), `hook_conflicts.{cpp,hpp}`, `arg_shield.hpp`, `companion_hidden.hpp`, `src/dusk/switch_code_arena.h` | |
| funchook Horizon layer | `platforms/switch/source/code_arena.{c,h}`, `funchook_arena_glue.c`, `funchook_os_switch.c` (rewrite the ops per 1.2), `code_patch_switch.c` (rewrite per 1.3), `cmake/PatchFunchook.cmake`, `cmake/PatchFunchookSlots.cmake`, `cmake/PatchCapstone.cmake` | GPL-2.0 with funchook's linking exception: keep the notices |
| Symbol manifest | `src/dusk/mods/manifest.{cpp,hpp}` (+181), `src/dusk/mods/abi_tags.hpp`, `platforms/switch/cmake/SymbolManifestSwitch.cmake`, `platforms/switch/tools/check_symbol_manifest.py`, `image_surface.py`, `elf_audit.py` | Section 3.4 |
| Export surface | `platforms/switch/cmake/ModAbiExports.cmake`, `platforms/switch/tools/game_surface.py`, `gen_required_symbols.py`, `mod_abi_pinned.txt`, `mod_abi_wgpu.txt`, `mod_abi_libm.txt`, `mod_abi_libstdcxx_fs.txt`, `mod_hook_roots.txt`, `mod_compat_symbols.txt` + `gen_mod_compat.py` | **Regenerate** `mod_required_symbols.txt` from the four packages (section 5). Do not copy the reference file: it covers an older Twilit and has no VBAO |
| Services the mods import | `src/dusk/mods/svc/registry.{cpp,hpp}`, `gfx.cpp`, `ui.cpp`, `file.cpp`, `save.{cpp,hpp}`, `host.cpp` diffs | Take only what `hook.cpp` / `mod_services.cpp` need to compile; review each diff |
| CMake wiring | Port the blocks of the reference `CMakeLists.txt:141-183` (options, `DUSK_HAS_FUNCHOOK`), `:391-397`, `:568-586`, `:596-650` (clone-pass flags), `platforms/switch/CMakeLists.txt:216-259` (funchook OS layer) into `hen/cmake/Dusklight.cmake` | Real merges are only `CMakeLists.txt`, `hen/cmake/Dusklight.cmake`, `src/dusk/settings.*`, `src/dusk/ui/settings.cpp` (Loader Mode switch) |
| Host tests worth keeping | `platforms/switch/tools/test-elf-loader.sh`, `test-elf-tls.sh`, `test-code-arena.sh`, `code_arena_test.c` and their sources | They run on Linux and catch regressions of the adapted arena |

### (b) Game-side changes for hooking

| Change | Where | Required for the 4 mods? |
|---|---|---|
| Clone-pass flags `-fno-partial-inlining -fno-ipa-sra -fno-ipa-cp -fno-ipa-cp-clone` on game + JSystem | reference `CMakeLists.txt:612-623` | **Required.** Without them a hook lands on a function that nothing calls. Upstream sets the same family under `DUSK_ENABLE_CODE_MODS` (target `CMakeLists.txt:402-417`) |
| `-fno-ipa-ra` on the whole build, SDL included | reference `CMakeLists.txt:25` | **Required.** The reference comment names a crash with Twilit Essentials (`dMenu_Collect2D_c::getItemTag` hook, caller kept `x4` across the call) |
| `-fno-inline-functions-called-once` on the whole build | reference `CMakeLists.txt:30` | Expected (keeps single-caller functions hookable, `.text` +0.59 %). Confirm in step 1 with `hook_inline_elf_audit.py` |
| No inlining in `src/d/actor/d_a_alink.cpp` | reference `CMakeLists.txt:645-649` | Expected for Twilit Essentials (the reference says almost every gameplay mod hooks `daAlink_c`). Not checked against the 3.0.2 package: confirm in step 1 |
| `-fno-inline-small-functions -fno-inline-functions` on all `src/d/actor/*.cpp` | reference `CMakeLists.txt:1006-1014` | Optional for the 4 mods; needed for file-local actor hooks (Randomizer: `d_a_npc_ks.cpp#action_check`) |
| `DUSK_NOINLINE` on hooked functions: 356 added lines in 163 files (`git diff 77705f8bb e3a88db -G'DUSK_NOINLINE' --stat -- src include libs`) | `src/d/*`, `src/d/actor/*`, `src/f_op`, `src/m_Do`, ... mixed with Alek's own features | **Optional, per hook.** Do not bulk-merge. Add only for hook targets that the audit reports as inlined (`platforms/switch/tools/hook_inline_elf_audit.py`) |
| Hook roots kept from `--gc-sections` | `platforms/switch/mod_hook_roots.txt` | Required when a hooked function has no caller |
| The rest of `src/d`, `include/d`, `src/m_Do` (161 files, +2 143) | Wii motion, HUD, maps, co-op, cross-save | **Skip** |

Cost: these flags lower frame rate on Tegra X1 (reference comments). Measure on Switch 2 before and after.

### (c) Skip for the first milestone

| Files | Reason |
|---|---|
| `src/dusk/mods/loader/glibc_net.{cpp,hpp}` (1 719 lines), `src/dusk/mods/net_buffers.hpp`, `src/dusk/gai_text.hpp`, `src/dusk/mods/svc/{net,http}.cpp` diffs, `platforms/switch/source/*net*`, `ws_*` | Network. borealis has no HTTP back end on Switch 2. Stub the socket shims to fail. Twilit imports `net`/`http`/`websocket` as optional |
| `src/dusk/mods/loader/package_choice.*`, `update_journal.*`, `src/dusk/mods/updates.cpp`, `catalog`, `hardware_findings.*`, `upstream_version.hpp`, `compat/mod_compat.cpp` | Catalog, updater, compatibility matrix |
| `platforms/switch/cmake/StaticMods.cmake`, `StaticModSet.cmake`, `tools/seal_mod.py`, `static_mod_link.py`, `static_mod_symbols.txt`, `src/dusk/switch_builtin_mods.hpp` (stub only) | Static mods. See section 5 for Randomizer |
| `platforms/switch/source/own_process_handle.c`, `src/dusk/switch_jit.{cpp,h}`, `aleks2_elf_stubs.c` | Section 1.4 |
| `platforms/switch/source/switch_threads.cpp`, `switch_libc_fast.cpp`, `switch_posix_shim.cpp`, `switch_startup.cpp`, `switch_abort.cpp` | Conflict with `hen/platform` (section 3) |
| `src/dusk/mods/svc/save_snapshot.cpp`, `sdk/include/mods/svc/save_snapshot.h` | Alek-only service; none of the 4 mods imports it |
| `check_h37_candidate.py`, `check_h38_candidate.py`, `h38_policy.py`, `package_audit.py`, PGO, perf, Wii, provenance tools | Release gates of the reference |

## 3. Conflicts with the Switch 2 port

### 3.1 Threads: `hen/platform/hen_thread.c` and `elf_tls`

| Fact | Source |
|---|---|
| Target wraps `__syscall_thread_create` (8 MiB stacks, all cores, live-thread list for exit) | `D:\git\dev\dusklight-switch2\hen\platform\hen_thread.c`, `hen/platform/CMakeLists.txt` |
| Reference wraps `pthread_create` | `D:\git\dev\dusklight-nx2\platforms\switch\source\switch_threads.cpp:124` |
| `elf_tls` does nothing at thread creation. It creates blocks on first access and frees them in a pthread key destructor | `elf_tls.hpp:20-30` |

No conflict if `switch_threads.cpp` is not ported. Three checks:
1. Threads that a mod creates call the game's `pthread_create`, so they go through `hen_thread.c`. Good: the exit report sees them.
2. `hen_thread_stop_live` / `hen_thread_release_stacks` at exit must run **before** `kaihenUnmapJitImage`. Otherwise a mod thread runs unmapped code.
3. Key destructors: confirm that libounce runs pthread key destructors for a thread that `hen_thread.c` stops at exit. If not, TLS blocks leak into the next app in the same process.

`-ftls-model=local-exec` + `-mtp=soft` in the target flags match what `elf_tls` expects (verified in `CMakeCache.txt`).

### 3.2 malloc, stdio and POSIX wrappers

| Target wrapper | Risk with the loader | Action |
|---|---|---|
| `__malloc_lock` / `__malloc_unlock` replaced (`hen_malloc_lock.c`) | None. Mods call the game's `malloc` through `.dynsym` | Keep. Do not port the reference `--wrap=malloc` (`platforms/switch/CMakeLists.txt:356`) |
| `--wrap=fopen,fseek,ftell,fread,fwrite,fflush,fclose` (`hen_file_defer.c`), `--wrap=rename`, `--wrap=poll` | A `--dynamic-list` export of `fopen` gives a mod the **unwrapped** function | Check first what `hen_file_defer.c` does for files that are not the driver's shader cache. If the wrapper matters for them, bind these names to `__wrap_<name>` in the shim table (`elf_runtime_policy.cpp`) |
| `dlopen` / `dlsym` / `dladdr` stubs (`hen/platform/hen_posix.c:22-47`, `hen/platform/include/dlfcn.h`) | `native_module.cpp:34` calls `dlopen`. `elf_dl.cpp` gives mods their own `dl*` | Keep the stubs for the game. Build `src/dusk/switch_native_module.cpp` in place of `native_module.cpp`, as the reference does (`CMakeLists.txt:476-477`); it routes to `switch_native_loader::load` |
| `mmap` / `munmap` stubs (`hen_posix.c:153,164`) | funchook's `os_unix.c` would use them | Remove `os_unix.c` from `funchook-static` sources, as the reference `platforms/switch/CMakeLists.txt:235-241` does |
| `--wrap=main`, exit flow (`hen_app.c`) | Loader release must be in the exit path | Call the release function (unmap images, `jitClose` arenas, restore patched `.text` with `kaihenWriteCode`) from `hen_app.c` |
| `--wrap=pthread_create`, `--wrap=abort`, `--wrap=socket/connect/close`, `--wrap=getaddrinfo...` (reference) | Not present in target | Do not port |

### 3.3 Dawn pin and the wgpu ABI list

| Fact | Value |
|---|---|
| Target Dawn | `1155e0ed531126f33a1279afa029349651ca1c93` (`extern/aurora/cmake/AuroraDependencyVersions.cmake`) |
| Reference Dawn | Same ref `1155e0ed...` (aurora fork `Alexgg1014/aurora-aleks-nx` at `b02ac5e`, same file) |
| `platforms/switch/mod_abi_wgpu.txt` | 277 `wgpu*` names, made by `gen-mod-abi-wholesale.py` from Dawn's `webgpu.h` |

No ABI conflict: same Dawn commit, so the list is valid as is. Two differences to handle:
- The target links Dawn as a prebuilt static archive (`/home/xhr/dusk-s2/deps/prefix/lib/libwebgpu_dawn.a`). `--gc-sections` drops what the game does not call. VBAO needs `wgpuComputePipelineGetBindGroupLayout` and `wgpuRenderPipelineGetBindGroupLayout`: both are in the archive, both are absent from the ELF. The `--undefined` roots from `ModAbiExports.cmake` fix this.
- The reference carries `platforms/switch/patches/dawn-optional-layers.patch`. The target has its own Dawn build (`hen/build-deps.sh`). Not related to mods; ignore.

### 3.4 Symbol manifest ("no symbol manifest embedded")

Cause in the target: `hen/cmake/Dusklight.cmake` forces `DUSK_ENABLE_CODE_MODS OFF`, so `setup_symbol_manifest` (`CMakeLists.txt:389-397`) never runs, and `src/dusk/mods/manifest.cpp:253` logs the message. Turning the option ON is not enough: upstream embeds the manifest as a new ELF section, and `elf2nro` keeps only three segments.

How the reference does it (`platforms/switch/cmake/SymbolManifestSwitch.cmake`):

| Step | Command | Output |
|---|---|---|
| 1 | `symgen -C <src> manifest --binary dusklight.elf -o dusklight.symdb.raw --no-compress` | For the check |
| 2 | `symgen -C <src> manifest --binary dusklight.elf -o <romfs>/dusklight.symdb` | `romfs:/dusklight.symdb` in the NRO |
| 3 | `check_symbol_manifest.py --elf --symdb --required mod_required_symbols.txt --report <romfs>/dusklight.symbols.json [--strict] --require-image-runtime` | Per-mod verdict, also in the romfs |
| Run time | `manifest.cpp:425-482` reads `romfs:/dusklight.symdb` on first need and refuses it if its build id is not the NRO's | |

symgen 1.3.6 is pinned with SHA-256 in `cmake/SymbolManifest.cmake` (already in the target). It needs DWARF: the target builds RelWithDebInfo (the reference adds `-g1`).

Port steps:
1. Add the three POST_BUILD commands to `hen_dusklight_nro` in `hen/cmake/Dusklight.cmake`, before `nx_create_nro`. Target romfs folder: `${CMAKE_CURRENT_BINARY_DIR}/romfs` (line 91).
2. Take the reference `manifest.cpp`.
3. Confirm that `elf2nro` copies the GNU build id into the NRO header on libounce (`switch.specs` has `--build-id=sha1`; the ELF has BuildID `ec971a99...`).

### 3.5 Import surface (`.dynsym` is empty)

Verified: the target ELF `.dynsym` is 72 bytes (no exported names). The loader resolves imports only through the image's `.dynsym` (`image_symbols.cpp`) and the image runtime table. So today every import fails. Needed from `ModAbiExports.cmake`: `-Wl,@mod_abi_undefined.rsp` (roots), `-Wl,--dynamic-list=mod_abi_required.txt`, and the `game_surface.py` PRE_LINK list. `--export-dynamic` is not an option (it breaks `--gc-sections`, see the file's header).

Check on libounce: `ImageSymbols::from_dynamic` needs `DT_SYMTAB`, `DT_STRTAB` and `DT_GNU_HASH` or `DT_HASH`. `switch.specs` uses `--spare-dynamic-tags=0`, `-z pack-relative-relocs`, `--no-dynamic-linker`. Confirm with `readelf -d` after the first link with a dynamic list; add `-Wl,--hash-style=gnu` if no hash tag appears.

## 4. Spike: one small test NRO

Place: `D:\git\dev\dusklight-switch2\hen\tests\jit-spike\` (next to `first-frame`, `sqlite-io`). One C file, link `-lkaihen`. Output: console on screen and `sdmc:/switch/jit-spike.log`, one line per result in the form `Tn.name: PASS|FAIL rc=0x... detail`.

Line 0 (always): `T0.env: protocol=<henGetStatus.protocol_version> text=<start>-<end> hinted73=<0|1> hinted77=<0|1> hinted4B=<0|1> ownHandle=<0|1>`. Use `svcQueryMemory` on the address of `main` for the text range.

| Test | Steps | Print |
|---|---|---|
| T1 JIT create + publish + execute | `jitCreate(&j, 0x10000)`. Write `mov w0,#42; ret` at `jitGetRwAddr`. `kaihenJitPublishRanges(&j, &(KaihenJitRange){0,8}, 1)`. Call `jitGetRxAddr`. Then write `mov w0,#43; ret` to RW and call again **before** publish (expect 42: staging is not an alias), publish, call (expect 43) | `T1.jit: rx=<addr> rw=<addr> first=42 stale=42 after=43` |
| T2 ELF-like image | `aligned_alloc(0x1000, 0x3000)`: page 0 code that returns `[page2]`, page 1 rodata constant, page 2 data. `virtmemFindCodeMemory` → `kaihenMapJitImage(dst, src, 0x3000, {RX 0x0, R 0x1000, RW 0x2000}, 3)`. Call the function; write page 2 through `dst`; call again. `svcQueryMemory` each page. `kaihenUnmapJitImage`; touch `src` | `T2.image: dst=<addr> call=<v1> afterWrite=<v2> perms=RX/R/RW types=<t0>/<t1>/<t2> unmap=rc srcBack=1` |
| T3 WriteCode on live `.text` | `__attribute__((noinline)) int victim(void){return 1;}`. Build the patch `mov w0,#2; ret`. `kaihenWriteCode(&ro, &(KaihenCodeWrite){(u64)victim, 8, KaihenCodeWriteFlag_CheckExpected}, 1, payload, 16, &n)`. Call through a volatile pointer. Then send wrong expected bytes | `T3.writecode: before=1 after=2 written=1 mismatch=0x35c` |
| T4 Reach from JIT to `.text` | Distance `d = rx(T1) - victim`. Emit in the JIT `b victim` if `\|d\| < 128 MiB`, else `adrp x16; add x16; br x16` if `\|d\| < 4 GiB`, else `ldr x16,#8; br x16; .quad`. Call it. Repeat `jitCreate` 8 times and print min/max distance. Then call `find_code_space_near(victim)` logic (first unmapped region after the NRO) and try `kaihenMapJitImage` there. Then try `kaihenWriteCode` and `kaihenJitPublishRanges` on that image | `T4.reach: d=<signed MiB> inB=<0\|1> inADRP=<0\|1> jitMin=<MiB> jitMax=<MiB> nearMap=rc nearDst=<addr> nearWriteCode=rc` |
| T5 icache across threads | Thread B pinned to another core loops `r = fn()` on the T1 RX page and counts values. Main thread publishes `#42 → #43 → #44` with `kaihenJitPublishRanges` every 100 ms, 50 times. B runs first without, then with `armICacheInvalidate(rx, 8)` before each call. Same loop for `victim` patched with `kaihenWriteCode` (header says all cores) | `T5.icache: jitNoInval stale=<n>/<total> jitInval stale=<n> writeCode stale=<n>` |
| T6 Small facts | `mrs x0, cntvct_el0` twice; `mrs x0, tpidr_el0`, write it with `msr`, sleep 10 ms, read back | `T6.regs: cntvct=ok delta=<n> tpidr_el0 keeps=<0\|1>` |

Decisions the result drives:

| Result | Decision |
|---|---|
| T4 `inADRP=1` for all 8 | Use `jitCreate` arenas, funchook patch unchanged |
| T4 out of reach, `nearMap=0` and (`nearWriteCode=0` or publish works) | Trampoline pool mapped near `.text` |
| Neither | Absolute-jump entry patch (G1 option c) |
| T5 `jitNoInval stale > 0` | Add the per-thread invalidate rule (1.4) as code, not as a convention |
| T2 or T3 FAIL | Stop. Report to kaiHEN; the port has no base |

## 5. Target mods: what the Switch 2 build lacks

Method used (cheap, repeatable): extract `lib/linux-aarch64/mod.so`; list non-weak undefined symbols (`readelf -W --dyn-syms`); compare with `aarch64-none-elf-nm --defined-only /home/xhr/dusk-s2/build/dusklight.elf`; run `python3 D:\git\dev\dusklight-nx2\platforms\switch\tools\elf_audit.py mod.so` for the structural verdict.

Baseline warning: this ELF was built with code mods OFF and an empty `.dynsym`. "Present" means: the function is in the image and needs only an export. "Absent" means: `--gc-sections` or inlining removed it (needs an `--undefined` root or an out-of-line definition), or it is a libc / libstdc++ name that the loader's shim tables give. The libc and libstdc++ counts below are therefore an upper bound.

| Mod | Imports | Present | Absent (game / not in Alek's list / libc+libstdc++ / glibc-only) | TLS | Audit blockers with default options |
|---|---|---|---|---|---|
| Twilit Essentials 3.0.2 | 1 809 | 1 653 | 156 (79 / 47 / 25 / 5) | 16 × TLSDESC, no static TLS | TLS, `dl_iterate_phdr`, glibc `basic_filebuf` (12 imports), glibc pthread objects, 87 constructors |
| TPTracker 0.4.53 | 244 | 204 | 40 (11 / 4 / 25 / 0) | 2 × TLSDESC | TLS, glibc `basic_filebuf` (8 imports), `pthread_once` |
| VBAO 1.1.0 | 37 | 31 | 6 (2 / 1 / 3 / 0) | none | none: "loadable if the game defines 36 imports" |
| TP Classic Modern Controller UI 1.4.0 | 48 | 43 | 5 (1 / 1 / 3 / 0) | none | none: "loadable if the game defines 47 imports" |

Absent game symbols, complete for the two small mods and a sample for the others:

| Mod | Absent game symbols |
|---|---|
| VBAO | `wgpuComputePipelineGetBindGroupLayout`, `wgpuRenderPipelineGetBindGroupLayout`, `__stack_chk_guard` |
| Classic UI | `DVDGetCurrentDiskID`, `__stack_chk_guard` |
| TPTracker | `DVDGetCurrentDiskID`, `dComIfGs_isDungeonItemBossKey(int)`, `dMenu_Fmap_c::isRoomCheck`, `::getNowFmapStageData`, `::getNowFmapRegionData`, `dMsgObject_c::isDraw`, `dMenu_Fmap2DBack_c::getMapScissorAreaLX/LY/SizeRealX/SizeRealY`, `J2DPrint::J2DPrint(JUTFont*, TColor, TColor)` |
| Twilit Essentials (12 of 79) | `GXSetProjectionFull`, `dKy_lightswitch_check`, `dComIfGs_offCollectSword`, `dComIfGp_getStageEnvrNumInfo`, `dComIfGp_getStagePselectNumInfo`, `mDoExt_createSolidHeapToCurrent`, `daNpc_Kn_c::initTalk`, `dMeterMap_c::ctrlShowMap`, `dSv_event_c::init`, `dMenu_Fmap_c::getHowlRegionID`, `dMenu_Fmap_c::drawGoldWolfIcon`, `dMenu_Ring_c::checkCombineBomb` |

Many absent names look like inline header functions (`dComIfGs_*`, `dComIfGp_*`). The cause per symbol is not checked yet. An `--undefined` root brings back a function that an archive member defines; it does not bring back an inline function that no object emitted. `check_symbol_manifest.py` names what is still missing after the roots. For those the reference has two tools: `platforms/switch/mod_hook_roots.txt` (hand-written roots) and `platforms/switch/mod_compat_symbols.txt` + `gen_mod_compat.py` (out-of-line template instances and stubs for PC-only symbols, built into `src/dusk/mods/compat/mod_compat.cpp`). The reference list was made for an older Twilit Essentials: 822 of the 1 809 imports of 3.0.2 are new against it, and VBAO is not in it at all.

By-name hooks. This is a hint only, for three reasons. The names come from Alek's list, which is for older mod versions. A name counts as found even when only a `.isra` / `.part` clone exists, so the "found" side is optimistic. The two `mouse.cpp#...` names can miss the match because of an anonymous namespace.

| Mod | Hooks in Alek's list | Not found in the Switch 2 ELF (`nm` and `nm -C`) |
|---|---|---|
| Twilit Essentials | 27 | 0 |
| TPTracker | 7 | 2: `src/dusk/mouse.cpp#dusk::mouse::should_capture_mouse`, `...#should_show_cursor` |
| Randomizer | 17 | 6: `b_bq_end`, `daWindStone_c::chkEveOccur`, `demo_camera_end`, `lure_heart`, `d_a_npc_ks.cpp#action_check`, `uki_catch` |
| VBAO, Classic UI | not in Alek's list for this version | not checked: needs `symgen modmeta` |

"Not found" here means inlined or dropped. This is the list that needs `DUSK_NOINLINE`, the actor no-inline flags or a hook root (section 2b).

How to get exact lists for the real package versions (do this as step 1 of the implementation, in WSL):

```
python3 /mnt/d/git/dev/dusklight-nx2/platforms/switch/tools/gen_required_symbols.py \
  --symgen <build>/_deps/symgen/symgen-linux-x86_64 --out hen/mod_required_symbols.txt \
  com.dusklight.twilit_essentials=<mods>/com.dusklight.twilit_essentials.dusk \
  com.mikey022.tp_randomizer_tracker=<mods>/com.mikey022.tp_randomizer_tracker.dusk \
  dev.automata.vbao=<mods>/dev.automata.vbao.dusk \
  org.dusklight.tp_classic_buttons=<mods>/org.dusklight.tp_classic_buttons.dusk
```

`symgen modmeta` reads the by-name hook records from each `mod.so`. Then every link runs `check_symbol_manifest.py`, which writes `dusklight.symbols.json` with each missing or ambiguous symbol per mod.

Service versions: the four `mod.json` files ask for `game@2.0`, `hook@1.1`, `host@2.2`, `gfx@1.3`, `ui@2.3`, `camera@1.1`, `config@1.0`, `resource@1.1`, `item@2.3`, `save@1.0`, `file@1.0`, `log@1.0`. The target SDK headers (`sdk/include/mods/svc/*.h`) give `game 2.0`, `hook 1.1`, `gfx 1.4`, `camera 1.1`, `config 1.0`; check the rest at first load (the loader reports a failed import by name).

### Randomizer (built in)

| Fact | Value |
|---|---|
| Source | Submodule `mods/randomizer` at `1f24e81`, the same commit in both repos |
| Reference, H36 | Static: compiled into the NRO (`StaticMods.cmake`, `seal_mod.py`) |
| Reference, H37 and later | Loaded from the SD card as a `.dusk` by the ELF loader |
| Needs | 878 game imports (28 absent from the Switch 2 ELF, 31 libstdc++ names to be covered by shims) and 17 by-name hooks, 12 of them file-local: the symbol manifest is mandatory |

Recommendation: do not port the static-mod machinery. Build the Linux aarch64 `mod.so` of the randomizer (or take the published `.dusk`) and load it through the same loader after the four mods work. Add its id to the `gen_required_symbols.py` command above.

## 6. Order of work

| Step | Work | Done when |
|---|---|---|
| 0 | Spike NRO (section 4) on the console | Log file holds T0-T6; G1 decision taken |
| 1 | Build with exports + symbol manifest only (3.4, 3.5, 2b flags), no loader | `dusklight.symbols.json` lists every missing symbol for the 4 mods; frame rate measured |
| 2 | Loader core + `hen_mod_memory.cpp`, Loader Mode "Dry Run" | VBAO and Classic UI pass the dry run on the console |
| 3 | Hook back end (arena + `kaihenWriteCode`) | Classic UI changes the button prompts in game |
| 4 | TLS + Linux streams + `elf_dl` | TPTracker, then Twilit Essentials load and run |
| 5 | Randomizer as a package | Seed generation and one check work |

### Status (2026-12-04, branch `feat/code-mods`)

| Step | State | Notes |
|---|---|---|
| 1 | Built, not yet run on the console | Exports, symbol manifest, `dusklight.symbols.json` in romfs. `hen/mod_required_symbols.txt` made from the 4 packages. VBAO and Classic UI resolve fully (0 missing). Twilit: 18 imports missing (glibc ctype/isoc23/getauxval/getifaddrs/getrandom/prctl, futex, `__once_call`), 15 of 98 hooks missing (file-local `path#name` and discord). Tracker: 7 imports missing, 2 of 9 hooks missing (`mouse.cpp#...`). All need step 4 shims or extra roots. |
| 2 | Built, not yet run | `src/dusk/switch_elf_memory.cpp` maps images with `kaihenMapJitImage` (protocol >= 14). Loader core, boot guard and loader hooks ported. TLS, Linux streams, `elf_dl`, `linux_ctype` are NOT built: a mod that needs them fails with a loader message. Service version check in Dry Run is skipped (registry has no `host_service_versions`). Built-in mods table is empty. |
| 3 | Built, not yet run | Arena backing mapped RX near `.text`. Trampoline slots and the `.text` entry patch go through `kaihenWriteCode`. Exit path: `hen_mod_release.c` unmaps images and arenas after the threads stop. |
| 4 | Built 2026-12-08, not yet run, not committed | TLS, `elf_dl`, `linux_ctype`, Linux streams and the glibc/libstdc++ names. All imports and hooks of the 4 mods resolve. Opus review: 5 bugs fixed (futex ABI, network calls now fail, `getrandom`, `pthread_cond_clockwait` removed, errno). |
| host test | Pass | `platforms/switch/tools/test-code-arena.sh` part A (fake kernel with the new publish op). Part B needs aarch64 gcc and qemu (not installed). |

Alternative not taken: libounce can build shared libraries as NROs and has `dlopen` in `libounce.so` (`/opt/devkitpro/libounce/cmake/Platform/NintendoSwitch.cmake`, `OUNCE_SHARED`). That path needs every mod rebuilt for Switch 2 and a dynamically linked game. It does not run the published Linux `mod.so` files.
