#pragma once

// Included after the renderer's Vulkan declarations. These hooks exist only in
// the VR target; the ordinary platform device path has no OpenXR dependency.
#ifdef __cplusplus
extern "C" {
#endif
VkResult ngb_vr_create_instance(PFN_vkGetInstanceProcAddr, const VkInstanceCreateInfo*, VkInstance*);
VkResult ngb_vr_physical_device(VkInstance, VkPhysicalDevice*);
VkResult ngb_vr_create_device(PFN_vkGetInstanceProcAddr, VkPhysicalDevice, const VkDeviceCreateInfo*, VkDevice*);
#ifdef __cplusplus
}
#endif
