# hen_platform: what Switch 2 homebrew (libounce, OunceVK) lacks for Dawn,
# aurora and their dependencies. An object library, so its definitions reach
# the executable whatever the link order (Dawn and libounce come after it).
add_library(hen_platform OBJECT hen_cond.c hen_crash.c hen_file_defer.c hen_fs.c hen_kaihen.c hen_malloc_lock.c hen_mod_release.c hen_pipe.c hen_posix.c
	hen_thread.c hen_vulkan.c)
target_include_directories(hen_platform PRIVATE include)
target_compile_definitions(hen_platform PRIVATE HEN_DEV=$<BOOL:${HEN_DEV}>)  # development builds: hen_vulkan.c times the driver
target_link_options(hen_platform INTERFACE -Wl,--wrap=poll -Wl,--wrap=__syscall_thread_create -Wl,--wrap=rename
	# hen_cond.c: leftover threads and condition variables
	-Wl,--wrap=__syscall_cond_signal -Wl,--wrap=__syscall_cond_wait
	# hen_file_defer.c: the driver's shader cache file is written on a thread
	-Wl,--wrap=fopen -Wl,--wrap=fseek -Wl,--wrap=ftell -Wl,--wrap=fread -Wl,--wrap=fwrite -Wl,--wrap=fflush
	-Wl,--wrap=fclose
	# hen_vulkan.c: Dawn's Vulkan entry point (OunceVK 20261123+ defines one too)
	-Wl,--wrap=vk_icdGetInstanceProcAddr)
