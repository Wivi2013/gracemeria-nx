#pragma once
/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2025 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <memory>
#include <vector>

#include <rex/platform.h>
#include <rex/platform/dynlib.h>
#include <rex/ui/renderdoc_api.h>
#include <rex/ui/vulkan/api.h>

namespace rex {
namespace ui {
namespace vulkan {

class VulkanInstance {
 public:
  static std::unique_ptr<VulkanInstance> Create(bool with_surface, bool try_enable_validation);

  VulkanInstance(const VulkanInstance&) = delete;
  VulkanInstance& operator=(const VulkanInstance&) = delete;
  VulkanInstance(VulkanInstance&&) = delete;
  VulkanInstance& operator=(VulkanInstance&&) = delete;

  ~VulkanInstance();

  RenderDocAPI* renderdoc_api() const { return renderdoc_api_.get(); }

  struct Functions {
    PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr = nullptr;
    PFN_vkDestroyInstance vkDestroyInstance = nullptr;

    PFN_vkCreateInstance vkCreateInstance = nullptr;
    PFN_vkEnumerateInstanceExtensionProperties vkEnumerateInstanceExtensionProperties = nullptr;
    PFN_vkEnumerateInstanceLayerProperties vkEnumerateInstanceLayerProperties = nullptr;
    PFN_vkEnumerateInstanceVersion vkEnumerateInstanceVersion = nullptr;

#define XE_UI_VULKAN_FUNCTION(name) PFN_##name name = nullptr;
#define XE_UI_VULKAN_FUNCTION_PROMOTED(extension_name, core_name) \
  PFN_##core_name core_name = nullptr;
#include <rex/ui/vulkan/functions/instance_1_0.inc>
#include <rex/ui/vulkan/functions/instance_khr_surface.inc>
#ifdef VK_USE_PLATFORM_XCB_KHR
#include <rex/ui/vulkan/functions/instance_khr_xcb_surface.inc>
#endif
#ifdef VK_USE_PLATFORM_WAYLAND_KHR
#include <rex/ui/vulkan/functions/instance_khr_wayland_surface.inc>
#endif
#ifdef VK_USE_PLATFORM_ANDROID_KHR
#include <rex/ui/vulkan/functions/instance_khr_android_surface.inc>
#endif
#ifdef VK_USE_PLATFORM_WIN32_KHR
#include <rex/ui/vulkan/functions/instance_khr_win32_surface.inc>
#endif
#ifdef VK_USE_PLATFORM_METAL_EXT
#include <rex/ui/vulkan/functions/instance_ext_metal_surface.inc>
#endif
#ifdef VK_USE_PLATFORM_VI_NN
#include <rex/ui/vulkan/functions/instance_nn_vi_surface.inc>
#endif
#include <rex/ui/vulkan/functions/instance_1_1_khr_get_physical_device_properties2.inc>
#include <rex/ui/vulkan/functions/instance_ext_debug_utils.inc>
#undef XE_UI_VULKAN_FUNCTION_PROMOTED
#undef XE_UI_VULKAN_FUNCTION
  };

  const Functions& functions() const { return functions_; }

  uint32_t api_version() const { return api_version_; }

  struct Extensions {
    bool ext_KHR_surface = false;
#ifdef VK_USE_PLATFORM_XCB_KHR
    bool ext_KHR_xcb_surface = false;
#endif
#ifdef VK_USE_PLATFORM_WAYLAND_KHR
    bool ext_KHR_wayland_surface = false;
#endif
#ifdef VK_USE_PLATFORM_ANDROID_KHR
    bool ext_KHR_android_surface = false;
#endif
#ifdef VK_USE_PLATFORM_WIN32_KHR
    bool ext_KHR_win32_surface = false;
#endif
#ifdef VK_USE_PLATFORM_VI_NN
    bool ext_NN_vi_surface = false;
#endif
#ifdef VK_USE_PLATFORM_METAL_EXT
    bool ext_EXT_metal_surface = false;
#endif
    bool ext_1_1_KHR_get_physical_device_properties2 = false;
    bool ext_EXT_debug_utils = false;
    bool ext_KHR_portability_enumeration = false;
  };

  const Extensions& extensions() const { return extensions_; }

  VkInstance instance() const { return instance_; }

  void EnumeratePhysicalDevices(std::vector<VkPhysicalDevice>& physical_devices_out) const;

 private:
  explicit VulkanInstance() = default;

  std::unique_ptr<RenderDocAPI> renderdoc_api_;

  rex::platform::DynamicLibrary loader_;

  Functions functions_;

  uint32_t api_version_ = VK_MAKE_API_VERSION(0, 1, 0, 0);

  Extensions extensions_;

  VkInstance instance_ = nullptr;

  static VkBool32 DebugUtilsMessengerCallback(
      VkDebugUtilsMessageSeverityFlagBitsEXT message_severity,
      VkDebugUtilsMessageTypeFlagsEXT message_types,
      const VkDebugUtilsMessengerCallbackDataEXT* callback_data, void* user_data);

  VkDebugUtilsMessengerEXT debug_utils_messenger_ = VK_NULL_HANDLE;
};

}
}
}
