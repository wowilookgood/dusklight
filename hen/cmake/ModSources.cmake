# Sources of the native mod loader on Switch 2 (included by the top-level CMakeLists after DUSK_INTERNAL_FILES is
# known). NativeModule comes from switch_native_module.cpp (the ELF loader) instead of upstream's dlopen version.
enable_language(ASM)

list(APPEND GAME_COMPILE_DEFS ALEKS2_MOD_TLS=1 ALEKS2_MOD_LINUX_STREAMS=1)

list(REMOVE_ITEM DUSK_INTERNAL_FILES src/dusk/mods/loader/native_module.cpp)
set(_hen_loader_no_pch
    src/dusk/switch_elf_memory.cpp
    src/dusk/mods/loader/elf_loader.cpp
    src/dusk/mods/loader/elf_runtime_policy.cpp
    src/dusk/mods/loader/elf_image_runtime.c
    src/dusk/mods/loader/elf_tls.cpp
    src/dusk/mods/loader/elf_tls_once.cpp
    src/dusk/mods/loader/elf_dl.cpp
    src/dusk/mods/loader/glibc_abi.cpp
    src/dusk/mods/loader/image_symbols.cpp
    src/dusk/mods/loader/linux_ctype.cpp
    src/dusk/mods/loader/mod_services.cpp
    src/dusk/switch_mod_libstdcxx.cpp)
list(APPEND DUSK_INTERNAL_FILES
    src/dusk/switch_native_module.cpp
    src/dusk/switch_native_loader.cpp
    src/dusk/switch_builtin_mods_stub.cpp
    src/dusk/switch_mod_libc.cpp
    src/dusk/switch_mod_compat.cpp
    src/dusk/mods/loader/boot_guard.cpp
    src/dusk/mods/loader/elf_tls_aarch64.S
    ${_hen_loader_no_pch})

set_source_files_properties(${_hen_loader_no_pch} PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
# switch_native_module.cpp is the NativeModule that runs the ELF loader; without this it throws "have to be compiled in".
set_source_files_properties(src/dusk/switch_native_module.cpp PROPERTIES COMPILE_DEFINITIONS ALEKS2_NATIVE_MOD_LOADER=1)
