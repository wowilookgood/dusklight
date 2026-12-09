# aleks2 (H37): the symbol manifest for the Switch build, made after the link and before elf2nro.
#
# Native mods loaded at run time (src/dusk/mods/loader/elf_loader.cpp) need two things from the
# game image, and this is where both are checked against the image actually built:
#
#  * their imports, resolved against the NRO's own .dynsym -- the names ModAbiExports.cmake
#    exports by name, and nothing else (the allowlist);
#  * their hooks declared by name (DEFINE_HOOK_SYMBOL), including file-local statics that no
#    symbol table exports: Randomizer has 17 of them, 12 file-local. Those need a manifest of
#    every global and local symbol, which symgen (pinned in cmake/SymbolManifest.cmake, the same
#    one the desktop builds embed) makes from the linked ELF's symbols and DWARF.
#
# The desktop builds embed the manifest into the executable as a new section; elf2nro keeps only
# the three NRO segments, so here it goes into the RomFS instead (romfs:/dusklight.symdb), keyed
# by the ELF's GNU build id, which elf2nro copies into the NRO header. manifest.cpp refuses a
# manifest whose build id is not the running NRO's.
#
# Post-link, in this order, on every link of dusklight:
#   1. symgen writes the manifest uncompressed (for the check) and compressed (for the RomFS);
#   2. platforms/switch/tools/check_symbol_manifest.py checks that the manifest is this link's,
#      that every `import` in platforms/switch/mod_required_symbols.txt is exported and every
#      `hook` resolves to one address, and writes romfs:/dusklight.symbols.json, which the NRO
#      carries so the mods UI can say which mods this build cannot run. With
#      HEN_SYMBOL_CHECK_STRICT (default ON) a missing symbol fails the build.
#
# symgen needs DWARF: SwitchOptions.cmake adds -g1 (function names and line tables only) when
# ALEKS2_SYMBOL_MANIFEST is on. -g1 does not change the generated code; elf2nro drops the debug
# sections, so it costs link time and the size of the .elf, not the NRO.
include_guard(GLOBAL)

function(hen_symbol_manifest target)
    include("${CMAKE_SOURCE_DIR}/cmake/SymbolManifest.cmake")
    ensure_symgen(TRUE)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)

    # platforms/switch/CMakeLists.txt packs this folder into the NRO (nx_create_nro ROMFS).
    set(_romfs "${CMAKE_CURRENT_BINARY_DIR}/romfs")
    set(_raw "${CMAKE_BINARY_DIR}/dusklight.symdb.raw")
    set(_tools "${CMAKE_SOURCE_DIR}/hen/tools")
    set(_required "${CMAKE_SOURCE_DIR}/hen/mod_required_symbols.txt")
    set(_strict "")
    if (HEN_SYMBOL_CHECK_STRICT)
        set(_strict "--strict")
    endif ()
    # H37-c2: with the native loader the image carries the image runtime table
    # (src/dusk/mods/loader/elf_image_runtime.c), and imports resolve through it too.
    set(_image_runtime "")
    if (TRUE)
        set(_image_runtime "--require-image-runtime")
    endif ()

    add_dependencies(${target} symgen)
    # -C: symgen names a file-local static "path#name" with the path relative to where it runs,
    # which must be the source root for the names mods use (src/d/actor/d_a_npc_ks.cpp#...).
    add_custom_command(TARGET ${target} POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${_romfs}"
            COMMAND "${SYMGEN_EXE}" -C "${CMAKE_SOURCE_DIR}" manifest
                    --binary "$<TARGET_FILE:${target}>" -o "${_raw}" --no-compress
            COMMAND "${Python3_EXECUTABLE}" "${_tools}/normalize_symdb.py"
                    --raw "${_raw}" --compressed "${_romfs}/dusklight.symdb"
            COMMAND "${Python3_EXECUTABLE}" "${_tools}/check_symbol_manifest.py"
                    --elf "$<TARGET_FILE:${target}>" --symdb "${_raw}" --required "${_required}"
                    --report "${_romfs}/dusklight.symbols.json" ${_strict} ${_image_runtime}
            COMMENT "aleks2: symbol manifest for native mods (romfs:/dusklight.symdb) and its check"
            VERBATIM)
    set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS "${_required}")
    set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS "${_tools}/normalize_symdb.py")
    message(STATUS "aleks2: symbol manifest after every link: romfs:/dusklight.symdb, "
            "checked against mod_required_symbols.txt (strict: ${HEN_SYMBOL_CHECK_STRICT})")

endfunction()
