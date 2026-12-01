/* The arcade hosts share NV2A objects but don't run the game's VR renderer. */
#include <vulkan/vulkan.h>
#include "vr/vulkan_hooks.h"
#include "vr/input.h"
int ngb_vr_input_owned(void) { return 0; }
int ngb_vr_input_read(XBOX_INPUT_STATE *state) { (void)state; return 0; }
void ngb_vr_input_rumble(const XBOX_VIBRATION *vibration) { (void)vibration; }
void ngb_vr_input_observe(const XBOX_INPUT_STATE *state, int raw) { (void)state; (void)raw; }
int ngb_vr_enabled(void) { return 0; }
void ngb_vr_stop(void) {}
VkResult ngb_vr_create_instance(PFN_vkGetInstanceProcAddr get, const VkInstanceCreateInfo* info, VkInstance* out)
{ (void)get; (void)info; (void)out; return VK_ERROR_INITIALIZATION_FAILED; }
VkResult ngb_vr_physical_device(VkInstance instance, VkPhysicalDevice* out)
{ (void)instance; (void)out; return VK_ERROR_INITIALIZATION_FAILED; }
VkResult ngb_vr_create_device(PFN_vkGetInstanceProcAddr get, VkPhysicalDevice physical, const VkDeviceCreateInfo* info, VkDevice* out)
{ (void)get; (void)physical; (void)info; (void)out; return VK_ERROR_INITIALIZATION_FAILED; }
