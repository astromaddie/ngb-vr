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
// eye 2 is the HUD layer: the game's 2D drawn once per retained game frame at its
// own resolution, kHudWidth x kHudHeight, into the top of the HUD swapchain. The
// strip below it holds the Bow Crosshair picture, kHudCrosshair square.
constexpr uint32_t kHudEye = 2, kHudWidth = 720, kHudHeight = 480, kHudCrosshair = 64;
using RenderEye = bool (*)(void*, const FrameContext&, const EyeTarget&);
struct HudPlan {
    bool show = false;          // the newest retained frame has HUD draws
    uint32_t generation = 0;    // that frame: draw the layer again only when it changes
    float aspect = 16.0f / 9.0f;
    uint8_t crosshair = 0;      // Bow Crosshair: 1 a bow, 2 the Strongbow
    float aimRightTan = 0, aimDownTan = 0, crosshairTan = 0;   // where arrows land, from the native projection
};
using HudQuery = HudPlan (*)(void*);
bool attach(VkInstance, VkPhysicalDevice, VkDevice, uint32_t queueFamily, PFN_vkGetInstanceProcAddr);
void setWake(void (*wake)(void*), void*);
bool framePending();
// Called only by the renderer, between canonical batches or while idle.
void service(RenderEye, void*, HudQuery = nullptr);
void stopOnRenderer();
void setHeadOrigin(const Pose&);
}
