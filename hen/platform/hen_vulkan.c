// Dawn's Switch platform reaches a statically linked Vulkan driver through the
// ICD entry point vk_icdGetInstanceProcAddr (src/dawn/native/vulkan/
// VulkanFunctions.cpp). This file answers it as __wrap_vk_icdGetInstanceProcAddr
// (-Wl,--wrap in CMakeLists.txt), through the loader-style vkGetInstanceProcAddr:
// OunceVK from 20261123 defines vk_icdGetInstanceProcAddr itself, in the same
// archive member as vkGetInstanceProcAddr, so a definition here would clash.
//
// The instance and device create/destroy calls are logged and tracked: the HEN
// loader runs the next app (hbmenu) in the same process, and a Vulkan instance
// left open keeps the GPU's device files open, so the next app finds no GPU
// (black screen after quitting Dusklight: Dawn destroyed its device but never
// its instance). hen_vulkan_destroy_leftovers() closes what is still open.
#define VK_USE_PLATFORM_VI_NN
#include <vulkan/vulkan.h>

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#if HEN_DEV
#include <time.h>
#endif

static PFN_vkCreateInstance s_createInstance;
static PFN_vkDestroyInstance s_destroyInstance;
static PFN_vkCreateDevice s_createDevice;
static PFN_vkDestroyDevice s_destroyDevice;
static PFN_vkGetDeviceProcAddr s_getDeviceProcAddr;
static PFN_vkCreateSwapchainKHR s_createSwapchain;
static PFN_vkDestroySwapchainKHR s_destroySwapchain;
static PFN_vkCreateViSurfaceNN s_createViSurface;
static PFN_vkDestroySurfaceKHR s_destroySurface;
static int s_swapchains, s_surfaces;

#if HEN_DEV
// Development builds: driver compile times, printed every 8 pipelines: what
// Dawn's pipeline creation spends inside the driver, as opposed to Tint and
// Dawn itself.
static PFN_vkCreateGraphicsPipelines s_createGraphicsPipelines;
static PFN_vkCreateShaderModule s_createShaderModule;
static _Atomic unsigned long long s_pipeNs, s_pipeMaxNs, s_pipeCount, s_smNs, s_smCount, s_smBytes;

static unsigned long long now_ns(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (unsigned long long) ts.tv_sec * 1000000000ull + ts.tv_nsec;
}

static VKAPI_ATTR VkResult VKAPI_CALL hen_vkCreateGraphicsPipelines(VkDevice device, VkPipelineCache cache, uint32_t count,
                                                                    const VkGraphicsPipelineCreateInfo* infos,
                                                                    const VkAllocationCallbacks* alloc, VkPipeline* out) {
	const unsigned long long t0 = now_ns();
	const VkResult r = s_createGraphicsPipelines(device, cache, count, infos, alloc, out);
	const unsigned long long ns = now_ns() - t0;
	unsigned long long max = atomic_load(&s_pipeMaxNs);
	while (ns > max && !atomic_compare_exchange_weak(&s_pipeMaxNs, &max, ns)) {
	}
	atomic_fetch_add(&s_pipeNs, ns);
	if ((atomic_fetch_add(&s_pipeCount, count) + count) % 8 == 0) {
		const unsigned long long n = atomic_exchange(&s_pipeCount, 0), total = atomic_exchange(&s_pipeNs, 0),
		                         maxNs = atomic_exchange(&s_pipeMaxNs, 0), sm = atomic_exchange(&s_smCount, 0),
		                         smNs = atomic_exchange(&s_smNs, 0), smBytes = atomic_exchange(&s_smBytes, 0);
		printf("hen: driver: %llu vkCreateGraphicsPipelines avg %.1f ms (max %.1f ms); %llu vkCreateShaderModule avg "
		       "%.2f ms, %.1f KB SPIR-V avg\n",
		       n, n ? total / 1e6 / n : 0.0, maxNs / 1e6, sm, sm ? smNs / 1e6 / sm : 0.0,
		       sm ? smBytes / 1024.0 / sm : 0.0);
	}
	return r;
}

static VKAPI_ATTR VkResult VKAPI_CALL hen_vkCreateShaderModule(VkDevice device, const VkShaderModuleCreateInfo* info,
                                                               const VkAllocationCallbacks* alloc, VkShaderModule* out) {
	const unsigned long long t0 = now_ns();
	const VkResult r = s_createShaderModule(device, info, alloc, out);
	atomic_fetch_add(&s_smNs, now_ns() - t0);
	atomic_fetch_add(&s_smCount, 1);
	atomic_fetch_add(&s_smBytes, info->codeSize);
	return r;
}
#endif

static VKAPI_ATTR VkResult VKAPI_CALL hen_vkCreateSwapchainKHR(VkDevice device, const VkSwapchainCreateInfoKHR* info,
                                                               const VkAllocationCallbacks* alloc, VkSwapchainKHR* out) {
	const VkResult r = s_createSwapchain(device, info, alloc, out);
	if (r == VK_SUCCESS) {
		printf("hen: vkCreateSwapchainKHR %ux%u, %u images (%d open)\n", info->imageExtent.width,
		       info->imageExtent.height, info->minImageCount, ++s_swapchains);
	}
	return r;
}

static VKAPI_ATTR void VKAPI_CALL hen_vkDestroySwapchainKHR(VkDevice device, VkSwapchainKHR swapchain,
                                                            const VkAllocationCallbacks* alloc) {
	if (swapchain != VK_NULL_HANDLE) {
		printf("hen: vkDestroySwapchainKHR (%d open)\n", --s_swapchains);
	}
	s_destroySwapchain(device, swapchain, alloc);
}

static VKAPI_ATTR VkResult VKAPI_CALL hen_vkCreateViSurfaceNN(VkInstance instance, const VkViSurfaceCreateInfoNN* info,
                                                              const VkAllocationCallbacks* alloc, VkSurfaceKHR* out) {
	const VkResult r = s_createViSurface(instance, info, alloc, out);
	if (r == VK_SUCCESS) {
		printf("hen: vkCreateViSurfaceNN (%d open)\n", ++s_surfaces);
	}
	return r;
}

static VKAPI_ATTR void VKAPI_CALL hen_vkDestroySurfaceKHR(VkInstance instance, VkSurfaceKHR surface,
                                                          const VkAllocationCallbacks* alloc) {
	if (surface != VK_NULL_HANDLE) {
		printf("hen: vkDestroySurfaceKHR (%d open)\n", --s_surfaces);
	}
	s_destroySurface(instance, surface, alloc);
}
static int s_instances, s_devices;
#define HEN_MAX_VK_OBJECTS 4
static VkInstance s_openInstances[HEN_MAX_VK_OBJECTS];
static VkDevice s_openDevices[HEN_MAX_VK_OBJECTS];

static void track(void** list, void* handle, int add) {
	for (int i = 0; i < HEN_MAX_VK_OBJECTS; i++) {
		if (add ? list[i] == NULL : list[i] == handle) {
			list[i] = add ? handle : NULL;
			return;
		}
	}
}

static VKAPI_ATTR VkResult VKAPI_CALL hen_vkCreateInstance(const VkInstanceCreateInfo* info,
                                                           const VkAllocationCallbacks* alloc, VkInstance* out) {
	const VkResult r = s_createInstance(info, alloc, out);
	if (r == VK_SUCCESS) {
		track((void**) s_openInstances, (void*) *out, 1);
		printf("hen: vkCreateInstance (%d open)\n", ++s_instances);
	}
	return r;
}

static VKAPI_ATTR void VKAPI_CALL hen_vkDestroyInstance(VkInstance instance, const VkAllocationCallbacks* alloc) {
	if (instance != VK_NULL_HANDLE) {
		track((void**) s_openInstances, (void*) instance, 0);
		printf("hen: vkDestroyInstance (%d open)\n", --s_instances);
	}
	s_destroyInstance(instance, alloc);
}

static VKAPI_ATTR VkResult VKAPI_CALL hen_vkCreateDevice(VkPhysicalDevice physical, const VkDeviceCreateInfo* info,
                                                         const VkAllocationCallbacks* alloc, VkDevice* out) {
	const VkResult r = s_createDevice(physical, info, alloc, out);
	if (r == VK_SUCCESS) {
		track((void**) s_openDevices, (void*) *out, 1);
		printf("hen: vkCreateDevice (%d open)\n", ++s_devices);
	}
	return r;
}

static VKAPI_ATTR void VKAPI_CALL hen_vkDestroyDevice(VkDevice device, const VkAllocationCallbacks* alloc) {
	if (device != VK_NULL_HANDLE) {
		track((void**) s_openDevices, (void*) device, 0);
		printf("hen: vkDestroyDevice (%d open)\n", --s_devices);
	}
	s_destroyDevice(device, alloc);
}

static PFN_vkVoidFunction wrap(const char* name, PFN_vkVoidFunction real);
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL __wrap_vk_icdGetInstanceProcAddr(VkInstance instance, const char* name);

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL hen_vkGetDeviceProcAddr(VkDevice device, const char* name) {
	return wrap(name, s_getDeviceProcAddr(device, name));
}

// Returns our wrapper for the functions we log (remembering the real one), the
// real function otherwise.
static PFN_vkVoidFunction wrap(const char* name, PFN_vkVoidFunction real) {
	if (real == NULL || name == NULL) {
		return real;
	}
	if (strcmp(name, "vkCreateInstance") == 0) {
		s_createInstance = (PFN_vkCreateInstance) real;
		return (PFN_vkVoidFunction) hen_vkCreateInstance;
	}
	if (strcmp(name, "vkDestroyInstance") == 0) {
		s_destroyInstance = (PFN_vkDestroyInstance) real;
		return (PFN_vkVoidFunction) hen_vkDestroyInstance;
	}
	if (strcmp(name, "vkCreateDevice") == 0) {
		s_createDevice = (PFN_vkCreateDevice) real;
		return (PFN_vkVoidFunction) hen_vkCreateDevice;
	}
	if (strcmp(name, "vkDestroyDevice") == 0) {
		s_destroyDevice = (PFN_vkDestroyDevice) real;
		return (PFN_vkVoidFunction) hen_vkDestroyDevice;
	}
	if (strcmp(name, "vkCreateSwapchainKHR") == 0) {
		s_createSwapchain = (PFN_vkCreateSwapchainKHR) real;
		return (PFN_vkVoidFunction) hen_vkCreateSwapchainKHR;
	}
	if (strcmp(name, "vkDestroySwapchainKHR") == 0) {
		s_destroySwapchain = (PFN_vkDestroySwapchainKHR) real;
		return (PFN_vkVoidFunction) hen_vkDestroySwapchainKHR;
	}
	if (strcmp(name, "vkCreateViSurfaceNN") == 0) {
		s_createViSurface = (PFN_vkCreateViSurfaceNN) real;
		return (PFN_vkVoidFunction) hen_vkCreateViSurfaceNN;
	}
	if (strcmp(name, "vkDestroySurfaceKHR") == 0) {
		s_destroySurface = (PFN_vkDestroySurfaceKHR) real;
		return (PFN_vkVoidFunction) hen_vkDestroySurfaceKHR;
	}
#if HEN_DEV
	if (strcmp(name, "vkCreateGraphicsPipelines") == 0) {
		s_createGraphicsPipelines = (PFN_vkCreateGraphicsPipelines) real;
		return (PFN_vkVoidFunction) hen_vkCreateGraphicsPipelines;
	}
	if (strcmp(name, "vkCreateShaderModule") == 0) {
		s_createShaderModule = (PFN_vkCreateShaderModule) real;
		return (PFN_vkVoidFunction) hen_vkCreateShaderModule;
	}
#endif
	if (strcmp(name, "vkGetInstanceProcAddr") == 0) {
		return (PFN_vkVoidFunction) __wrap_vk_icdGetInstanceProcAddr;  // keep later lookups coming through here
	}
	if (strcmp(name, "vkGetDeviceProcAddr") == 0) {
		s_getDeviceProcAddr = (PFN_vkGetDeviceProcAddr) real;
		return (PFN_vkVoidFunction) hen_vkGetDeviceProcAddr;
	}
	return real;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL __wrap_vk_icdGetInstanceProcAddr(VkInstance instance, const char* name) {
	return wrap(name, vkGetInstanceProcAddr(instance, name));
}

// Instances and devices still open (for the exit report in hen_app.c).
void hen_vulkan_open_counts(int* instances, int* devices) {
	*instances = s_instances;
	*devices = s_devices;
	printf("hen: Vulkan swapchains open %d, surfaces open %d\n", s_swapchains, s_surfaces);
}

// Destroys the Vulkan devices and instances the app left open (after main has
// returned: nothing uses them any more). Devices first, after the GPU is idle.
void hen_vulkan_destroy_leftovers(void) {
	for (int i = 0; i < HEN_MAX_VK_OBJECTS; i++) {
		VkDevice device = s_openDevices[i];
		if (device != VK_NULL_HANDLE && s_getDeviceProcAddr != NULL) {
			PFN_vkDeviceWaitIdle waitIdle = (PFN_vkDeviceWaitIdle) s_getDeviceProcAddr(device, "vkDeviceWaitIdle");
			if (waitIdle != NULL) {
				waitIdle(device);
			}
			printf("hen: destroying a Vulkan device left open\n");
			hen_vkDestroyDevice(device, NULL);
		}
	}
	for (int i = 0; i < HEN_MAX_VK_OBJECTS; i++) {
		if (s_openInstances[i] != VK_NULL_HANDLE && s_destroyInstance != NULL) {
			printf("hen: destroying a Vulkan instance left open\n");
			hen_vkDestroyInstance(s_openInstances[i], NULL);
		}
	}
}
