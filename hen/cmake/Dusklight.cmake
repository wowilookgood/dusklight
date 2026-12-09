# Dusklight on Switch 2: settings and dependencies for the top-level
# CMakeLists.txt, which includes this when NINTENDO_SWITCH is set (the
# hen/cmake/Switch2.cmake toolchain), before it adds aurora.
#
#   cmake -S . -B <build> -DCMAKE_TOOLCHAIN_FILE=hen/cmake/Switch2.cmake \
#         -DCMAKE_PREFIX_PATH=<deps prefix> -DHEN_DAWN_SOURCE_DIR=<dawn checkout>
include_guard(GLOBAL)

# No build-machine paths in the program (assert messages, debug information):
# source, build, Dawn, dependency and devkitPro folders get short names.
set(_hen_maps "-ffile-prefix-map=${CMAKE_SOURCE_DIR}=dusklight")
foreach(_dir IN LISTS CMAKE_PREFIX_PATH)
	string(APPEND _hen_maps " -ffile-prefix-map=${_dir}=deps")
endforeach()
string(APPEND _hen_maps " -ffile-prefix-map=${HEN_DAWN_SOURCE_DIR}=dawn -ffile-prefix-map=$ENV{DEVKITPRO}=devkitpro"
	" -ffile-prefix-map=${CMAKE_BINARY_DIR}=build")
foreach(_lang IN ITEMS C CXX ASM)
	string(APPEND CMAKE_${_lang}_FLAGS " ${_hen_maps}")
endforeach()

# aurora: SDL3 and Dawn are the Switch 2 builds in CMAKE_PREFIX_PATH (see
# hen/build-deps.sh); nod is the port's C++ reader for GameCube ISOs (hen/nod).
set(AURORA_DAWN_PROVIDER system CACHE STRING "" FORCE)
set(AURORA_SDL3_PROVIDER system CACHE STRING "" FORCE)
set(AURORA_NOD_PROVIDER system CACHE STRING "" FORCE)
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/../nod ${CMAKE_BINARY_DIR}/hen_nod)
set(nod_FOUND TRUE)  # AuroraNodProvider's system branch: use nod::nod as is

# GNU ld resolves static archives in one pass; the top-level CMakeLists groups
# the JSystem libraries (which reference each other) when CMake knows how.
# devkitPro's platform file doesn't say, so say it here.
set(CMAKE_LINK_GROUP_USING_RESCAN "LINKER:--start-group" "LINKER:--end-group")
set(CMAKE_LINK_GROUP_USING_RESCAN_SUPPORTED TRUE)

# Dusklight: code mods ON (native mods are loaded from the card by the ELF loader, src/dusk/mods/loader/elf_loader.cpp;
# hen/MODS-PORT-PLAN.md), no Opus.
# HEN_GAME_SURFACE: export every strong global the game defines (hen/cmake/ModAbiExports.cmake).
# HEN_SYMBOL_CHECK_STRICT: fail the build when a mod import is missing (OFF: dusklight.symbols.json reports it).
option(HEN_GAME_SURFACE "Export the game surface for native mods" ON)
option(HEN_SYMBOL_CHECK_STRICT "Fail the link when a required mod symbol is missing" OFF)
set(DUSK_ENABLE_CODE_MODS ON CACHE BOOL "" FORCE)
set(FUNCHOOK_CPU arm64 CACHE STRING "" FORCE)
set(DUSK_ENABLE_OPUS OFF CACHE BOOL "" FORCE)

# borealis: no network services (no HTTP, Discord or Sentry back ends). The
# HTTP, WebSocket and update APIs build with their "no back end" sources and
# fail at run time.
set(BOREALIS_HTTP_BACKEND none CACHE STRING "" FORCE)
set(BOREALIS_ENABLE_DISCORD OFF CACHE BOOL "" FORCE)
set(BOREALIS_ENABLE_SENTRY OFF CACHE BOOL "" FORCE)
set(BOREALIS_BUILD_TESTS OFF CACHE BOOL "" FORCE)

# HEN_DEV: a development build. It adds the test options of
# hen/platform/hen_dev.c (timed runs, cold caches, A/B switches) and aurora's
# frame and load statistics and test screenshots (AURORA_HEN_DEV). OFF, the
# release build, compiles none of it.
option(HEN_DEV "Development build: test options, statistics, test screenshots" OFF)
set(AURORA_HEN_DEV ${HEN_DEV} CACHE BOOL "" FORCE)
# HEN_CHAIN_DIR: optional, development builds only. A built checkout of a
# chained test launcher library (include/hen_chain.h, lib/libhen_chain.a) that
# lets the computer that sent the program say what runs next. It is not part
# of this repository; left empty, the program builds without it.
set(HEN_CHAIN_DIR "" CACHE PATH "Chained test launcher library (optional, development builds)")
set(HEN_CHAIN OFF)
if(HEN_DEV AND HEN_CHAIN_DIR)
	if(NOT EXISTS "${HEN_CHAIN_DIR}/include/hen_chain.h" OR NOT EXISTS "${HEN_CHAIN_DIR}/lib/libhen_chain.a")
		message(FATAL_ERROR "HEN_CHAIN_DIR: no built library in ${HEN_CHAIN_DIR}")
	endif()
	set(HEN_CHAIN ON)
endif()
message(STATUS "hen: HEN_DEV ${HEN_DEV}, chained test launcher ${HEN_CHAIN}")

# A hook is an ordinary call that may clobber caller-saved registers: no IPA register allocation (GCC would keep
# values across a call it knows leaves them alone; Twilit Essentials hooks dMenu_Collect2D_c::getItemTag). A
# single-caller function stays out of line so a hook can find it. Before aurora and the game: they get it too.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
	add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:-fno-ipa-ra>" "$<$<COMPILE_LANGUAGE:C,CXX>:-fno-inline-functions-called-once>")
endif()

include(${CMAKE_CURRENT_LIST_DIR}/HenDeps.cmake)

# Headers newlib and libounce lack (dlfcn.h), for every target in the build
include_directories(${CMAKE_CURRENT_LIST_DIR}/../platform/include)

# The .nro: Dusklight's res/ in romfs (SDL's base path on Switch is romfs:/),
# and its icon as the 256x256 JPEG hbmenu wants (made with macOS's sips).
function(hen_dusklight_nro target)
	target_link_libraries(${target} PRIVATE hen_platform kaihen)  # kaihen: code memory for mods (hen_kaihen.c)
	target_sources(${target} PRIVATE ${HEN_PLATFORM_DIR}/hen_app.c)  # romfs, sockets, log, exit
	if(HEN_DEV)
		target_sources(${target} PRIVATE ${HEN_PLATFORM_DIR}/hen_dev.c)  # test options
		set_source_files_properties(${HEN_PLATFORM_DIR}/hen_app.c PROPERTIES COMPILE_DEFINITIONS "HEN_DEV=1")
		if(HEN_CHAIN)
			set_source_files_properties(${HEN_PLATFORM_DIR}/hen_dev.c PROPERTIES
				COMPILE_DEFINITIONS "HEN_DEV=1;HEN_CHAIN=1" INCLUDE_DIRECTORIES "${HEN_CHAIN_DIR}/include")
			target_link_libraries(${target} PRIVATE ${HEN_CHAIN_DIR}/lib/libhen_chain.a)
		else()
			set_source_files_properties(${HEN_PLATFORM_DIR}/hen_dev.c PROPERTIES COMPILE_DEFINITIONS "HEN_DEV=1;HEN_CHAIN=0")
		endif()
	else()
		set_source_files_properties(${HEN_PLATFORM_DIR}/hen_app.c PROPERTIES COMPILE_DEFINITIONS "HEN_DEV=0")
	endif()
	target_link_options(${target} PRIVATE -Wl,--wrap=main)  # exit diagnostics in hen_app.c
	set(_romfs ${CMAKE_CURRENT_BINARY_DIR}/romfs)
	file(MAKE_DIRECTORY ${_romfs})
	add_custom_command(TARGET ${target} POST_BUILD
		COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/res ${_romfs}/res
		COMMENT "Staging romfs")
	set(_icon_args)
	set(_icon ${CMAKE_CURRENT_BINARY_DIR}/icon.jpg)
	find_program(HEN_SIPS sips)
	find_program(HEN_MAGICK NAMES magick convert)  # Linux / WSL: ImageMagick
	if(HEN_SIPS)
		execute_process(COMMAND ${HEN_SIPS} -s format jpeg -z 256 256 ${CMAKE_SOURCE_DIR}/res/icon.png --out ${_icon}
			OUTPUT_QUIET RESULT_VARIABLE _icon_result)
	elseif(HEN_MAGICK)
		execute_process(COMMAND ${HEN_MAGICK} ${CMAKE_SOURCE_DIR}/res/icon.png -resize 256x256! -background black
			-flatten -quality 92 ${_icon} OUTPUT_QUIET RESULT_VARIABLE _icon_result)
	else()
		set(_icon_result 1)
	endif()
	if(_icon_result EQUAL 0)
		set(_icon_args ICON ${_icon})
	else()
		message(WARNING "Dusklight NRO: no sips or ImageMagick, the NRO gets no icon")
	endif()
	# Port build number on the app version (commits since the v2.0.3-switch2-1 tag), so hbmenu shows which build runs.
	nx_generate_nacp(${target}.nacp NAME "Dusklight (Switch 2 port)" AUTHOR "wowilookgood"
		VERSION "${BOREALIS_APP_SHORT_VERSION}-s2.${BOREALIS_APP_VERSION_TWEAK}")
	nx_create_nro(${target} NACP ${target}.nacp ${_icon_args} ROMFS ${_romfs})
endfunction()

# Native mods (after the dusklight target exists): the exported surface, the symbol manifest in romfs, and the
# sources only this port builds. Called from the top-level CMakeLists.
function(hen_dusklight_mods target)
	include(${CMAKE_SOURCE_DIR}/hen/cmake/ModAbiExports.cmake)
	include(${CMAKE_SOURCE_DIR}/hen/cmake/LinuxStreams.cmake)
	include(${CMAKE_SOURCE_DIR}/hen/cmake/SymbolManifestSwitch.cmake)
	aleks2_linux_streams(${target})
	hen_symbol_manifest(${target})
	hen_hook_friendly_flags(${target})
endfunction()

# funchook's OS layer on Switch 2: kaiHEN code memory (hen/platform/hen_kaihen.c) instead of mmap/mprotect.
function(hen_funchook_os_layer)
	set(_sw_src ${CMAKE_SOURCE_DIR}/platforms/switch/source)
	# FetchContent patches funchook once; run the (idempotent) patch again so an older build tree is fixed.
	execute_process(COMMAND "${CMAKE_COMMAND}" "-DSOURCE_DIR=${funchook_SOURCE_DIR}"
		-P "${CMAKE_SOURCE_DIR}/cmake/PatchFunchook.cmake" RESULT_VARIABLE _fh_patch_result)
	file(READ "${funchook_SOURCE_DIR}/src/funchook.c" _fh_patched)
	if(NOT _fh_patch_result EQUAL 0 OR NOT _fh_patched MATCHES "funchook_switch_writable")
		message(FATAL_ERROR "funchook.c lacks the code-arena patch (cmake/PatchFunchook.cmake)")
	endif()
	get_target_property(_fh_sources funchook-static SOURCES)
	list(FILTER _fh_sources EXCLUDE REGEX "_unix\.c$")  # v1.1.3 funchook_unix.c, newer os_unix.c
	list(APPEND _fh_sources "${_sw_src}/funchook_os_switch.c" "${_sw_src}/code_arena.c"
		"${_sw_src}/funchook_arena_glue.c" "${_sw_src}/code_patch_switch.c")
	set_target_properties(funchook-static PROPERTIES SOURCES "${_fh_sources}")
	target_include_directories(funchook-static PRIVATE "${funchook_SOURCE_DIR}/src" "${funchook_BINARY_DIR}/src"
		"${_sw_src}" ${HEN_PLATFORM_DIR}/include)
	target_link_libraries(funchook-static PRIVATE nx)
	foreach(_prop IN ITEMS LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
		get_target_property(_libs funchook-static ${_prop})
		if(_libs AND NOT _libs MATCHES "-NOTFOUND$")
			list(FILTER _libs EXCLUDE REGEX "^(-l)?dl$|:dl>$")  # newlib has no libdl
			set_target_properties(funchook-static PROPERTIES ${_prop} "${_libs}")
		endif()
	endforeach()
endfunction()

# Hook-friendly code generation for the game (not the whole of upstream's -fno-inline set: that costs frames on
# Tegra). The clone passes would leave a hook on a function nothing calls; see MODS-PORT-PLAN.md 2b.
function(hen_hook_friendly_flags target)
	if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
		return()
	endif()
	set(_opts $<$<COMPILE_LANGUAGE:CXX>:-fno-partial-inlining> $<$<COMPILE_LANGUAGE:CXX>:-fno-ipa-sra>
		$<$<COMPILE_LANGUAGE:CXX>:-fno-ipa-cp> $<$<COMPILE_LANGUAGE:CXX>:-fno-ipa-cp-clone>)
	target_compile_options(${target} PRIVATE ${_opts})
	foreach(_lib IN LISTS JSYSTEM_LIBRARIES)
		target_compile_options(${_lib} PRIVATE ${_opts})
	endforeach()
	# Link's own file: nothing inlined (almost every gameplay mod hooks daAlink_c).
	set_source_files_properties(src/d/actor/d_a_alink.cpp TARGET_DIRECTORY ${target} PROPERTIES COMPILE_OPTIONS
		"-fno-inline;-fno-inline-functions;-fno-inline-small-functions;-fno-inline-functions-called-once;-fno-early-inlining")
endfunction()
