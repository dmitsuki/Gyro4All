// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 gfgerard and the Gyro4All contributors
// Additional permissions under GNU GPL version 3 section 7: see COPYING.md

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vk_layer.h>
#include <vulkan/vulkan.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <memory>
#include <mutex>
#include <string>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "overlay_shm.h"
#include "vk_renderer.hpp"

namespace {

inline void* dispatch_key(const void* handle) {
    return handle ? *reinterpret_cast<void* const*>(handle) : nullptr;
}

bool env_non_empty(const char* name) {
    const char* v = std::getenv(name);
    return v != nullptr && v[0] != '\0';
}

bool is_overlay_active_env() {
    return env_non_empty("WINEPREFIX") || env_non_empty("WINELOADER") ||
           env_non_empty("STEAM_COMPAT_DATA_PATH") || env_non_empty("GYRO4ALL_OVERLAY");
}

uint64_t monotonic_ms() {
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return uint64_t(ts.tv_sec) * 1000ull + uint64_t(ts.tv_nsec) / 1'000'000ull;
}

bool starts_with(const std::string& s, const char* prefix) {
    const size_t n = std::strlen(prefix);
    return s.size() >= n && s.compare(0, n, prefix) == 0;
}

bool ends_with(const std::string& s, const char* suffix) {
    const size_t n = std::strlen(suffix);
    return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}

bool iequals(const std::string& s, const char* target) {
    const size_t n = std::strlen(target);
    if (s.size() != n) return false;
    for (size_t i = 0; i < n; ++i) {
        if (std::tolower(static_cast<unsigned char>(s[i])) !=
            std::tolower(static_cast<unsigned char>(target[i]))) {
            return false;
        }
    }
    return true;
}

bool is_shm_basename(const std::string& name) {
    if (!ends_with(name, G4A_SHM_SUFFIX)) return false;
    return starts_with(name, G4A_SHM_PREFIX) || starts_with(name, "." G4A_SHM_PREFIX);
}

// -----------------------------------------------------------------------------
// Same-process SHM discovery via /proc/self/maps
// -----------------------------------------------------------------------------

std::mutex g_shm_mutex;
std::atomic<G4aShmRegion*> g_shm{nullptr};
std::atomic<uint64_t> g_last_scan_ms{0};

__attribute__((destructor)) void unmap_shm_on_exit() {
    std::lock_guard<std::mutex> lock(g_shm_mutex);
    G4aShmRegion* region = g_shm.exchange(nullptr, std::memory_order_acq_rel);
    if (region) {
        munmap(region, sizeof(G4aShmRegion));
    }
}

bool try_map_shm(const std::string& path) {
    const int fd = open(path.c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0) return false;

    struct stat st{};
    const bool ok_stat = (fstat(fd, &st) == 0) && S_ISREG(st.st_mode) &&
                         st.st_size >= static_cast<off_t>(sizeof(G4aShmRegion));
    if (!ok_stat) {
        close(fd);
        return false;
    }

    void* addr = mmap(nullptr, sizeof(G4aShmRegion), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (addr == MAP_FAILED) return false;

    auto* region = static_cast<G4aShmRegion*>(addr);
    const uint32_t magic = g4a_shm::load_acquire(&region->header.magic);
    const uint32_t version = g4a_shm::load_acquire(&region->header.version);
    if (magic != G4A_SHM_MAGIC || version != G4A_SHM_VERSION) {
        munmap(addr, sizeof(G4aShmRegion));
        return false;
    }

    std::lock_guard<std::mutex> lock(g_shm_mutex);
    if (g_shm.load(std::memory_order_relaxed) != nullptr) {
        munmap(addr, sizeof(G4aShmRegion));
        return true;
    }
    g_shm.store(region, std::memory_order_release);
    return true;
}

G4aShmRegion* discover_shm(bool force) {
    if (G4aShmRegion* existing = g_shm.load(std::memory_order_acquire)) {
        return existing;
    }

    const uint64_t now = monotonic_ms();
    uint64_t prev = g_last_scan_ms.load(std::memory_order_relaxed);
    if (!force && prev != 0 && (now - prev) < 500ull) {
        return nullptr;
    }
    if (!g_last_scan_ms.compare_exchange_strong(prev, now, std::memory_order_acq_rel, std::memory_order_relaxed)) {
        if (!force) return g_shm.load(std::memory_order_acquire);
    }

    FILE* fp = std::fopen("/proc/self/maps", "r");
    if (!fp) return nullptr;

    std::vector<std::string> direct_paths;
    std::unordered_set<std::string> seen_direct;
    std::vector<std::string> dll_dirs;
    std::unordered_set<std::string> seen_dirs;

    char line[4096];
    while (std::fgets(line, sizeof(line), fp)) {
        size_t len = std::strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) {
            line[--len] = '\0';
        }
        // Skip first 5 columns: addr perms offset dev inode
        char* p = line;
        int col = 0;
        while (*p && col < 5) {
            while (*p && (*p == ' ' || *p == '\t')) ++p;
            if (!*p) break;
            while (*p && *p != ' ' && *p != '\t') ++p;
            ++col;
        }
        while (*p && (*p == ' ' || *p == '\t')) ++p;
        if (!*p || *p != '/') continue;

        std::string path(p);
        if (ends_with(path, " (deleted)")) continue;

        const size_t slash = path.rfind('/');
        if (slash == std::string::npos) continue;
        const std::string base = path.substr(slash + 1);

        if (is_shm_basename(base)) {
            if (seen_direct.insert(path).second) direct_paths.push_back(std::move(path));
        } else if (iequals(base, "gyrolib.dll")) {
            std::string dir = path.substr(0, slash);
            if (!dir.empty() && seen_dirs.insert(dir).second) dll_dirs.push_back(std::move(dir));
        }
    }
    std::fclose(fp);

    for (const std::string& path : direct_paths) {
        if (try_map_shm(path)) return g_shm.load(std::memory_order_acquire);
    }

    for (const std::string& dir : dll_dirs) {
        DIR* dp = opendir(dir.c_str());
        if (!dp) continue;
        while (struct dirent* ent = readdir(dp)) {
            const std::string name(ent->d_name);
            if (!is_shm_basename(name)) continue;
            const std::string full = dir + "/" + name;
            if (seen_direct.count(full)) continue;
            if (try_map_shm(full)) {
                closedir(dp);
                return g_shm.load(std::memory_order_acquire);
            }
        }
        closedir(dp);
    }

    return g_shm.load(std::memory_order_acquire);
}

// -----------------------------------------------------------------------------
// Instance and device dispatch tracking
// -----------------------------------------------------------------------------

struct InstanceData {
    VkInstance instance = VK_NULL_HANDLE;
    bool passthrough = true;
    PFN_vkGetInstanceProcAddr next_gipa = nullptr;
    PFN_vkDestroyInstance next_destroy_instance = nullptr;
    PFN_vkCreateDevice next_create_device = nullptr;
    PFN_vkGetPhysicalDeviceQueueFamilyProperties next_queue_family_props = nullptr;
    PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR next_surface_caps = nullptr;
};

struct SwapchainData {
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkColorSpaceKHR color_space = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    uint32_t width = 0;
    uint32_t height = 0;
    bool concurrent = false;
    bool input_attachment = false;
    std::vector<VkImage> images;
};

struct DeviceData {
    std::shared_ptr<InstanceData> inst;
    VkPhysicalDevice physical_device = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    bool passthrough = true;

    PFN_vkGetDeviceProcAddr next_gdpa = nullptr;
    PFN_vkDestroyDevice next_destroy_device = nullptr;
    PFN_vkGetDeviceQueue next_get_device_queue = nullptr;
    PFN_vkGetDeviceQueue2 next_get_device_queue2 = nullptr;
    PFN_vkCreateSwapchainKHR next_create_swapchain = nullptr;
    PFN_vkDestroySwapchainKHR next_destroy_swapchain = nullptr;
    PFN_vkGetSwapchainImagesKHR next_get_swapchain_images = nullptr;
    PFN_vkQueuePresentKHR next_queue_present = nullptr;
    PFN_vkQueueSubmit next_queue_submit = nullptr;
    PFN_vkQueueSubmit2 next_queue_submit2 = nullptr;
    PFN_vkQueueSubmit2KHR next_queue_submit2_khr = nullptr;
    PFN_vkQueueBindSparse next_queue_bind_sparse = nullptr;
    PFN_vkQueueWaitIdle next_queue_wait_idle = nullptr;
    PFN_vkDeviceWaitIdle next_device_wait_idle = nullptr;

    std::vector<VkQueueFlags> queue_family_flags;

    std::mutex data_mutex;
    std::mutex queue_lock;
    std::unordered_map<VkQueue, uint32_t> queue_families;
    std::unordered_map<VkSwapchainKHR, SwapchainData> swapchains;
    VkQueue graphics_queue = VK_NULL_HANDLE;
    uint32_t graphics_queue_family = 0;
    std::atomic<bool> has_graphics_queue{false};
    std::atomic<bool> serialize_graphics_queue{false};

    std::unique_ptr<g4a_vk::VkRenderer> renderer;

    bool is_graphics_family(uint32_t family) const {
        return family < queue_family_flags.size() && (queue_family_flags[family] & VK_QUEUE_GRAPHICS_BIT) != 0;
    }
};

std::mutex g_dispatch_mutex;
std::unordered_map<void*, std::shared_ptr<InstanceData>> g_instances;
std::unordered_map<void*, std::shared_ptr<DeviceData>> g_devices;

std::shared_ptr<InstanceData> get_instance(const void* handle) {
    void* key = dispatch_key(handle);
    if (!key) return nullptr;
    std::lock_guard<std::mutex> lock(g_dispatch_mutex);
    auto it = g_instances.find(key);
    return it != g_instances.end() ? it->second : nullptr;
}

std::shared_ptr<DeviceData> get_device(const void* handle) {
    void* key = dispatch_key(handle);
    if (!key) return nullptr;
    std::lock_guard<std::mutex> lock(g_dispatch_mutex);
    auto it = g_devices.find(key);
    return it != g_devices.end() ? it->second : nullptr;
}

VkLayerInstanceCreateInfo* find_instance_link(const VkInstanceCreateInfo* ci) {
    auto* p = const_cast<VkLayerInstanceCreateInfo*>(
        reinterpret_cast<const VkLayerInstanceCreateInfo*>(ci ? ci->pNext : nullptr));
    while (p) {
        if (p->sType == VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO && p->function == VK_LAYER_LINK_INFO) {
            return p;
        }
        p = const_cast<VkLayerInstanceCreateInfo*>(reinterpret_cast<const VkLayerInstanceCreateInfo*>(p->pNext));
    }
    return nullptr;
}

VkLayerDeviceCreateInfo* find_device_link(const VkDeviceCreateInfo* ci) {
    auto* p =
        const_cast<VkLayerDeviceCreateInfo*>(reinterpret_cast<const VkLayerDeviceCreateInfo*>(ci ? ci->pNext : nullptr));
    while (p) {
        if (p->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO && p->function == VK_LAYER_LINK_INFO) {
            return p;
        }
        p = const_cast<VkLayerDeviceCreateInfo*>(reinterpret_cast<const VkLayerDeviceCreateInfo*>(p->pNext));
    }
    return nullptr;
}

void lock_device_queue(void* user, VkQueue /*queue*/, bool lock) {
    auto* dev = static_cast<DeviceData*>(user);
    if (lock) {
        dev->queue_lock.lock();
    } else {
        dev->queue_lock.unlock();
    }
}

bool should_lock_queue(const DeviceData& dev, VkQueue queue) {
    if (!dev.serialize_graphics_queue.load(std::memory_order_acquire)) return false;
    return dev.has_graphics_queue.load(std::memory_order_acquire) && queue == dev.graphics_queue;
}

void record_queue(DeviceData& dev, uint32_t family, VkQueue queue) {
    if (!queue) return;
    const bool is_gfx = dev.is_graphics_family(family);
    if (!is_gfx) {
        dev.serialize_graphics_queue.store(true, std::memory_order_release);
    }
    std::lock_guard<std::mutex> lock(dev.data_mutex);
    dev.queue_families[queue] = family;
    if (is_gfx && dev.graphics_queue == VK_NULL_HANDLE) {
        dev.graphics_queue = queue;
        dev.graphics_queue_family = family;
        dev.has_graphics_queue.store(true, std::memory_order_release);
    }
}

// -----------------------------------------------------------------------------
// Hooked Vulkan functions
// -----------------------------------------------------------------------------

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL hook_vkGetInstanceProcAddr(VkInstance instance, const char* pName);
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL hook_vkGetDeviceProcAddr(VkDevice device, const char* pName);

VKAPI_ATTR VkResult VKAPI_CALL hook_vkCreateInstance(const VkInstanceCreateInfo* pCreateInfo,
                                                     const VkAllocationCallbacks* pAllocator,
                                                     VkInstance* pInstance) {
    VkLayerInstanceCreateInfo* link_info = find_instance_link(pCreateInfo);
    if (!link_info || !link_info->u.pLayerInfo) return VK_ERROR_INITIALIZATION_FAILED;

    PFN_vkGetInstanceProcAddr next_gipa = link_info->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    link_info->u.pLayerInfo = link_info->u.pLayerInfo->pNext;
    if (!next_gipa) return VK_ERROR_INITIALIZATION_FAILED;

    auto next_create = reinterpret_cast<PFN_vkCreateInstance>(next_gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    if (!next_create) return VK_ERROR_INITIALIZATION_FAILED;

    const VkResult res = next_create(pCreateInfo, pAllocator, pInstance);
    if (res != VK_SUCCESS || !pInstance || !*pInstance) return res;

    auto data = std::make_shared<InstanceData>();
    data->instance = *pInstance;
    data->passthrough = !is_overlay_active_env();
    data->next_gipa = next_gipa;
    data->next_destroy_instance =
        reinterpret_cast<PFN_vkDestroyInstance>(next_gipa(*pInstance, "vkDestroyInstance"));
    data->next_create_device = reinterpret_cast<PFN_vkCreateDevice>(next_gipa(*pInstance, "vkCreateDevice"));
    if (!data->passthrough) {
        data->next_queue_family_props = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
            next_gipa(*pInstance, "vkGetPhysicalDeviceQueueFamilyProperties"));
        data->next_surface_caps = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR>(
            next_gipa(*pInstance, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR"));
    }

    std::lock_guard<std::mutex> lock(g_dispatch_mutex);
    g_instances[dispatch_key(*pInstance)] = std::move(data);
    return res;
}

VKAPI_ATTR void VKAPI_CALL hook_vkDestroyInstance(VkInstance instance, const VkAllocationCallbacks* pAllocator) {
    if (!instance) return;
    std::shared_ptr<InstanceData> data;
    {
        std::lock_guard<std::mutex> lock(g_dispatch_mutex);
        auto it = g_instances.find(dispatch_key(instance));
        if (it != g_instances.end()) {
            data = std::move(it->second);
            g_instances.erase(it);
        }
    }
    if (data && data->next_destroy_instance) {
        data->next_destroy_instance(instance, pAllocator);
    }
}

VKAPI_ATTR VkResult VKAPI_CALL hook_vkCreateDevice(VkPhysicalDevice physicalDevice,
                                                   const VkDeviceCreateInfo* pCreateInfo,
                                                   const VkAllocationCallbacks* pAllocator,
                                                   VkDevice* pDevice) {
    VkLayerDeviceCreateInfo* link_info = find_device_link(pCreateInfo);
    if (!link_info || !link_info->u.pLayerInfo) return VK_ERROR_INITIALIZATION_FAILED;

    PFN_vkGetInstanceProcAddr next_gipa = link_info->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    PFN_vkGetDeviceProcAddr next_gdpa = link_info->u.pLayerInfo->pfnNextGetDeviceProcAddr;
    link_info->u.pLayerInfo = link_info->u.pLayerInfo->pNext;
    if (!next_gipa || !next_gdpa) return VK_ERROR_INITIALIZATION_FAILED;

    auto next_create = reinterpret_cast<PFN_vkCreateDevice>(next_gipa(VK_NULL_HANDLE, "vkCreateDevice"));
    if (!next_create) return VK_ERROR_INITIALIZATION_FAILED;

    const VkResult res = next_create(physicalDevice, pCreateInfo, pAllocator, pDevice);
    if (res != VK_SUCCESS || !pDevice || !*pDevice) return res;

    auto inst = get_instance(physicalDevice);
    auto dev = std::make_shared<DeviceData>();
    dev->inst = inst;
    dev->physical_device = physicalDevice;
    dev->device = *pDevice;
    dev->passthrough = !inst || inst->passthrough;
    dev->next_gdpa = next_gdpa;
    dev->next_destroy_device = reinterpret_cast<PFN_vkDestroyDevice>(next_gdpa(*pDevice, "vkDestroyDevice"));

    if (!dev->passthrough) {
        dev->next_get_device_queue = reinterpret_cast<PFN_vkGetDeviceQueue>(next_gdpa(*pDevice, "vkGetDeviceQueue"));
        dev->next_get_device_queue2 =
            reinterpret_cast<PFN_vkGetDeviceQueue2>(next_gdpa(*pDevice, "vkGetDeviceQueue2"));
        dev->next_create_swapchain =
            reinterpret_cast<PFN_vkCreateSwapchainKHR>(next_gdpa(*pDevice, "vkCreateSwapchainKHR"));
        dev->next_destroy_swapchain =
            reinterpret_cast<PFN_vkDestroySwapchainKHR>(next_gdpa(*pDevice, "vkDestroySwapchainKHR"));
        dev->next_get_swapchain_images =
            reinterpret_cast<PFN_vkGetSwapchainImagesKHR>(next_gdpa(*pDevice, "vkGetSwapchainImagesKHR"));
        dev->next_queue_present = reinterpret_cast<PFN_vkQueuePresentKHR>(next_gdpa(*pDevice, "vkQueuePresentKHR"));
        dev->next_queue_submit = reinterpret_cast<PFN_vkQueueSubmit>(next_gdpa(*pDevice, "vkQueueSubmit"));
        dev->next_queue_submit2 = reinterpret_cast<PFN_vkQueueSubmit2>(next_gdpa(*pDevice, "vkQueueSubmit2"));
        dev->next_queue_submit2_khr =
            reinterpret_cast<PFN_vkQueueSubmit2KHR>(next_gdpa(*pDevice, "vkQueueSubmit2KHR"));
        dev->next_queue_bind_sparse =
            reinterpret_cast<PFN_vkQueueBindSparse>(next_gdpa(*pDevice, "vkQueueBindSparse"));
        dev->next_queue_wait_idle = reinterpret_cast<PFN_vkQueueWaitIdle>(next_gdpa(*pDevice, "vkQueueWaitIdle"));
        dev->next_device_wait_idle = reinterpret_cast<PFN_vkDeviceWaitIdle>(next_gdpa(*pDevice, "vkDeviceWaitIdle"));

        if (inst && inst->next_queue_family_props) {
            uint32_t count = 0;
            inst->next_queue_family_props(physicalDevice, &count, nullptr);
            if (count > 0) {
                std::vector<VkQueueFamilyProperties> props(count);
                inst->next_queue_family_props(physicalDevice, &count, props.data());
                dev->queue_family_flags.reserve(count);
                for (const VkQueueFamilyProperties& prop : props) {
                    dev->queue_family_flags.push_back(prop.queueFlags);
                }
            }
        }
        dev->renderer = std::make_unique<g4a_vk::VkRenderer>();
    }

    std::lock_guard<std::mutex> lock(g_dispatch_mutex);
    g_devices[dispatch_key(*pDevice)] = std::move(dev);
    return res;
}

VKAPI_ATTR void VKAPI_CALL hook_vkDestroyDevice(VkDevice device, const VkAllocationCallbacks* pAllocator) {
    if (!device) return;
    std::shared_ptr<DeviceData> dev;
    {
        std::lock_guard<std::mutex> lock(g_dispatch_mutex);
        auto it = g_devices.find(dispatch_key(device));
        if (it != g_devices.end()) {
            dev = std::move(it->second);
            g_devices.erase(it);
        }
    }
    if (!dev) return;
    if (dev->renderer) {
        dev->renderer->on_device_destroyed();
        dev->renderer.reset();
    }
    if (dev->next_destroy_device) {
        dev->next_destroy_device(device, pAllocator);
    }
}

VKAPI_ATTR void VKAPI_CALL hook_vkGetDeviceQueue(VkDevice device, uint32_t queueFamilyIndex, uint32_t queueIndex,
                                                 VkQueue* pQueue) {
    auto dev = get_device(device);
    if (!dev || !dev->next_get_device_queue) return;
    dev->next_get_device_queue(device, queueFamilyIndex, queueIndex, pQueue);
    if (!dev->passthrough && pQueue && *pQueue) {
        record_queue(*dev, queueFamilyIndex, *pQueue);
    }
}

VKAPI_ATTR void VKAPI_CALL hook_vkGetDeviceQueue2(VkDevice device, const VkDeviceQueueInfo2* pQueueInfo,
                                                  VkQueue* pQueue) {
    auto dev = get_device(device);
    if (!dev || !dev->next_get_device_queue2) return;
    dev->next_get_device_queue2(device, pQueueInfo, pQueue);
    if (!dev->passthrough && pQueue && *pQueue && pQueueInfo) {
        record_queue(*dev, pQueueInfo->queueFamilyIndex, *pQueue);
    }
}

VKAPI_ATTR VkResult VKAPI_CALL hook_vkCreateSwapchainKHR(VkDevice device,
                                                         const VkSwapchainCreateInfoKHR* pCreateInfo,
                                                         const VkAllocationCallbacks* pAllocator,
                                                         VkSwapchainKHR* pSwapchain) {
    auto dev = get_device(device);
    if (!dev || !dev->next_create_swapchain) return VK_ERROR_INITIALIZATION_FAILED;
    if (dev->passthrough || !pCreateInfo) {
        return dev->next_create_swapchain(device, pCreateInfo, pAllocator, pSwapchain);
    }

    discover_shm(true);

    VkSwapchainCreateInfoKHR ci = *pCreateInfo;
    bool input_attachment = (ci.imageUsage & VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT) != 0;
    bool modified_usage = false;

    if (dev->inst && dev->inst->next_surface_caps && ci.surface) {
        VkSurfaceCapabilitiesKHR caps{};
        if (dev->inst->next_surface_caps(dev->physical_device, ci.surface, &caps) == VK_SUCCESS) {
            if ((caps.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) &&
                !(ci.imageUsage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) {
                ci.imageUsage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
                modified_usage = true;
            }
            if (ci.imageColorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT &&
                (caps.supportedUsageFlags & VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT) && !input_attachment) {
                ci.imageUsage |= VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
                input_attachment = true;
                modified_usage = true;
            }
        }
    }

    VkResult res = dev->next_create_swapchain(device, &ci, pAllocator, pSwapchain);
    if (res != VK_SUCCESS && modified_usage) {
        input_attachment = (pCreateInfo->imageUsage & VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT) != 0;
        ci = *pCreateInfo;
        res = dev->next_create_swapchain(device, pCreateInfo, pAllocator, pSwapchain);
    }

    if (res == VK_SUCCESS && pSwapchain && *pSwapchain) {
        SwapchainData sc;
        sc.format = ci.imageFormat;
        sc.color_space = ci.imageColorSpace;
        sc.width = ci.imageExtent.width;
        sc.height = ci.imageExtent.height;
        sc.concurrent = (ci.imageSharingMode == VK_SHARING_MODE_CONCURRENT);
        sc.input_attachment = input_attachment;

        if (dev->next_get_swapchain_images) {
            uint32_t count = 0;
            if (dev->next_get_swapchain_images(device, *pSwapchain, &count, nullptr) == VK_SUCCESS && count > 0) {
                sc.images.resize(count);
                if (dev->next_get_swapchain_images(device, *pSwapchain, &count, sc.images.data()) != VK_SUCCESS) {
                    sc.images.clear();
                } else {
                    sc.images.resize(count);
                }
            }
        }

        std::lock_guard<std::mutex> lock(dev->data_mutex);
        dev->swapchains[*pSwapchain] = std::move(sc);
    }

    return res;
}

VKAPI_ATTR void VKAPI_CALL hook_vkDestroySwapchainKHR(VkDevice device, VkSwapchainKHR swapchain,
                                                      const VkAllocationCallbacks* pAllocator) {
    auto dev = get_device(device);
    if (!dev) return;
    if (!dev->passthrough) {
        if (dev->renderer) dev->renderer->on_swapchain_destroyed(swapchain);
        std::lock_guard<std::mutex> lock(dev->data_mutex);
        dev->swapchains.erase(swapchain);
    }
    if (dev->next_destroy_swapchain) {
        dev->next_destroy_swapchain(device, swapchain, pAllocator);
    }
}

VKAPI_ATTR VkResult VKAPI_CALL hook_vkGetSwapchainImagesKHR(VkDevice device, VkSwapchainKHR swapchain,
                                                            uint32_t* pSwapchainImageCount,
                                                            VkImage* pSwapchainImages) {
    auto dev = get_device(device);
    if (!dev || !dev->next_get_swapchain_images) return VK_ERROR_INITIALIZATION_FAILED;
    const VkResult res = dev->next_get_swapchain_images(device, swapchain, pSwapchainImageCount, pSwapchainImages);
    if (!dev->passthrough && (res == VK_SUCCESS || res == VK_INCOMPLETE) && pSwapchainImages &&
        pSwapchainImageCount && *pSwapchainImageCount > 0) {
        std::lock_guard<std::mutex> lock(dev->data_mutex);
        auto it = dev->swapchains.find(swapchain);
        if (it != dev->swapchains.end()) {
            const uint32_t count = *pSwapchainImageCount;
            if (res == VK_SUCCESS && (it->second.images.size() != count ||
                                      !std::equal(it->second.images.begin(), it->second.images.end(),
                                                  pSwapchainImages))) {
                it->second.images.assign(pSwapchainImages, pSwapchainImages + count);
            }
        }
    }
    return res;
}

VKAPI_ATTR VkResult VKAPI_CALL hook_vkQueuePresentKHR(VkQueue queue, const VkPresentInfoKHR* pPresentInfo) {
    auto dev = get_device(queue);
    if (!dev || !dev->next_queue_present) return VK_ERROR_INITIALIZATION_FAILED;
    if (dev->passthrough || !pPresentInfo || pPresentInfo->swapchainCount == 0 || !pPresentInfo->pSwapchains ||
        !pPresentInfo->pImageIndices) {
        return dev->next_queue_present(queue, pPresentInfo);
    }

    G4aShmRegion* shm = discover_shm(false);
    if (!shm) {
        return dev->next_queue_present(queue, pPresentInfo);
    }

    SwapchainData sc;
    bool have_sc = false;
    uint32_t present_family = 0;
    bool have_family = false;
    VkQueue gfx_queue = VK_NULL_HANDLE;
    uint32_t gfx_family = 0;
    bool have_gfx = false;
    {
        std::lock_guard<std::mutex> lock(dev->data_mutex);
        auto it_sc = dev->swapchains.find(pPresentInfo->pSwapchains[0]);
        if (it_sc != dev->swapchains.end()) {
            sc = it_sc->second;
            have_sc = true;
        }
        auto it_q = dev->queue_families.find(queue);
        if (it_q != dev->queue_families.end()) {
            present_family = it_q->second;
            have_family = true;
        }
        gfx_queue = dev->graphics_queue;
        gfx_family = dev->graphics_queue_family;
        have_gfx = dev->has_graphics_queue.load(std::memory_order_relaxed);
    }

    if (have_sc) {
        g4a_shm::store_relaxed(&shm->header.swapchain_width, sc.width);
        g4a_shm::store_relaxed(&shm->header.swapchain_height, sc.height);
        g4a_shm::store_relaxed(&shm->header.vk_format, uint32_t(sc.format));
        g4a_shm::store_relaxed(&shm->header.vk_color_space, uint32_t(sc.color_space));
        g4a_shm::store_release(&shm->header.layer_ready, 1u);
    }
    g4a_shm::fetch_add_release(&shm->header.layer_present_seq, 1u);

    // Zero-work fast path when overlay is hidden.
    if (g4a_shm::load_acquire(&shm->header.panel_visible) == 0u) {
        return dev->next_queue_present(queue, pPresentInfo);
    }

    if (!dev->renderer || !have_sc || pPresentInfo->swapchainCount != 1u || !dev->inst ||
        pPresentInfo->pImageIndices[0] >= sc.images.size()) {
        return dev->next_queue_present(queue, pPresentInfo);
    }

    if (!have_family) {
        // Fallback: assume graphics queue family if queue wasn't observed via GetDeviceQueue.
        if (have_gfx) {
            present_family = gfx_family;
        } else {
            return dev->next_queue_present(queue, pPresentInfo);
        }
    }

    if (!dev->is_graphics_family(present_family)) {
        dev->serialize_graphics_queue.store(true, std::memory_order_release);
    }

    g4a_vk::PresentParams params;
    params.instance = dev->inst->instance;
    params.physical_device = dev->physical_device;
    params.device = dev->device;
    params.get_instance_proc_addr = dev->inst->next_gipa;
    params.get_device_proc_addr = dev->next_gdpa;
    params.present_queue = queue;
    params.present_queue_family = present_family;
    params.graphics_queue = gfx_queue;
    params.graphics_queue_family = gfx_family;
    params.has_graphics_queue = have_gfx;
    params.lock_queue = &lock_device_queue;
    params.lock_user = dev.get();
    params.swapchain = pPresentInfo->pSwapchains[0];
    params.images = sc.images.data();
    params.image_count = uint32_t(sc.images.size());
    params.image_index = pPresentInfo->pImageIndices[0];
    params.width = sc.width;
    params.height = sc.height;
    params.format = sc.format;
    params.color_space = sc.color_space;
    params.concurrent = sc.concurrent;
    params.input_attachment = sc.input_attachment;
    params.wait_semaphores = pPresentInfo->pWaitSemaphores;
    params.wait_semaphore_count = pPresentInfo->waitSemaphoreCount;

    if (dev->renderer->present(params, shm) && params.signal_semaphore != VK_NULL_HANDLE) {
        VkPresentInfoKHR modified = *pPresentInfo;
        modified.waitSemaphoreCount = 1;
        modified.pWaitSemaphores = &params.signal_semaphore;
        return dev->next_queue_present(queue, &modified);
    }

    return dev->next_queue_present(queue, pPresentInfo);
}

VKAPI_ATTR VkResult VKAPI_CALL hook_vkQueueSubmit(VkQueue queue, uint32_t submitCount, const VkSubmitInfo* pSubmits,
                                                  VkFence fence) {
    auto dev = get_device(queue);
    if (!dev || !dev->next_queue_submit) return VK_ERROR_INITIALIZATION_FAILED;
    if (should_lock_queue(*dev, queue)) {
        std::lock_guard<std::mutex> lock(dev->queue_lock);
        return dev->next_queue_submit(queue, submitCount, pSubmits, fence);
    }
    return dev->next_queue_submit(queue, submitCount, pSubmits, fence);
}

VKAPI_ATTR VkResult VKAPI_CALL hook_vkQueueSubmit2(VkQueue queue, uint32_t submitCount,
                                                   const VkSubmitInfo2* pSubmits, VkFence fence) {
    auto dev = get_device(queue);
    if (!dev || !dev->next_queue_submit2) return VK_ERROR_INITIALIZATION_FAILED;
    if (should_lock_queue(*dev, queue)) {
        std::lock_guard<std::mutex> lock(dev->queue_lock);
        return dev->next_queue_submit2(queue, submitCount, pSubmits, fence);
    }
    return dev->next_queue_submit2(queue, submitCount, pSubmits, fence);
}

VKAPI_ATTR VkResult VKAPI_CALL hook_vkQueueSubmit2KHR(VkQueue queue, uint32_t submitCount,
                                                      const VkSubmitInfo2* pSubmits, VkFence fence) {
    auto dev = get_device(queue);
    if (!dev || !dev->next_queue_submit2_khr) return VK_ERROR_INITIALIZATION_FAILED;
    if (should_lock_queue(*dev, queue)) {
        std::lock_guard<std::mutex> lock(dev->queue_lock);
        return dev->next_queue_submit2_khr(queue, submitCount, pSubmits, fence);
    }
    return dev->next_queue_submit2_khr(queue, submitCount, pSubmits, fence);
}

VKAPI_ATTR VkResult VKAPI_CALL hook_vkQueueBindSparse(VkQueue queue, uint32_t bindInfoCount,
                                                      const VkBindSparseInfo* pBindInfo, VkFence fence) {
    auto dev = get_device(queue);
    if (!dev || !dev->next_queue_bind_sparse) return VK_ERROR_INITIALIZATION_FAILED;
    if (should_lock_queue(*dev, queue)) {
        std::lock_guard<std::mutex> lock(dev->queue_lock);
        return dev->next_queue_bind_sparse(queue, bindInfoCount, pBindInfo, fence);
    }
    return dev->next_queue_bind_sparse(queue, bindInfoCount, pBindInfo, fence);
}

VKAPI_ATTR VkResult VKAPI_CALL hook_vkQueueWaitIdle(VkQueue queue) {
    auto dev = get_device(queue);
    if (!dev || !dev->next_queue_wait_idle) return VK_ERROR_INITIALIZATION_FAILED;
    if (should_lock_queue(*dev, queue)) {
        std::lock_guard<std::mutex> lock(dev->queue_lock);
        return dev->next_queue_wait_idle(queue);
    }
    return dev->next_queue_wait_idle(queue);
}

VKAPI_ATTR VkResult VKAPI_CALL hook_vkDeviceWaitIdle(VkDevice device) {
    auto dev = get_device(device);
    if (!dev || !dev->next_device_wait_idle) return VK_ERROR_INITIALIZATION_FAILED;
    if (dev->serialize_graphics_queue.load(std::memory_order_acquire)) {
        std::lock_guard<std::mutex> lock(dev->queue_lock);
        return dev->next_device_wait_idle(device);
    }
    return dev->next_device_wait_idle(device);
}

PFN_vkVoidFunction lookup_device_hook(const DeviceData& dev, const char* pName) {
    if (std::strcmp(pName, "vkGetDeviceProcAddr") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(&hook_vkGetDeviceProcAddr);
    }
    if (std::strcmp(pName, "vkDestroyDevice") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(&hook_vkDestroyDevice);
    }
    if (dev.passthrough) return nullptr;

    if (std::strcmp(pName, "vkGetDeviceQueue") == 0 && dev.next_get_device_queue) {
        return reinterpret_cast<PFN_vkVoidFunction>(&hook_vkGetDeviceQueue);
    }
    if (std::strcmp(pName, "vkGetDeviceQueue2") == 0 && dev.next_get_device_queue2) {
        return reinterpret_cast<PFN_vkVoidFunction>(&hook_vkGetDeviceQueue2);
    }
    if (std::strcmp(pName, "vkCreateSwapchainKHR") == 0 && dev.next_create_swapchain) {
        return reinterpret_cast<PFN_vkVoidFunction>(&hook_vkCreateSwapchainKHR);
    }
    if (std::strcmp(pName, "vkDestroySwapchainKHR") == 0 && dev.next_destroy_swapchain) {
        return reinterpret_cast<PFN_vkVoidFunction>(&hook_vkDestroySwapchainKHR);
    }
    if (std::strcmp(pName, "vkGetSwapchainImagesKHR") == 0 && dev.next_get_swapchain_images) {
        return reinterpret_cast<PFN_vkVoidFunction>(&hook_vkGetSwapchainImagesKHR);
    }
    if (std::strcmp(pName, "vkQueuePresentKHR") == 0 && dev.next_queue_present) {
        return reinterpret_cast<PFN_vkVoidFunction>(&hook_vkQueuePresentKHR);
    }
    if (std::strcmp(pName, "vkQueueSubmit") == 0 && dev.next_queue_submit) {
        return reinterpret_cast<PFN_vkVoidFunction>(&hook_vkQueueSubmit);
    }
    if (std::strcmp(pName, "vkQueueSubmit2") == 0 && dev.next_queue_submit2) {
        return reinterpret_cast<PFN_vkVoidFunction>(&hook_vkQueueSubmit2);
    }
    if (std::strcmp(pName, "vkQueueSubmit2KHR") == 0 && dev.next_queue_submit2_khr) {
        return reinterpret_cast<PFN_vkVoidFunction>(&hook_vkQueueSubmit2KHR);
    }
    if (std::strcmp(pName, "vkQueueBindSparse") == 0 && dev.next_queue_bind_sparse) {
        return reinterpret_cast<PFN_vkVoidFunction>(&hook_vkQueueBindSparse);
    }
    if (std::strcmp(pName, "vkQueueWaitIdle") == 0 && dev.next_queue_wait_idle) {
        return reinterpret_cast<PFN_vkVoidFunction>(&hook_vkQueueWaitIdle);
    }
    if (std::strcmp(pName, "vkDeviceWaitIdle") == 0 && dev.next_device_wait_idle) {
        return reinterpret_cast<PFN_vkVoidFunction>(&hook_vkDeviceWaitIdle);
    }
    return nullptr;
}

PFN_vkVoidFunction lookup_instance_device_hook(const char* pName) {
    if (std::strcmp(pName, "vkGetDeviceQueue") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(&hook_vkGetDeviceQueue);
    }
    if (std::strcmp(pName, "vkGetDeviceQueue2") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(&hook_vkGetDeviceQueue2);
    }
    if (std::strcmp(pName, "vkCreateSwapchainKHR") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(&hook_vkCreateSwapchainKHR);
    }
    if (std::strcmp(pName, "vkDestroySwapchainKHR") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(&hook_vkDestroySwapchainKHR);
    }
    if (std::strcmp(pName, "vkGetSwapchainImagesKHR") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(&hook_vkGetSwapchainImagesKHR);
    }
    if (std::strcmp(pName, "vkQueuePresentKHR") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(&hook_vkQueuePresentKHR);
    }
    if (std::strcmp(pName, "vkQueueSubmit") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(&hook_vkQueueSubmit);
    }
    if (std::strcmp(pName, "vkQueueSubmit2") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(&hook_vkQueueSubmit2);
    }
    if (std::strcmp(pName, "vkQueueSubmit2KHR") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(&hook_vkQueueSubmit2KHR);
    }
    if (std::strcmp(pName, "vkQueueBindSparse") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(&hook_vkQueueBindSparse);
    }
    if (std::strcmp(pName, "vkQueueWaitIdle") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(&hook_vkQueueWaitIdle);
    }
    if (std::strcmp(pName, "vkDeviceWaitIdle") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(&hook_vkDeviceWaitIdle);
    }
    return nullptr;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL hook_vkGetDeviceProcAddr(VkDevice device, const char* pName) {
    if (!pName) return nullptr;
    auto dev = get_device(device);
    if (!dev) return nullptr;
    if (PFN_vkVoidFunction fn = lookup_device_hook(*dev, pName)) return fn;
    return dev->next_gdpa ? dev->next_gdpa(device, pName) : nullptr;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL hook_vkGetInstanceProcAddr(VkInstance instance, const char* pName) {
    if (!pName) return nullptr;
    if (std::strcmp(pName, "vkGetInstanceProcAddr") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(&hook_vkGetInstanceProcAddr);
    }
    if (std::strcmp(pName, "vkCreateInstance") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(&hook_vkCreateInstance);
    }
    if (!instance) return nullptr;

    if (std::strcmp(pName, "vkDestroyInstance") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(&hook_vkDestroyInstance);
    }
    if (std::strcmp(pName, "vkCreateDevice") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(&hook_vkCreateDevice);
    }
    if (std::strcmp(pName, "vkDestroyDevice") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(&hook_vkDestroyDevice);
    }
    if (std::strcmp(pName, "vkGetDeviceProcAddr") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(&hook_vkGetDeviceProcAddr);
    }

    auto inst = get_instance(instance);
    if (!inst) return nullptr;

    if (!inst->passthrough) {
        PFN_vkVoidFunction next_fn = inst->next_gipa ? inst->next_gipa(instance, pName) : nullptr;
        if (!next_fn) return nullptr;
        if (PFN_vkVoidFunction hook = lookup_instance_device_hook(pName)) return hook;
        return next_fn;
    }

    return inst->next_gipa ? inst->next_gipa(instance, pName) : nullptr;
}

}  // namespace

extern "C" {

__attribute__((visibility("default"))) VKAPI_ATTR VkResult VKAPI_CALL
vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface* pVersionStruct) {
    if (!pVersionStruct || pVersionStruct->sType != LAYER_NEGOTIATE_INTERFACE_STRUCT) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    if (pVersionStruct->loaderLayerInterfaceVersion < MIN_SUPPORTED_LOADER_LAYER_INTERFACE_VERSION) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    if (pVersionStruct->loaderLayerInterfaceVersion > CURRENT_LOADER_LAYER_INTERFACE_VERSION) {
        pVersionStruct->loaderLayerInterfaceVersion = CURRENT_LOADER_LAYER_INTERFACE_VERSION;
    }
    pVersionStruct->pfnGetInstanceProcAddr = &hook_vkGetInstanceProcAddr;
    pVersionStruct->pfnGetDeviceProcAddr = &hook_vkGetDeviceProcAddr;
    pVersionStruct->pfnGetPhysicalDeviceProcAddr = nullptr;
    return VK_SUCCESS;
}

__attribute__((visibility("default"))) VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vkGetInstanceProcAddr(VkInstance instance, const char* pName) {
    return hook_vkGetInstanceProcAddr(instance, pName);
}

__attribute__((visibility("default"))) VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vkGetDeviceProcAddr(VkDevice device, const char* pName) {
    return hook_vkGetDeviceProcAddr(device, pName);
}

}  // extern "C"
