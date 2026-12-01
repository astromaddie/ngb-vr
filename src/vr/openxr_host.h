#pragma once
#include "vr/bridge.h"
#include "vr/lifecycle.h"
#include <vulkan/vulkan.h>

namespace ngb::vr {
struct EyeTarget {
    VkImage image = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    uint32_t width = 0, height = 0;
    uint32_t eye = 0;
};
using RenderEye = bool (*)(void*, const FrameContext&, const EyeTarget&);
bool attach(VkInstance, VkPhysicalDevice, VkDevice, uint32_t queueFamily, PFN_vkGetInstanceProcAddr);
void setWake(void (*wake)(void*), void*);
bool framePending();
// Called only by the renderer, between canonical batches or while idle.
void service(RenderEye, void*);
void stopOnRenderer();
void setHeadOrigin(const Pose&);
}
