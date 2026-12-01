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
    bool last = false;   // the last target of this display frame: its submission goes with it
};
// eye 2 is the HUD layer: the game's 2D drawn once per retained game frame at its
// own resolution, kHudWidth x kHudHeight, into the top of the HUD swapchain. The
// strip below it holds the Bow Crosshair picture, kHudCrosshair square.
constexpr uint32_t kHudEye = 2, kHudWidth = 720, kHudHeight = 480, kHudCrosshair = 64;
// Round 8. eye 3 is the panel: the game's own picture of a 2D screen, menu or
// movie at its own resolution. eye 4 fills the fade cells once: kFadeLevels+1
// cells of kFadeCell pixels, black in the top row and white below.
constexpr uint32_t kPanelEye = 3, kPanelWidth = 720, kPanelHeight = 480;
constexpr uint32_t kFadeEye = 4, kFadeCell = 8, kFadeLevels = 64;
using RenderEye = bool (*)(void*, const FrameContext&, const EyeTarget&);
struct HudPlan {
    bool show = false;          // the newest retained frame has HUD draws
    uint32_t generation = 0;    // that frame: draw the layer again only when it changes
    float aspect = 16.0f / 9.0f;
    uint8_t crosshair = 0;      // Bow Crosshair: 1 a bow, 2 the Strongbow
    float aimRightTan = 0, aimDownTan = 0, crosshairTan = 0;   // where arrows land, from the native projection
    // Round 8: how the newest retained frame is presented (gpu kPresent*), with
    // its world camera, its cut mark and the game's own fade.
    uint8_t present = 0;
    bool world = false, cut = false;
    float fade = 0;
    bool fadeWhite = false;
};
// Called once per display frame, before any of its targets, with its timing:
// the renderer picks the retained frames it shows here (round 6).
using HudQuery = HudPlan (*)(void*, const FrameTiming&);
bool attach(VkInstance, VkPhysicalDevice, VkDevice, uint32_t queueFamily, PFN_vkGetInstanceProcAddr);
void setWake(void (*wake)(void*), void*);
bool framePending();
// Called only by the renderer, between canonical batches or while idle.
void service(RenderEye, void*, HudQuery = nullptr);
void stopOnRenderer();
void setHeadOrigin(const Pose&);
}
