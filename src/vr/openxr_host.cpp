// The game's OpenXR host uses the probe's runtime setup and frame protocol,
// with the renderer's Vulkan device and a one-frame waiter handoff.
#define XR_USE_GRAPHICS_API_VULKAN
#define XR_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#include "vr/openxr_host.h"
#include "vr/vulkan_hooks.h"
#include "vr/openxr_input.h"
#include "vr/recenter.h"
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dlfcn.h>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <unistd.h>

extern "C" void nv2a_vk_queue_lock(void);
extern "C" void nv2a_vk_queue_unlock(void);
namespace {
using Clock = std::chrono::steady_clock;
constexpr uint32_t kEyeCount = 2;
constexpr const char* kOpenXrLoader = "libopenxr_loader.so.1";
constexpr const char* kVulkanEnable = "XR_KHR_vulkan_enable";
constexpr const char* kVulkanEnable2 = "XR_KHR_vulkan_enable2";
constexpr const char* kRefreshRate = "XR_FB_display_refresh_rate";
std::atomic<bool> stop_requested{false}, stopped{false};
    const char *sessionStateName(XrSessionState state)
    {
        switch (state)
        {
        case XR_SESSION_STATE_IDLE: return "IDLE";
        case XR_SESSION_STATE_READY: return "READY";
        case XR_SESSION_STATE_SYNCHRONIZED: return "SYNCHRONIZED";
        case XR_SESSION_STATE_VISIBLE: return "VISIBLE";
        case XR_SESSION_STATE_FOCUSED: return "FOCUSED";
        case XR_SESSION_STATE_STOPPING: return "STOPPING";
        case XR_SESSION_STATE_LOSS_PENDING: return "LOSS_PENDING";
        case XR_SESSION_STATE_EXITING: return "EXITING";
        default: return "UNKNOWN";
        }
    }

    const char *vkFormatName(VkFormat format)
    {
        switch (format)
        {
        case VK_FORMAT_R8G8B8A8_SRGB: return "VK_FORMAT_R8G8B8A8_SRGB";
        case VK_FORMAT_B8G8R8A8_SRGB: return "VK_FORMAT_B8G8R8A8_SRGB";
        case VK_FORMAT_R8G8B8A8_UNORM: return "VK_FORMAT_R8G8B8A8_UNORM";
        case VK_FORMAT_B8G8R8A8_UNORM: return "VK_FORMAT_B8G8R8A8_UNORM";
        case VK_FORMAT_A2B10G10R10_UNORM_PACK32: return "VK_FORMAT_A2B10G10R10_UNORM_PACK32";
        case VK_FORMAT_R16G16B16A16_SFLOAT: return "VK_FORMAT_R16G16B16A16_SFLOAT";
        default: return "other Vulkan colour format";
        }
    }

    bool hasExtension(const std::vector<XrExtensionProperties> &extensions, const char *name)
    {
        return std::any_of(extensions.begin(), extensions.end(), [name](const XrExtensionProperties &property) {
            return std::strcmp(property.extensionName, name) == 0;
        });
    }

    std::vector<std::string> splitExtensions(const char *extensions)
    {
        std::vector<std::string> result;
        const char *cursor = extensions;
        while (cursor && *cursor)
        {
            while (*cursor == ' ')
                ++cursor;
            const char *start = cursor;
            while (*cursor && *cursor != ' ')
                ++cursor;
            if (cursor > start)
                result.emplace_back(start, static_cast<size_t>(cursor - start));
        }
        return result;
    }

    template <typename Fn>
    bool loadXrFunction(PFN_xrGetInstanceProcAddr getProc, XrInstance instance, const char *name, Fn &out)
    {
        PFN_xrVoidFunction function = nullptr;
        const XrResult result = getProc(instance, name, &function);
        if (XR_FAILED(result) || function == nullptr)
        {
            std::fprintf(stderr, "[xr] missing OpenXR function %s (result %d)\n", name, static_cast<int>(result));
            return false;
        }
        out = reinterpret_cast<Fn>(function);
        return true;
    }

class Runtime final : public ngb::vr::XrInterface {
public:
    struct Eye {
        XrSwapchain swapchain = XR_NULL_HANDLE;
        uint32_t width = 0, height = 0, acquiredIndex = 0;
        bool acquired = false, waited = false;
        std::vector<XrSwapchainImageVulkanKHR> images;
    };
        struct XrFunctions
        {
            PFN_xrEnumerateInstanceExtensionProperties enumerateExtensions = nullptr;
            PFN_xrCreateInstance createInstance = nullptr;
            PFN_xrDestroyInstance destroyInstance = nullptr;
            PFN_xrGetInstanceProperties getInstanceProperties = nullptr;
            PFN_xrGetSystem getSystem = nullptr;
            PFN_xrGetSystemProperties getSystemProperties = nullptr;
            PFN_xrCreateSession createSession = nullptr;
            PFN_xrDestroySession destroySession = nullptr;
            PFN_xrCreateReferenceSpace createReferenceSpace = nullptr;
            PFN_xrDestroySpace destroySpace = nullptr;
            PFN_xrEnumerateViewConfigurationViews enumerateViewConfigurationViews = nullptr;
            PFN_xrEnumerateEnvironmentBlendModes enumerateBlendModes = nullptr;
            PFN_xrEnumerateSwapchainFormats enumerateSwapchainFormats = nullptr;
            PFN_xrCreateSwapchain createSwapchain = nullptr;
            PFN_xrDestroySwapchain destroySwapchain = nullptr;
            PFN_xrEnumerateSwapchainImages enumerateSwapchainImages = nullptr;
            PFN_xrAcquireSwapchainImage acquireSwapchainImage = nullptr;
            PFN_xrWaitSwapchainImage waitSwapchainImage = nullptr;
            PFN_xrReleaseSwapchainImage releaseSwapchainImage = nullptr;
            PFN_xrPollEvent pollEvent = nullptr;
            PFN_xrBeginSession beginSession = nullptr;
            PFN_xrEndSession endSession = nullptr;
            PFN_xrRequestExitSession requestExitSession = nullptr;
            PFN_xrWaitFrame waitFrame = nullptr;
            PFN_xrBeginFrame beginFrame = nullptr;
            PFN_xrEndFrame endFrame = nullptr;
            PFN_xrLocateViews locateViews = nullptr;
            PFN_xrStringToPath stringToPath = nullptr;
            PFN_xrPathToString pathToString = nullptr;
            PFN_xrCreateActionSet createActionSet = nullptr;
            PFN_xrDestroyActionSet destroyActionSet = nullptr;
            PFN_xrCreateAction createAction = nullptr;
            PFN_xrSuggestInteractionProfileBindings suggestBindings = nullptr;
            PFN_xrAttachSessionActionSets attachActionSets = nullptr;
            PFN_xrSyncActions syncActions = nullptr;
            PFN_xrGetActionStateBoolean getActionStateBoolean = nullptr;
            PFN_xrGetActionStateFloat getActionStateFloat = nullptr;
            PFN_xrGetActionStateVector2f getActionStateVector2f = nullptr;
            PFN_xrGetCurrentInteractionProfile getCurrentInteractionProfile = nullptr;
            PFN_xrGetVulkanGraphicsRequirements2KHR getVulkanRequirements = nullptr;
            PFN_xrGetVulkanInstanceExtensionsKHR getVulkanInstanceExtensions = nullptr;
            PFN_xrGetVulkanDeviceExtensionsKHR getVulkanDeviceExtensions = nullptr;
            PFN_xrGetVulkanGraphicsDevice2KHR getVulkanGraphicsDevice = nullptr;
            PFN_xrCreateVulkanInstanceKHR createVulkanInstance = nullptr;
            PFN_xrCreateVulkanDeviceKHR createVulkanDevice = nullptr;
            PFN_xrGetDisplayRefreshRateFB getDisplayRefreshRate = nullptr;
            PFN_xrEnumerateDisplayRefreshRatesFB enumerateDisplayRefreshRates = nullptr;
            PFN_xrResultToString resultToString = nullptr;
        } m_xr;


    void* m_xrLibrary = nullptr;
    PFN_xrGetInstanceProcAddr m_getXrProc = nullptr;
    PFN_vkGetInstanceProcAddr m_getVkProc = nullptr;
    struct {
        PFN_vkGetPhysicalDeviceFormatProperties getFormatProperties = nullptr;
        PFN_vkDeviceWaitIdle deviceWaitIdle = nullptr;
    } m_vk;
    XrInstance m_instance = XR_NULL_HANDLE;
    XrSystemId m_system = XR_NULL_SYSTEM_ID;
    XrSession m_session = XR_NULL_HANDLE;
    XrSpace m_localSpace = XR_NULL_HANDLE;
    VkInstance m_vkInstance = VK_NULL_HANDLE;
    VkPhysicalDevice m_physicalDevice = VK_NULL_HANDLE;
    VkDevice m_device = VK_NULL_HANDLE;
    uint32_t m_queueFamily = 0;
    VkFormat m_format = VK_FORMAT_UNDEFINED;
    XrEnvironmentBlendMode m_blendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    XrSessionState m_sessionState = XR_SESSION_STATE_UNKNOWN;
    bool m_hasRefreshRate = false, running = false, exit_sent = false;
    bool desk_guard = std::getenv("NGB_VR_DESK") != nullptr;
    bool recenter_pending = false;
    XrTime reference_change_time = 0;
    ngb::vr::Pose local_offset;
    Clock::time_point started = Clock::now();
    ngb::vr::Pose head_origin;
    bool have_head_origin = false, diagnostic_identity = false;
    std::atomic<bool> ready{false};
    std::mutex mutex;
    std::condition_variable cv;
    std::thread waiter;
    bool allow_wait = false, waiter_stop = false, wait_failed = false;
    bool end_ready = false, end_projection = false;
    bool stop_waits = false;
    bool pending_begun = false, current_begun = false;
    int64_t ending_time = 0;
    ngb::vr::FrameContext ending;
    ngb::vr::FrameTiming pending{}, m_currentTiming{};
    std::array<Eye, 2> m_eyes{};
    Eye m_hud, m_panel, m_fade;
    // Round 8: how the headset shows the newest frame (gpu kPresent*), latched
    // per retained frame with a hold out of the cinema; the world-locked screen
    // it's on; and the one fade every layer shares.
    enum : uint8_t { kWorld = 0, kPanel = 1, kMovie = 2, kCinema = 3 };
    uint8_t shown = kWorld;
    bool shown_valid = false, fade_written = false;
    uint32_t presented_generation = 0, cinema_hold = 0, panel_drawn = 0, cinema_drawn = 0;
    bool panel_valid = false, cinema_valid = false;
    ngb::vr::Pose screen_anchor;
    bool screen_anchor_valid = false;
    Clock::time_point transition_at{};
    bool transitioned = false;
    uint64_t transitions = 0, cuts_seen = 0;
    float fade_now = 0;            // what the transition fade covers this frame
    std::vector<Clock::time_point> captures_due;
    struct Ending { uint8_t shown = kWorld; bool world = false; float fade = 0; bool white = false;
                    ngb::vr::Pose anchor; bool anchor_valid = false; } ending_scene;
    const float menu_distance = [] { const char* v = std::getenv("NGB_VR_MENU_DISTANCE"); return v ? std::clamp(float(std::atof(v)), 0.5f, 10.0f) : 2.0f; }();
    const float cinema_distance = [] { const char* v = std::getenv("NGB_VR_CINEMA_DISTANCE"); return v ? std::clamp(float(std::atof(v)), 1.0f, 20.0f) : 3.0f; }();
    const float cinema_width = [] { const char* v = std::getenv("NGB_VR_CINEMA_WIDTH"); return v ? std::clamp(float(std::atof(v)), 0.5f, 20.0f) : 3.6f; }();
    const bool fade_on_transition = [] { const char* v = std::getenv("NGB_VR_FADE_ON_TRANSITION"); return !v || std::strcmp(v, "0") != 0; }();
    const bool cutscenes_immersive = [] { const char* v = std::getenv("NGB_VR_CUTSCENES"); return v && !std::strcmp(v, "immersive"); }();
    const bool capture_transitions = std::getenv("NGB_VR_CAPTURE_TRANSITIONS") != nullptr;
    bool capture_frame = false, ending_capture = false, fade_white = false, ending_panel_valid = false;
    float fade_alpha = 0;
    uint64_t panel_draws = 0, cinema_draws = 0;
    // The HUD layer: drawn by the renderer when its retained frame changes,
    // shown from the last released image otherwise.
    ngb::vr::HudQuery hud_query = nullptr;
    ngb::vr::HudPlan hud_plan, ending_hud;
    bool hud_valid = false, hud_now = false, ending_hud_show = false, ending_have_origin = false;
    ngb::vr::Pose ending_origin;
    uint32_t hud_drawn = 0;
    uint64_t hud_draws = 0;
    const float hud_distance = [] {   // hud_distance (metres), a startup setting for now
        const char* v = std::getenv("NGB_VR_HUD_DISTANCE");
        return v ? std::clamp(float(std::atof(v)), 0.5f, 10.0f) : 1.5f;
    }();
    const float hud_scale = [] {      // hud_scale: 1.0 is about 40 degrees wide
        const char* v = std::getenv("NGB_VR_HUD_SCALE");
        return v ? std::clamp(float(std::atof(v)), 0.25f, 3.0f) : 1.0f;
    }();
    const bool hud_visible = [] {     // hud_visible
        const char* v = std::getenv("NGB_VR_HUD_VISIBLE");
        return !v || std::strcmp(v, "0") != 0;
    }();
    void (*wake)(void*) = nullptr;
    void* wake_user = nullptr;
    ngb::vr::RenderEye render = nullptr;
    void* render_user = nullptr;
    uint64_t frames = 0, missed = 0;
    int64_t previous_display = 0;
    int64_t display_step = 0;
    std::vector<int64_t> display_samples;
    Clock::time_point since = Clock::now();
    uint64_t interval_frames = 0;
    double begin_ms = 0, waiter_begin_ms = 0, acquire_ms = 0, wait_ms = 0, render_ms = 0, release_ms = 0;
        bool loadOpenXrLibrary()
        {
            m_xrLibrary = dlopen(kOpenXrLoader, RTLD_NOW | RTLD_LOCAL);
            if (!m_xrLibrary)
            {
                std::fprintf(stderr, "[xr] can't open %s: %s\n", kOpenXrLoader, dlerror());
                return false;
            }
            m_getXrProc = reinterpret_cast<PFN_xrGetInstanceProcAddr>(dlsym(m_xrLibrary, "xrGetInstanceProcAddr"));
            if (!m_getXrProc)
            {
                std::fprintf(stderr, "[xr] OpenXR loader has no xrGetInstanceProcAddr\n");
                return false;
            }
            if (!loadXrFunction(m_getXrProc, XR_NULL_HANDLE, "xrEnumerateInstanceExtensionProperties", m_xr.enumerateExtensions) ||
                !loadXrFunction(m_getXrProc, XR_NULL_HANDLE, "xrCreateInstance", m_xr.createInstance))
                return false;

            uint32_t count = 0;
            if (XR_FAILED(m_xr.enumerateExtensions(nullptr, 0, &count, nullptr)) || count == 0)
                return false;
            std::vector<XrExtensionProperties> extensions(count);
            for (XrExtensionProperties &extension : extensions)
                extension.type = XR_TYPE_EXTENSION_PROPERTIES;
            if (XR_FAILED(m_xr.enumerateExtensions(nullptr, count, &count, extensions.data())))
                return false;
            if (!hasExtension(extensions, kVulkanEnable2))
            {
                std::fprintf(stderr, "[xr] runtime does not offer %s\n", kVulkanEnable2);
                return false;
            }
            if (!hasExtension(extensions, kVulkanEnable))
            {
                std::fprintf(stderr, "[xr] runtime does not offer %s, needed to list Vulkan extensions\n", kVulkanEnable);
                return false;
            }

            m_hasRefreshRate = hasExtension(extensions, kRefreshRate);
            std::vector<std::string> enabledNames{kVulkanEnable, kVulkanEnable2};
            if (!hasExtension(extensions, "XR_VALVE_frame_controller_interaction")) {
                std::fprintf(stderr, "[xr] Frame controller interaction extension missing\n");
                return false;
            }
            enabledNames.emplace_back("XR_VALVE_frame_controller_interaction");
            if (m_hasRefreshRate)
                enabledNames.emplace_back(kRefreshRate);
            std::vector<const char *> enabled;
            enabled.reserve(enabledNames.size());
            for (const std::string &name : enabledNames)
                enabled.push_back(name.c_str());

            XrInstanceCreateInfo createInfo{XR_TYPE_INSTANCE_CREATE_INFO};
            std::snprintf(createInfo.applicationInfo.applicationName, XR_MAX_APPLICATION_NAME_SIZE, "NGBFrameVR");
            std::snprintf(createInfo.applicationInfo.engineName, XR_MAX_ENGINE_NAME_SIZE, "NGB VR Bridge");
            createInfo.applicationInfo.applicationVersion = 1;
            createInfo.applicationInfo.engineVersion = 1;
            createInfo.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
            createInfo.enabledExtensionCount = static_cast<uint32_t>(enabled.size());
            createInfo.enabledExtensionNames = enabled.data();
            XrResult result = m_xr.createInstance(&createInfo, &m_instance);
            if (!checkXr(result, "xrCreateInstance"))
                return false;

#define LOAD_XR(member, name)                                                                                              \
    if (!loadXrFunction(m_getXrProc, m_instance, name, m_xr.member))                                                       \
        return false
            LOAD_XR(destroyInstance, "xrDestroyInstance");
            LOAD_XR(getInstanceProperties, "xrGetInstanceProperties");
            LOAD_XR(getSystem, "xrGetSystem");
            LOAD_XR(getSystemProperties, "xrGetSystemProperties");
            LOAD_XR(createSession, "xrCreateSession");
            LOAD_XR(destroySession, "xrDestroySession");
            LOAD_XR(createReferenceSpace, "xrCreateReferenceSpace");
            LOAD_XR(destroySpace, "xrDestroySpace");
            LOAD_XR(enumerateViewConfigurationViews, "xrEnumerateViewConfigurationViews");
            LOAD_XR(enumerateBlendModes, "xrEnumerateEnvironmentBlendModes");
            LOAD_XR(enumerateSwapchainFormats, "xrEnumerateSwapchainFormats");
            LOAD_XR(createSwapchain, "xrCreateSwapchain");
            LOAD_XR(destroySwapchain, "xrDestroySwapchain");
            LOAD_XR(enumerateSwapchainImages, "xrEnumerateSwapchainImages");
            LOAD_XR(acquireSwapchainImage, "xrAcquireSwapchainImage");
            LOAD_XR(waitSwapchainImage, "xrWaitSwapchainImage");
            LOAD_XR(releaseSwapchainImage, "xrReleaseSwapchainImage");
            LOAD_XR(pollEvent, "xrPollEvent");
            LOAD_XR(beginSession, "xrBeginSession");
            LOAD_XR(endSession, "xrEndSession");
            LOAD_XR(requestExitSession, "xrRequestExitSession");
            LOAD_XR(waitFrame, "xrWaitFrame");
            LOAD_XR(beginFrame, "xrBeginFrame");
            LOAD_XR(endFrame, "xrEndFrame");
            LOAD_XR(locateViews, "xrLocateViews");
            LOAD_XR(stringToPath, "xrStringToPath");
            LOAD_XR(createActionSet, "xrCreateActionSet");
            LOAD_XR(destroyActionSet, "xrDestroyActionSet");
            LOAD_XR(createAction, "xrCreateAction");
            LOAD_XR(suggestBindings, "xrSuggestInteractionProfileBindings");
            LOAD_XR(attachActionSets, "xrAttachSessionActionSets");
            LOAD_XR(syncActions, "xrSyncActions");
            LOAD_XR(getActionStateBoolean, "xrGetActionStateBoolean");
            LOAD_XR(getActionStateFloat, "xrGetActionStateFloat");
            LOAD_XR(getActionStateVector2f, "xrGetActionStateVector2f");
            LOAD_XR(getVulkanRequirements, "xrGetVulkanGraphicsRequirements2KHR");
            LOAD_XR(getVulkanInstanceExtensions, "xrGetVulkanInstanceExtensionsKHR");
            LOAD_XR(getVulkanDeviceExtensions, "xrGetVulkanDeviceExtensionsKHR");
            LOAD_XR(getVulkanGraphicsDevice, "xrGetVulkanGraphicsDevice2KHR");
            LOAD_XR(createVulkanInstance, "xrCreateVulkanInstanceKHR");
            LOAD_XR(createVulkanDevice, "xrCreateVulkanDeviceKHR");
            LOAD_XR(resultToString, "xrResultToString");
#undef LOAD_XR

            if (m_hasRefreshRate)
            {
                loadXrFunction(m_getXrProc, m_instance, "xrGetDisplayRefreshRateFB", m_xr.getDisplayRefreshRate);
                loadXrFunction(m_getXrProc, m_instance, "xrEnumerateDisplayRefreshRatesFB", m_xr.enumerateDisplayRefreshRates);
                m_hasRefreshRate = m_xr.getDisplayRefreshRate && m_xr.enumerateDisplayRefreshRates;
            }

            XrInstanceProperties instanceProperties{XR_TYPE_INSTANCE_PROPERTIES};
            if (checkXr(m_xr.getInstanceProperties(m_instance, &instanceProperties), "xrGetInstanceProperties"))
                std::fprintf(stderr, "[xr] runtime=%s version=%u.%u.%u\n", instanceProperties.runtimeName,
                             XR_VERSION_MAJOR(instanceProperties.runtimeVersion), XR_VERSION_MINOR(instanceProperties.runtimeVersion),
                             XR_VERSION_PATCH(instanceProperties.runtimeVersion));

            XrSystemGetInfo systemInfo{XR_TYPE_SYSTEM_GET_INFO};
            systemInfo.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
            if (!checkXr(m_xr.getSystem(m_instance, &systemInfo, &m_system), "xrGetSystem"))
                return false;
            XrSystemProperties systemProperties{XR_TYPE_SYSTEM_PROPERTIES};
            if (checkXr(m_xr.getSystemProperties(m_instance, m_system, &systemProperties), "xrGetSystemProperties"))
                std::fprintf(stderr, "[xr] system=%s vendor=%u\n", systemProperties.systemName, systemProperties.vendorId);
            return true;
        }

        bool createSession()
        {
            XrGraphicsBindingVulkan2KHR binding{XR_TYPE_GRAPHICS_BINDING_VULKAN2_KHR};
            binding.instance = m_vkInstance;
            binding.physicalDevice = m_physicalDevice;
            binding.device = m_device;
            binding.queueFamilyIndex = m_queueFamily;
            binding.queueIndex = 0;
            XrSessionCreateInfo createInfo{XR_TYPE_SESSION_CREATE_INFO};
            createInfo.next = &binding;
            createInfo.systemId = m_system;
            if (!checkXr(m_xr.createSession(m_instance, &createInfo, &m_session), "xrCreateSession"))
                return false;
            std::fprintf(stderr, "[xr] OpenXR session uses the runtime-selected Vulkan device through %s\n", kVulkanEnable2);

            XrReferenceSpaceCreateInfo spaceInfo{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
            spaceInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
            spaceInfo.poseInReferenceSpace.orientation.w = 1.0f;
            if (!checkXr(m_xr.createReferenceSpace(m_session, &spaceInfo, &m_localSpace), "xrCreateReferenceSpace(LOCAL)"))
                return false;
            return true;
        }

        bool chooseFormat(const std::vector<int64_t> &formats)
        {
            const std::array<VkFormat, 4> preferred = {
                VK_FORMAT_R8G8B8A8_SRGB,
                VK_FORMAT_B8G8R8A8_SRGB,
                VK_FORMAT_R8G8B8A8_UNORM,
                VK_FORMAT_B8G8R8A8_UNORM,
            };
            for (VkFormat candidate : preferred)
            {
                if (std::find(formats.begin(), formats.end(), static_cast<int64_t>(candidate)) == formats.end())
                    continue;
                VkFormatProperties properties{};
                m_vk.getFormatProperties(m_physicalDevice, candidate, &properties);
                if (properties.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)
                {
                    m_format = candidate;
                    return true;
                }
            }
            std::fprintf(stderr, "[xr] runtime has no color attachment format this Vulkan device can render to\n");
            return false;
        }

        bool createEyeSwapchain(uint32_t eyeIndex, const XrViewConfigurationView &viewConfig)
        {
            Eye &eye = m_eyes[eyeIndex];
            eye.width = std::min(viewConfig.recommendedImageRectWidth, viewConfig.maxImageRectWidth);
            eye.height = std::min(viewConfig.recommendedImageRectHeight, viewConfig.maxImageRectHeight);
            if (!eye.width || !eye.height)
                return false;

            XrSwapchainCreateInfo createInfo{XR_TYPE_SWAPCHAIN_CREATE_INFO};
            createInfo.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_SRC_BIT;
            createInfo.format = static_cast<int64_t>(m_format);
            createInfo.sampleCount = 1;
            createInfo.width = eye.width;
            createInfo.height = eye.height;
            createInfo.faceCount = 1;
            createInfo.arraySize = 1;
            createInfo.mipCount = 1;
            if (!checkXr(m_xr.createSwapchain(m_session, &createInfo, &eye.swapchain), "xrCreateSwapchain"))
                return false;

            uint32_t imageCount = 0;
            if (!checkXr(m_xr.enumerateSwapchainImages(eye.swapchain, 0, &imageCount, nullptr), "xrEnumerateSwapchainImages(size)"))
                return false;
            eye.images.resize(imageCount);
            for (XrSwapchainImageVulkanKHR &image : eye.images)
                image.type = XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR;
            if (!checkXr(m_xr.enumerateSwapchainImages(eye.swapchain, imageCount, &imageCount,
                                                       reinterpret_cast<XrSwapchainImageBaseHeader *>(eye.images.data())),
                         "xrEnumerateSwapchainImages"))
                return false;

            std::fprintf(stderr, "[xr] eye %s recommended=%ux%u max=%ux%u swapchain=%ux%u images=%u\n",
                         eyeIndex == 0 ? "left" : "right", viewConfig.recommendedImageRectWidth,
                         viewConfig.recommendedImageRectHeight, viewConfig.maxImageRectWidth,
                         viewConfig.maxImageRectHeight, eye.width, eye.height, imageCount);
            return true;
        }

        bool createLayerSwapchain(Eye& layer, uint32_t width, uint32_t height, bool isStatic, const char* name)
        {
            XrSwapchainCreateInfo createInfo{XR_TYPE_SWAPCHAIN_CREATE_INFO};
            createInfo.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_SRC_BIT;
            createInfo.createFlags = isStatic ? XR_SWAPCHAIN_CREATE_STATIC_IMAGE_BIT : 0;
            createInfo.format = static_cast<int64_t>(m_format);
            createInfo.sampleCount = 1;
            createInfo.width = layer.width = width;
            createInfo.height = layer.height = height;
            createInfo.faceCount = createInfo.arraySize = createInfo.mipCount = 1;
            if (!checkXr(m_xr.createSwapchain(m_session, &createInfo, &layer.swapchain), name))
                return false;
            uint32_t imageCount = 0;
            if (!checkXr(m_xr.enumerateSwapchainImages(layer.swapchain, 0, &imageCount, nullptr), name))
                return false;
            layer.images.resize(imageCount);
            for (XrSwapchainImageVulkanKHR &image : layer.images)
                image.type = XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR;
            if (!checkXr(m_xr.enumerateSwapchainImages(layer.swapchain, imageCount, &imageCount,
                                                       reinterpret_cast<XrSwapchainImageBaseHeader *>(layer.images.data())), name))
                return false;
            std::fprintf(stderr, "[xr] %s swapchain=%ux%u images=%u static=%d\n", name, width, height, imageCount, int(isStatic));
            return true;
        }
        bool createHudSwapchain()
        {
            XrSwapchainCreateInfo createInfo{XR_TYPE_SWAPCHAIN_CREATE_INFO};
            createInfo.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_SRC_BIT;
            createInfo.format = static_cast<int64_t>(m_format);
            createInfo.sampleCount = 1;
            createInfo.width = m_hud.width = ngb::vr::kHudWidth;
            createInfo.height = m_hud.height = ngb::vr::kHudHeight + ngb::vr::kHudCrosshair;
            createInfo.faceCount = createInfo.arraySize = createInfo.mipCount = 1;
            if (!checkXr(m_xr.createSwapchain(m_session, &createInfo, &m_hud.swapchain), "xrCreateSwapchain(HUD)"))
                return false;
            uint32_t imageCount = 0;
            if (!checkXr(m_xr.enumerateSwapchainImages(m_hud.swapchain, 0, &imageCount, nullptr), "xrEnumerateSwapchainImages(HUD size)"))
                return false;
            m_hud.images.resize(imageCount);
            for (XrSwapchainImageVulkanKHR &image : m_hud.images)
                image.type = XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR;
            if (!checkXr(m_xr.enumerateSwapchainImages(m_hud.swapchain, imageCount, &imageCount,
                                                       reinterpret_cast<XrSwapchainImageBaseHeader *>(m_hud.images.data())),
                         "xrEnumerateSwapchainImages(HUD)"))
                return false;
            std::fprintf(stderr, "[xr] hud swapchain=%ux%u images=%u distance_m=%.2f scale=%.2f visible=%d\n",
                         m_hud.width, m_hud.height, imageCount, hud_distance, hud_scale, hud_visible);
            return true;
        }

        bool createSwapchains()
        {
            uint32_t blendCount = 0;
            if (!checkXr(m_xr.enumerateBlendModes(m_instance, m_system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 0,
                                                  &blendCount, nullptr),
                         "xrEnumerateEnvironmentBlendModes(size)"))
                return false;
            std::vector<XrEnvironmentBlendMode> blendModes(blendCount);
            if (!checkXr(m_xr.enumerateBlendModes(m_instance, m_system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                                                  blendCount, &blendCount, blendModes.data()),
                         "xrEnumerateEnvironmentBlendModes"))
                return false;
            const auto opaque = std::find(blendModes.begin(), blendModes.end(), XR_ENVIRONMENT_BLEND_MODE_OPAQUE);
            if (opaque == blendModes.end())
            {
                std::fprintf(stderr, "[xr] runtime does not offer opaque environment blending\n");
                return false;
            }
            m_blendMode = *opaque;

            uint32_t viewCount = 0;
            if (!checkXr(m_xr.enumerateViewConfigurationViews(m_instance, m_system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                                                               0, &viewCount, nullptr),
                         "xrEnumerateViewConfigurationViews(size)"))
                return false;
            if (viewCount != kEyeCount)
            {
                std::fprintf(stderr, "[xr] expected two primary stereo views, runtime reported %u\n", viewCount);
                return false;
            }
            std::vector<XrViewConfigurationView> viewConfigs(viewCount);
            for (XrViewConfigurationView &view : viewConfigs)
                view.type = XR_TYPE_VIEW_CONFIGURATION_VIEW;
            if (!checkXr(m_xr.enumerateViewConfigurationViews(m_instance, m_system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                                                               viewCount, &viewCount, viewConfigs.data()),
                         "xrEnumerateViewConfigurationViews"))
                return false;

            uint32_t formatCount = 0;
            if (!checkXr(m_xr.enumerateSwapchainFormats(m_session, 0, &formatCount, nullptr), "xrEnumerateSwapchainFormats(size)"))
                return false;
            std::vector<int64_t> formats(formatCount);
            if (!checkXr(m_xr.enumerateSwapchainFormats(m_session, formatCount, &formatCount, formats.data()),
                         "xrEnumerateSwapchainFormats"))
                return false;
            if (!chooseFormat(formats))
                return false;
            std::fprintf(stderr, "[xr] swapchain format=%s (%d) blend=OPAQUE\n", vkFormatName(m_format), static_cast<int>(m_format));
            for (uint32_t eye = 0; eye < kEyeCount; ++eye)
                if (!createEyeSwapchain(eye, viewConfigs[eye]))
                    return false;
            // Round 8: the panel (2D screens, menus, movies) and the fade cells.
            return createHudSwapchain() &&
                   createLayerSwapchain(m_panel, ngb::vr::kPanelWidth, ngb::vr::kPanelHeight, false, "panel") &&
                   createLayerSwapchain(m_fade, (ngb::vr::kFadeLevels + 1) * ngb::vr::kFadeCell, 2 * ngb::vr::kFadeCell, true, "fade");
        }

        bool beginFrame() override
        {
            const bool begun = current_begun;
            current_begun = false;
            return begun;
        }

        bool beginWaitedFrame()
        {
            auto start = Clock::now();
            XrFrameBeginInfo beginInfo{XR_TYPE_FRAME_BEGIN_INFO};
            nv2a_vk_queue_lock();
            XrResult result = m_xr.beginFrame(m_session, &beginInfo);
            nv2a_vk_queue_unlock();
            waiter_begin_ms = std::chrono::duration<double,std::milli>(Clock::now() - start).count();
            return checkXr(result, "xrBeginFrame");
        }

        bool locateViews(int64_t displayTimeNs, ngb::vr::LocatedViews &views) override
        {
            XrViewLocateInfo locateInfo{XR_TYPE_VIEW_LOCATE_INFO};
            locateInfo.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
            locateInfo.displayTime = displayTimeNs;
            locateInfo.space = m_localSpace;
            XrViewState viewState{XR_TYPE_VIEW_STATE};
            std::array<XrView, kEyeCount> xrViews{};
            for (XrView &view : xrViews)
                view.type = XR_TYPE_VIEW;
            uint32_t count = 0;
            if (!checkXr(m_xr.locateViews(m_session, &locateInfo, &viewState, kEyeCount, &count, xrViews.data()), "xrLocateViews") ||
                count != kEyeCount)
                return false;
            if ((viewState.viewStateFlags & (XR_VIEW_STATE_ORIENTATION_VALID_BIT | XR_VIEW_STATE_POSITION_VALID_BIT)) !=
                (XR_VIEW_STATE_ORIENTATION_VALID_BIT | XR_VIEW_STATE_POSITION_VALID_BIT))
                return false;

            views.count = count;
            for (uint32_t i = 0; i < count; ++i)
            {
                ngb::vr::View &view = views.eyes[i];
                view.pose.orientation = {xrViews[i].pose.orientation.x, xrViews[i].pose.orientation.y,
                                          xrViews[i].pose.orientation.z, xrViews[i].pose.orientation.w};
                view.pose.positionMeters = {xrViews[i].pose.position.x, xrViews[i].pose.position.y,
                                            xrViews[i].pose.position.z};
                view.fov = {xrViews[i].fov.angleLeft, xrViews[i].fov.angleRight,
                            xrViews[i].fov.angleUp, xrViews[i].fov.angleDown};
            }
            if (reference_change_time && displayTimeNs >= reference_change_time) {
                recenter_pending = true;
                reference_change_time = 0;
            }
            if (recenter_pending && have_head_origin) {
                recenter_pending = false;
                screen_anchor_valid = false;   // round 8: the panel and the cinema are placed again
                const auto offset = ngb::vr::recenteredSpace(local_offset, head_origin, views);
                XrReferenceSpaceCreateInfo info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
                info.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
                info.poseInReferenceSpace.orientation = {offset.orientation[0], offset.orientation[1],
                                                        offset.orientation[2], offset.orientation[3]};
                info.poseInReferenceSpace.position = {offset.positionMeters[0], offset.positionMeters[1],
                                                     offset.positionMeters[2]};
                XrSpace next = XR_NULL_HANDLE;
                if (!checkXr(m_xr.createReferenceSpace(m_session, &info, &next), "recentre LOCAL")) return false;
                m_xr.destroySpace(m_localSpace);
                m_localSpace = next;
                local_offset = offset;
                std::fprintf(stderr, "[xr-input] recentred at display_ns=%lld; native camera unchanged\n", (long long)displayTimeNs);
                // Re-locate and submit both eyes in this same new reference space.
                return locateViews(displayTimeNs, views);
            }
            return true;
        }

        bool endFrame(const ngb::vr::FrameContext *projection) override
        {
            std::lock_guard lock(mutex);
            if (end_ready || allow_wait || inflight) return false;
            if (projection) ending = *projection;
            ending_hud = hud_plan;
            ending_hud_show = projection && hud_now && shown == kWorld;
            ending_origin = head_origin;
            ending_have_origin = have_head_origin;
            ending_scene = {shown, hud_plan.world, fade_alpha, fade_white, screen_anchor, screen_anchor_valid};
            ending_capture = capture_frame;
            ending_panel_valid = panel_valid;
            capture_frame = false;
            ending_time = m_currentTiming.predictedDisplayTimeNs;
            end_projection = projection != nullptr;
            end_ready = true;
            cv.notify_all();
            return true;
        }

        bool finishFrame(const ngb::vr::FrameContext *projection, int64_t displayTime)
        {
            // Round 8. Always one opaque projection first: the eyes, or a black
            // cell of the fade swapchain at the eyes' own poses round a panel or
            // the cinema. Then the cinema's own projection, the HUD or the panel,
            // and last the fade over everything.
            std::array<XrCompositionLayerProjectionView, kEyeCount> views{}, screenViews{};
            XrCompositionLayerProjection layer{XR_TYPE_COMPOSITION_LAYER_PROJECTION}, screen{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
            const XrCompositionLayerBaseHeader *layers[8] = {};
            uint32_t layerCount = 0;
            const auto& scene = ending_scene;
            const bool flat = scene.shown == kPanel || scene.shown == kMovie;
            const bool eyes = scene.shown == kWorld || (flat && scene.world);
            auto cell = [&](uint32_t level, bool white) {
                XrRect2Di rect;
                rect.offset = {int32_t(std::min(level, ngb::vr::kFadeLevels) * ngb::vr::kFadeCell + 2), int32_t((white ? ngb::vr::kFadeCell : 0) + 2)};
                rect.extent = {int32_t(ngb::vr::kFadeCell - 4), int32_t(ngb::vr::kFadeCell - 4)};
                return rect;
            };
            auto toXr = [](const ngb::vr::View& v, XrCompositionLayerProjectionView& out) {
                out.type = XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW;
                out.pose.orientation = {v.pose.orientation[0], v.pose.orientation[1], v.pose.orientation[2], v.pose.orientation[3]};
                out.pose.position = {v.pose.positionMeters[0], v.pose.positionMeters[1], v.pose.positionMeters[2]};
                out.fov = {v.fov.angleLeft, v.fov.angleRight, v.fov.angleUp, v.fov.angleDown};
                out.subImage.imageArrayIndex = 0;
            };
            FILE* sidecar = nullptr;
            if (ending_capture && projection) if (const char* dir = std::getenv("NGB_VR_CAPTURE_DIR")) {
                char path[1024];
                std::snprintf(path, sizeof path, "%s/xr-%lld-layers.txt", dir, (long long)displayTime);
                sidecar = std::fopen(path, "w");
            }
            auto note = [&](const char* kind, const char* source, const XrRect2Di& rect, const XrPosef& pose, float w, float h) {
                if (!sidecar) return;
                std::fprintf(sidecar, "%s %s rect %d %d %d %d pose %.9g %.9g %.9g %.9g %.9g %.9g %.9g size %.9g %.9g\n", kind, source,
                    rect.offset.x, rect.offset.y, rect.extent.width, rect.extent.height, pose.orientation.x, pose.orientation.y,
                    pose.orientation.z, pose.orientation.w, pose.position.x, pose.position.y, pose.position.z, w, h);
            };
            auto noteViews = [&](const char* kind, const char* source, const std::array<XrCompositionLayerProjectionView, kEyeCount>& v) {
                for (uint32_t i = 0; sidecar && i < kEyeCount; ++i)
                    std::fprintf(sidecar, "%s %s eye %u rect %d %d %d %d pose %.9g %.9g %.9g %.9g %.9g %.9g %.9g fov %.9g %.9g %.9g %.9g\n",
                        kind, source, i, v[i].subImage.imageRect.offset.x, v[i].subImage.imageRect.offset.y,
                        v[i].subImage.imageRect.extent.width, v[i].subImage.imageRect.extent.height,
                        v[i].pose.orientation.x, v[i].pose.orientation.y, v[i].pose.orientation.z, v[i].pose.orientation.w,
                        v[i].pose.position.x, v[i].pose.position.y, v[i].pose.position.z,
                        v[i].fov.angleLeft, v[i].fov.angleRight, v[i].fov.angleUp, v[i].fov.angleDown);
            };
            if (projection)
            {
                for (uint32_t i = 0; i < kEyeCount; ++i)
                {
                    XrCompositionLayerProjectionView &view = views[i];
                    toXr(projection->views.eyes[i], view);
                    if (eyes) {
                        view.subImage.swapchain = m_eyes[i].swapchain;
                        view.subImage.imageRect.offset = {0, 0};
                        view.subImage.imageRect.extent = {static_cast<int32_t>(m_eyes[i].width),
                                                          static_cast<int32_t>(m_eyes[i].height)};
                    } else {
                        view.subImage.swapchain = m_fade.swapchain;
                        view.subImage.imageRect = cell(ngb::vr::kFadeLevels, false);
                    }
                }
                layer.space = m_localSpace;
                layer.viewCount = kEyeCount;
                layer.views = views.data();
                layers[layerCount++] = reinterpret_cast<const XrCompositionLayerBaseHeader *>(&layer);
                if (sidecar) std::fprintf(sidecar, "shown %u world %d fade %.6f white %d transitions %llu cuts %llu\n", unsigned(scene.shown),
                                          int(scene.world), scene.fade, int(scene.white), (unsigned long long)transitions, (unsigned long long)cuts_seen);
                noteViews("projection", eyes ? "eyes" : "black", views);
                if (scene.shown == kCinema && scene.anchor_valid) {
                    const float height = cinema_width * 9.0f / 16.0f;
                    bool good = true;
                    for (uint32_t i = 0; i < kEyeCount; ++i) {
                        ngb::vr::View v;
                        good = good && ngb::vr::screenLayerView(scene.anchor, cinema_width, height, projection->views.eyes[i].pose.positionMeters, v);
                        toXr(v, screenViews[i]);
                        screenViews[i].subImage.swapchain = m_eyes[i].swapchain;
                        screenViews[i].subImage.imageRect.offset = {0, 0};
                        screenViews[i].subImage.imageRect.extent = {static_cast<int32_t>(m_eyes[i].width), static_cast<int32_t>(m_eyes[i].height)};
                    }
                    if (good) {
                        screen.space = m_localSpace;
                        screen.viewCount = kEyeCount;
                        screen.views = screenViews.data();
                        layers[layerCount++] = reinterpret_cast<const XrCompositionLayerBaseHeader *>(&screen);
                        noteViews("projection", "cinema", screenViews);
                    }
                }
            }
            std::array<XrCompositionLayerQuad, 5> quads{};
            uint32_t quadCount = 0;
            auto quad = [&](const ngb::vr::Pose& pose, Eye& source, XrRect2Di rect, float width, float height, bool alpha, const char* name) {
                auto& q = quads[quadCount++];
                q.type = XR_TYPE_COMPOSITION_LAYER_QUAD;
                q.layerFlags = alpha ? XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT : 0;
                q.space = m_localSpace;
                q.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
                q.subImage.swapchain = source.swapchain;
                q.subImage.imageRect = rect;
                q.pose.orientation = {pose.orientation[0], pose.orientation[1], pose.orientation[2], pose.orientation[3]};
                q.pose.position = {pose.positionMeters[0], pose.positionMeters[1], pose.positionMeters[2]};
                q.size = {width, height};
                layers[layerCount++] = reinterpret_cast<const XrCompositionLayerBaseHeader *>(&q);
                note("quad", name, rect, q.pose, width, height);
            };
            // The HUD and the Bow Crosshair are quads after the projection. Both
            // use premultiplied alpha from the renderer's black/white solve.
            if (projection && ending_hud_show) {
                ngb::vr::Pose pose;
                // About 40 degrees wide at hud_scale 1, at the game's own shape.
                const float width = 2.0f * hud_distance * std::tan(20.0f * 0.01745329252f) * hud_scale;
                if (ngb::vr::hudQuadPose(projection->views, hud_distance, pose))
                    quad(pose, m_hud, {{0, 0}, {int32_t(ngb::vr::kHudWidth), int32_t(ngb::vr::kHudHeight)}},
                         width, width / std::max(ending_hud.aspect, 0.5f), true, "hud");
                if (ending_hud.crosshair && ending_have_origin &&
                    ngb::vr::aimQuadPose(ending_origin, ending_hud.aimRightTan, ending_hud.aimDownTan, hud_distance, pose)) {
                    const float size = 2.0f * hud_distance * ending_hud.crosshairTan;
                    quad(pose, m_hud, {{0, int32_t(ngb::vr::kHudHeight)}, {int32_t(ngb::vr::kHudCrosshair), int32_t(ngb::vr::kHudCrosshair)}},
                         size, size, true, "crosshair");
                }
            }
            if (projection && flat && scene.anchor_valid && ending_panel_valid) {
                // A menu over a paused world dims that world, behind the panel.
                const float distance = scene.shown == kMovie ? cinema_distance : menu_distance;
                ngb::vr::Pose pose;
                if (eyes && ngb::vr::hudQuadPose(projection->views, distance + 0.6f, pose))
                    quad(pose, m_fade, cell(40, false), 6.0f * (distance + 0.6f), 6.0f * (distance + 0.6f), true, "dim");
                // About 50 degrees wide for menus; the cinema's size for movies.
                const float width = scene.shown == kMovie ? cinema_width : 2.0f * menu_distance * std::tan(25.0f * 0.01745329252f);
                quad(scene.anchor, m_panel, {{0, 0}, {int32_t(ngb::vr::kPanelWidth), int32_t(ngb::vr::kPanelHeight)}},
                     width, width * 9.0f / 16.0f, false, "panel");
            }
            if (projection && scene.fade > 0.5f / ngb::vr::kFadeLevels) {
                ngb::vr::Pose pose;
                if (ngb::vr::hudQuadPose(projection->views, 1.0f, pose))
                    quad(pose, m_fade, cell(uint32_t(std::lround(scene.fade * ngb::vr::kFadeLevels)), scene.white), 6.0f, 6.0f, true, "fade");
            }
            if (sidecar) std::fclose(sidecar);
            XrFrameEndInfo endInfo{XR_TYPE_FRAME_END_INFO};
            endInfo.displayTime = displayTime;
            endInfo.environmentBlendMode = m_blendMode;
            endInfo.layerCount = layerCount;
            endInfo.layers = projection ? layers : nullptr;
            nv2a_vk_queue_lock();
            XrResult result = m_xr.endFrame(m_session, &endInfo);
            nv2a_vk_queue_unlock();
            return checkXr(result, "xrEndFrame");
        }

        bool checkXr(XrResult result, const char *call)
        {
            if (XR_SUCCEEDED(result))
                return true;
            char text[XR_MAX_RESULT_STRING_SIZE]{};
            const bool hasText = m_xr.resultToString && m_instance &&
                                 XR_SUCCEEDED(m_xr.resultToString(m_instance, result, text));
            std::fprintf(stderr, "[xr] %s failed: %s (%d)\n", call, hasText ? text : "OpenXR error",
                         static_cast<int>(result));
            return false;
        }

    std::vector<std::string> extensions(bool device) {
        uint32_t n = 0;
        auto list = device ? m_xr.getVulkanDeviceExtensions : m_xr.getVulkanInstanceExtensions;
        if (!checkXr(list(m_instance, m_system, 0, &n, nullptr), "Vulkan extension count")) return {};
        std::vector<char> text(n + 1);
        if (!checkXr(list(m_instance, m_system, n, &n, text.data()), "Vulkan extensions")) return {};
        return splitExtensions(text.data());
    }
    static std::vector<const char*> mergeExtensions(const std::vector<std::string>& required,
                                                   uint32_t count, const char* const* names) {
        std::vector<const char*> result(names, names + count);
        for (const auto& name : required)
            if (std::none_of(result.begin(), result.end(), [&](const char* old) { return name == old; }))
                result.push_back(name.c_str());
        return result;
    }
    VkResult createInstance(PFN_vkGetInstanceProcAddr get, const VkInstanceCreateInfo& info, VkInstance* out) {
        m_getVkProc = get;
        if (!loadOpenXrLibrary()) return VK_ERROR_INITIALIZATION_FAILED;
        XrGraphicsRequirementsVulkan2KHR req{XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN2_KHR};
        if (!checkXr(m_xr.getVulkanRequirements(m_instance, m_system, &req), "xrGetVulkanGraphicsRequirements2KHR"))
            return VK_ERROR_INITIALIZATION_FAILED;
        const auto version = info.pApplicationInfo->apiVersion;
        const auto xrVersion = XR_MAKE_VERSION(VK_API_VERSION_MAJOR(version), VK_API_VERSION_MINOR(version),
                                               VK_API_VERSION_PATCH(version));
        if (xrVersion < req.minApiVersionSupported || xrVersion > req.maxApiVersionSupported) {
            std::fprintf(stderr, "[xr] renderer Vulkan API is outside the runtime's supported range\n");
            return VK_ERROR_INCOMPATIBLE_DRIVER;
        }
        auto required = extensions(false);
        auto names = mergeExtensions(required, info.enabledExtensionCount, info.ppEnabledExtensionNames);
        auto merged = info;
        merged.enabledExtensionCount = uint32_t(names.size());
        merged.ppEnabledExtensionNames = names.data();
        XrVulkanInstanceCreateInfoKHR create{XR_TYPE_VULKAN_INSTANCE_CREATE_INFO_KHR};
        create.systemId = m_system;
        create.pfnGetInstanceProcAddr = get;
        create.vulkanCreateInfo = &merged;
        VkResult result = VK_ERROR_INITIALIZATION_FAILED;
        if (!checkXr(m_xr.createVulkanInstance(m_instance, &create, out, &result), "xrCreateVulkanInstanceKHR"))
            return VK_ERROR_INITIALIZATION_FAILED;
        m_vkInstance = *out;
        return result;
    }
    VkResult physicalDevice(VkInstance instance, VkPhysicalDevice* out) {
        XrVulkanGraphicsDeviceGetInfoKHR info{XR_TYPE_VULKAN_GRAPHICS_DEVICE_GET_INFO_KHR};
        info.systemId = m_system;
        info.vulkanInstance = instance;
        if (!checkXr(m_xr.getVulkanGraphicsDevice(m_instance, &info, out), "xrGetVulkanGraphicsDevice2KHR"))
            return VK_ERROR_INITIALIZATION_FAILED;
        m_physicalDevice = *out;
        return VK_SUCCESS;
    }
    VkResult createDevice(PFN_vkGetInstanceProcAddr get, VkPhysicalDevice physical,
                          const VkDeviceCreateInfo& info, VkDevice* out) {
        if (physical != m_physicalDevice) return VK_ERROR_INCOMPATIBLE_DRIVER;
        auto required = extensions(true);
        auto names = mergeExtensions(required, info.enabledExtensionCount, info.ppEnabledExtensionNames);
        auto merged = info;
        merged.enabledExtensionCount = uint32_t(names.size());
        merged.ppEnabledExtensionNames = names.data();
        XrVulkanDeviceCreateInfoKHR create{XR_TYPE_VULKAN_DEVICE_CREATE_INFO_KHR};
        create.systemId = m_system;
        create.pfnGetInstanceProcAddr = get;
        create.vulkanPhysicalDevice = physical;
        create.vulkanCreateInfo = &merged;
        VkResult result = VK_ERROR_INITIALIZATION_FAILED;
        if (!checkXr(m_xr.createVulkanDevice(m_instance, &create, out, &result), "xrCreateVulkanDeviceKHR"))
            return VK_ERROR_INITIALIZATION_FAILED;
        m_device = *out;
        return result;
    }
    bool attach(VkInstance instance, VkPhysicalDevice physical, VkDevice device, uint32_t family,
                PFN_vkGetInstanceProcAddr get) {
        if (instance != m_vkInstance || physical != m_physicalDevice || device != m_device) return false;
        m_queueFamily = family;
        m_vk.getFormatProperties = reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties>(
            get(instance, "vkGetPhysicalDeviceFormatProperties"));
        m_vk.deviceWaitIdle = reinterpret_cast<PFN_vkDeviceWaitIdle>(get(instance, "vkDeviceWaitIdle"));
        if (!m_vk.getFormatProperties || !createSession() || !createSwapchains() || !ngb::vr::attachInput(m_getXrProc, m_instance, m_session)) return false;
        std::fprintf(stderr, "[xr] borrowed renderer device, queue family=%u index=0\n", family);
        return true;
    }
    bool waitFrame(ngb::vr::FrameTiming& timing) override { timing = m_currentTiming; return true; }
    bool session_stopping = false, inflight = false;
    void waiterMain() {
        std::unique_lock lock(mutex);
        for (;;) {
            cv.wait(lock, [&] { return waiter_stop || allow_wait || end_ready; });
            if (waiter_stop) break;
            if (end_ready) {
                end_ready = false;
                inflight = true;
                auto frame = ending;
                const bool projection = end_projection;
                const int64_t displayTime = ending_time;
                lock.unlock();
                const bool ended = finishFrame(projection ? &frame : nullptr, displayTime);
                lock.lock();
                inflight = false;
                if (!ended) {
                    stop_requested = true;
                    wait_failed = true;
                    ready.store(true, std::memory_order_release);
                    if (wake) wake(wake_user);
                    continue;
                }
                allow_wait = !stop_waits;
            }
            if (!allow_wait || stop_waits) continue;
            allow_wait = false;
            inflight = true;
            lock.unlock();
            XrFrameWaitInfo wait{XR_TYPE_FRAME_WAIT_INFO};
            XrFrameState state{XR_TYPE_FRAME_STATE};
            const XrResult result = m_xr.waitFrame(m_session, &wait, &state);
            timespec waited_at{};
            clock_gettime(CLOCK_MONOTONIC, &waited_at);
            lock.lock();
            pending_begun = false;
            if (XR_SUCCEEDED(result) && !stop_waits) {
                lock.unlock();
                const bool begun = beginWaitedFrame();
                lock.lock();
                pending_begun = begun;
            }
            inflight = false;
            wait_failed = XR_FAILED(result) || !pending_begun;
            pending = {state.predictedDisplayTime, state.predictedDisplayPeriod, state.shouldRender == XR_TRUE,
                       int64_t(waited_at.tv_sec) * 1000000000 + waited_at.tv_nsec};
            ready.store(true, std::memory_order_release);
            if (wake) wake(wake_user);
        }
    }
    void pollEvents() {
        for (;;) {
            XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
            XrResult result = m_xr.pollEvent(m_instance, &event);
            if (result == XR_EVENT_UNAVAILABLE) break;
            if (!checkXr(result, "xrPollEvent")) { stop_requested = true; break; }
            if (event.type == XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED)
                ngb::vr::logInputBindings();
            if (event.type == XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING) {
                auto* change = reinterpret_cast<XrEventDataReferenceSpaceChangePending*>(&event);
                if (change->referenceSpaceType == XR_REFERENCE_SPACE_TYPE_LOCAL)
                    reference_change_time = change->changeTime;
            }
            if (event.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) {
                ngb::vr::suspendInput();
                stop_requested = true;
                session_stopping = true;
                std::lock_guard lock(mutex);
                stop_waits = true;
                allow_wait = false;
            }
            if (event.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
                auto* changed = reinterpret_cast<XrEventDataSessionStateChanged*>(&event);
                m_sessionState = changed->state;
                if (m_sessionState != XR_SESSION_STATE_FOCUSED) ngb::vr::suspendInput();
                std::fprintf(stderr, "[xr] session state=%s\n", sessionStateName(m_sessionState));
                if (m_sessionState == XR_SESSION_STATE_READY && !running && !exit_sent) {
                    XrSessionBeginInfo begin{XR_TYPE_SESSION_BEGIN_INFO};
                    begin.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                    if (!checkXr(m_xr.beginSession(m_session, &begin), "xrBeginSession")) {
                        stop_requested = true;
                        continue;
                    }
                    running = true;
                    if (m_hasRefreshRate) {
                        float hz = 0;
                        if (XR_SUCCEEDED(m_xr.getDisplayRefreshRate(m_session, &hz)))
                            std::fprintf(stderr, "[xr] refresh extension reports %.2f Hz; predicted periods drive display frames\n", hz);
                    }
                    std::lock_guard lock(mutex);
                    allow_wait = true;
                    waiter = std::thread([&] { waiterMain(); });
                    cv.notify_all();
                }
                if (m_sessionState == XR_SESSION_STATE_STOPPING || m_sessionState == XR_SESSION_STATE_LOSS_PENDING ||
                    m_sessionState == XR_SESSION_STATE_EXITING) {
                    session_stopping = true;
                    stop_requested = true;
                    std::lock_guard lock(mutex);
                    stop_waits = true;
                    allow_wait = false;
                }
            }
        }
    }
    // Round 8: one presentation per retained frame, latched here so both eyes,
    // the HUD and the panel agree. Into the cinema at once; out of it after 8
    // game frames without the event, so a cut-out frame stays on the screen.
    void latchScene(const ngb::vr::HudPlan& plan, const ngb::vr::LocatedViews& views) {
        uint8_t want = plan.present;
        if (cutscenes_immersive && want == kCinema) want = kWorld;
        if (plan.generation != presented_generation) {
            presented_generation = plan.generation;
            if (plan.cut) ++cuts_seen;
            if (shown_valid && shown == kCinema && want == kWorld && cinema_hold < 8) { ++cinema_hold; want = kCinema; }
            else cinema_hold = 0;
            if (!shown_valid || want != shown) {
                std::fprintf(stderr, "[xr-scene] shown %u -> %u at generation %u world=%d cut=%d\n",
                             unsigned(shown), unsigned(want), plan.generation, int(plan.world), int(plan.cut));
                shown = want;
                shown_valid = true;
                transitioned = true;
                transition_at = Clock::now();
                ++transitions;
                panel_valid = cinema_valid = false;
                screen_anchor_valid = false;
                if (capture_transitions) {
                    const auto now = Clock::now();
                    for (double s : {0.0, 0.3, 0.7}) captures_due.push_back(now + std::chrono::milliseconds(int(s * 1000)));
                }
            }
        }
        if (shown != kWorld && !screen_anchor_valid) {
            // World-locked, yaw only, at head height: placed when it opens and on recentre.
            screen_anchor_valid = ngb::vr::yawAnchor(views, shown == kPanel ? menu_distance : cinema_distance, screen_anchor);
            if (screen_anchor_valid)
                std::fprintf(stderr, "[xr-scene] screen placed at (%.3f, %.3f, %.3f) for %u\n", screen_anchor.positionMeters[0],
                             screen_anchor.positionMeters[1], screen_anchor.positionMeters[2], unsigned(shown));
        }
        // Every change between world, panel and cinema goes to black at once,
        // holds 0.25 s and comes up over 0.35 s.
        const double t = std::chrono::duration<double>(Clock::now() - transition_at).count();
        fade_now = !fade_on_transition || !transitioned ? 0.0f : t < 0.25 ? 1.0f : t < 0.6 ? float(1 - (t - 0.25) / 0.35) : 0.0f;
    }
    bool drawEyes(const ngb::vr::FrameContext& frame) {
        auto rendered = frame;
        const char* capture = std::getenv("NGB_VR_CAPTURE_TRIGGER");
        rendered.diagnosticCapture = capture && std::remove(capture) == 0;
        // NGB_VR_HUD_OFF_FILE (test only): while it exists the layer is hidden,
        // for a HUD-off comparison of the same world eyes.
        static const char* hud_off = std::getenv("NGB_VR_HUD_OFF_FILE");
        const bool hidden = hud_off && access(hud_off, F_OK) == 0;
        const auto plan = render && hud_query ? hud_query(render_user, frame.timing) : ngb::vr::HudPlan{};
        latchScene(plan, frame.views);
        if (!captures_due.empty() && captures_due.front() <= Clock::now()) {
            captures_due.erase(captures_due.begin());
            rendered.diagnosticCapture = true;
        }
        const bool diagnostic = rendered.diagnosticCapture && applyDiagnosticPose(rendered.views);
        rendered.diagnosticIdentity = diagnostic && diagnostic_identity;
        if (diagnostic) for (unsigned i = 0; i < 2; ++i)
            ngb::vr::makeEyeMatrices(rendered.views.eyes[i], 1, 0.1f, 1000, rendered.eyes[i]);
        rendered.presentation = shown;
        auto live = frame;
        live.presentation = shown;
        capture_frame = rendered.diagnosticCapture;
        acquire_ms = wait_ms = render_ms = release_ms = 0;
        bool ok = render != nullptr;
        hud_plan = shown == kWorld && hud_visible && !hidden ? plan : ngb::vr::HudPlan{};
        hud_plan.present = plan.present; hud_plan.world = plan.world; hud_plan.fade = plan.fade; hud_plan.fadeWhite = plan.fadeWhite;
        hud_plan.generation = plan.generation;
        // The HUD is drawn once per retained game frame; the compositor keeps
        // showing the last released image in between. So is the panel, whose
        // picture doesn't depend on the head. The cinema is drawn every display
        // frame (2026-12-02): within a shot it shows the game part of the way
        // between two frames, as the world does, so 60 Hz and 30 Hz cutscenes
        // move evenly at 72 Hz.
        const bool hud_draw = m_hud.swapchain && hud_plan.show &&
            (!hud_valid || hud_plan.generation != hud_drawn || rendered.diagnosticCapture);
        const bool flat = shown == kPanel || shown == kMovie;
        const bool panel_draw = flat && (!panel_valid || panel_drawn != plan.generation || rendered.diagnosticCapture);
        const bool eyes_draw = shown == kWorld || (flat && plan.world) || shown == kCinema;
        struct Job { Eye* eye; uint32_t id; };
        std::vector<Job> jobs;
        if (!fade_written) jobs.push_back({&m_fade, ngb::vr::kFadeEye});
        if (panel_draw) jobs.push_back({&m_panel, ngb::vr::kPanelEye});
        if (hud_draw) jobs.push_back({&m_hud, ngb::vr::kHudEye});
        if (eyes_draw) { jobs.push_back({&m_eyes[0], 0}); jobs.push_back({&m_eyes[1], 1}); }
        for (size_t i = 0; i < jobs.size() && ok; ++i) {
            auto& eye = *jobs[i].eye;
            XrSwapchainImageAcquireInfo acquire{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
            auto start = Clock::now();
            nv2a_vk_queue_lock();
            XrResult acquired = m_xr.acquireSwapchainImage(eye.swapchain, &acquire, &eye.acquiredIndex);
            nv2a_vk_queue_unlock();
            acquire_ms += std::chrono::duration<double,std::milli>(Clock::now() - start).count();
            if (!checkXr(acquired, "xrAcquireSwapchainImage")) {
                ok = false;
                break;
            }
            eye.acquired = true;
            XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
            wait.timeout = XR_INFINITE_DURATION;
            start = Clock::now();
            const XrResult waited = m_xr.waitSwapchainImage(eye.swapchain, &wait);
            wait_ms += std::chrono::duration<double,std::milli>(Clock::now() - start).count();
            if (waited != XR_SUCCESS) {
                checkXr(waited, "xrWaitSwapchainImage");
                ok = false;
                break;
            }
            eye.waited = true;
            if (eye.acquiredIndex >= eye.images.size()) { ok = false; break; }
        }
        // Acquire everything before recording any of it. The renderer submits
        // the frame's targets together with the last one, so a failed wait
        // cannot strand half an unsubmitted frame.
        for (unsigned pass = 0; pass < (diagnostic && eyes_draw ? 2u : 1u) && ok; ++pass) {
            // Synthetic captures use the real acquired images, but never leave
            // them for the compositor. Restore live views before image release.
            const auto& drawing = pass == 0 ? rendered : live;
            size_t first = 0;
            if (pass == 1) while (first < jobs.size() && jobs[first].id >= 2) ++first;
            for (size_t i = first; i < jobs.size() && ok; ++i) {
                auto& eye = *jobs[i].eye;
                ngb::vr::EyeTarget target{eye.images[eye.acquiredIndex].image, m_format, eye.width, eye.height, jobs[i].id};
                if (jobs[i].id == ngb::vr::kHudEye) { target.width = ngb::vr::kHudWidth; target.height = ngb::vr::kHudHeight; }
                target.last = i + 1 == jobs.size();
                auto start = Clock::now();
                ok = render(render_user, drawing, target);
                if (!ok) {
                    std::fprintf(stderr, "[xr] target %u rendering failed; preserving acquired images until process exit\n", jobs[i].id);
                    std::fflush(nullptr);
                    std::_Exit(1);
                }
                render_ms += std::chrono::duration<double,std::milli>(Clock::now() - start).count();
                if (pass) continue;
                if (jobs[i].id == ngb::vr::kHudEye) { hud_valid = true; hud_drawn = hud_plan.generation; ++hud_draws; }
                if (jobs[i].id == ngb::vr::kPanelEye) { panel_valid = true; panel_drawn = plan.generation; ++panel_draws; }
                if (jobs[i].id == ngb::vr::kFadeEye) fade_written = true;
                if (jobs[i].id == 1 && shown == kCinema) { cinema_valid = true; cinema_drawn = plan.generation; ++cinema_draws; }
            }
        }
        // Everything was submitted on the bound queue. OpenXR's Vulkan binding
        // accepts pending GPU execution at release; our resources stay leased
        // until their submission slot's fence completes.
        for (auto* eye_ptr : {&m_fade, &m_panel, &m_hud, &m_eyes[0], &m_eyes[1]}) if (eye_ptr->waited) {
            auto& eye = *eye_ptr;
            XrSwapchainImageReleaseInfo release{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
            auto start = Clock::now();
            nv2a_vk_queue_lock();
            XrResult released = m_xr.releaseSwapchainImage(eye.swapchain, &release);
            nv2a_vk_queue_unlock();
            release_ms += std::chrono::duration<double,std::milli>(Clock::now() - start).count();
            ok = checkXr(released, "xrReleaseSwapchainImage") && ok;
            if (XR_SUCCEEDED(released)) eye.acquired = eye.waited = false;
        }
        hud_now = hud_plan.show && hud_valid;
        // One fade for every layer: the transition's black and the game's own
        // full-screen fade over its world (not drawn in the eyes).
        const float game = shown == kWorld || shown == kCinema ? std::clamp(plan.fade, 0.0f, 1.0f) : 0.0f;
        fade_alpha = 1.0f - (1.0f - fade_now) * (1.0f - game);
        fade_white = fade_now <= 0 && plan.fadeWhite;
        if (!ok) stop_requested = true;
        return ok;
    }
    bool applyDiagnosticPose(ngb::vr::LocatedViews& views) {
        diagnostic_identity = false;
        const char* path = std::getenv("NGB_VR_POSE_FILE");
        if (!path || !desk_guard || !have_head_origin) return false;
        FILE* file = std::fopen(path, "r");
        if (!file) return false;
        float yaw = 0, pitch = 0, fov_delta = 0;
        int identity = 0;
        const int fields = std::fscanf(file, "%f %f %d %f", &yaw, &pitch, &identity, &fov_delta);
        std::fclose(file);
        if (fields < 3 || !std::isfinite(yaw) || !std::isfinite(pitch) || std::abs(yaw) > 180 || std::abs(pitch) > 60 ||
            !std::isfinite(fov_delta) || std::abs(fov_delta)>0.1f) return false;
        diagnostic_identity = identity != 0;
        auto mul = [](const auto& a, const auto& b) {
            return std::array<float,4>{a[3]*b[0]+a[0]*b[3]+a[1]*b[2]-a[2]*b[1],
                a[3]*b[1]-a[0]*b[2]+a[1]*b[3]+a[2]*b[0],
                a[3]*b[2]+a[0]*b[1]-a[1]*b[0]+a[2]*b[3],
                a[3]*b[3]-a[0]*b[0]-a[1]*b[1]-a[2]*b[2]};
        };
        const float y = yaw * 0.00872664626f, p = pitch * 0.00872664626f;
        auto rotation = mul(head_origin.orientation, mul(std::array<float,4>{0,std::sin(y),0,std::cos(y)},
                                                        std::array<float,4>{std::sin(p),0,0,std::cos(p)}));
        float ipd = 0;
        for (int i = 0; i < 3; ++i) {
            float d = views.eyes[1].pose.positionMeters[i] - views.eyes[0].pose.positionMeters[i];
            ipd += d*d;
        }
        ipd = std::sqrt(ipd);
        if (fields==4) {
            // Capture-only regression: alternate a known FOV delta with a fixed
            // pose/IPD, then redraw the live runtime views before release.
            static const auto original=views;
            static const float original_ipd=ipd;
            ipd=original_ipd;
            for (int i=0;i<2;++i) {
                views.eyes[i].fov=original.eyes[i].fov;
                const float delta=fov_delta*0.01745329252f;
                views.eyes[i].fov.angleLeft-=delta; views.eyes[i].fov.angleRight+=delta;
                views.eyes[i].fov.angleUp+=delta; views.eyes[i].fov.angleDown-=delta;
            }
        }
        const std::array<float,4> inverse{-rotation[0],-rotation[1],-rotation[2],rotation[3]};
        for (int i = 0; i < 2; ++i) {
            auto offset = mul(mul(rotation, std::array<float,4>{(i ? 0.5f : -0.5f)*ipd,0,0,0}), inverse);
            views.eyes[i].pose.orientation = rotation;
            for (int c = 0; c < 3; ++c) views.eyes[i].pose.positionMeters[c] = head_origin.positionMeters[c] + offset[c];
        }
        std::fprintf(stderr, "[xr] capture-only pose yaw=%.1f pitch=%.1f identity=%d fov_delta=%.4f; live views redrawn before release\n",
                     yaw, pitch, identity,fov_delta);
        return true;
    }
    void service(ngb::vr::RenderEye callback, void* user, ngb::vr::HudQuery query) {
        hud_query = query;
        if (!m_session || stopped) return;
        pollEvents();
        if (const char* seconds = std::getenv("NGB_VR_SECONDS"))
            if (std::chrono::duration<double>(Clock::now() - started).count() >= std::atof(seconds)) stop_requested = true;
        if (const char* stop = std::getenv("NGB_VR_STOP_FILE"))
            if (access(stop, F_OK) == 0) stop_requested = true;
        if (stop_requested && !exit_sent) {
            exit_sent = true;
            if (running) checkXr(m_xr.requestExitSession(m_session), "xrRequestExitSession");
            else session_stopping = true;
        }
        bool failed = false, have = false;
        {
            std::lock_guard lock(mutex);
            if (ready.exchange(false, std::memory_order_acquire)) {
                m_currentTiming = pending;
                current_begun = pending_begun;
                begin_ms = waiter_begin_ms;
                failed = wait_failed;
                have = true;
            }
        }
        if (have && !failed && session_stopping) {
            // A begin already in flight when STOPPING arrived still owns one end.
            if (beginFrame()) endFrame(nullptr);
        } else if (have && !failed) {
            if (!ngb::vr::sampleInput(m_sessionState, m_currentTiming.predictedDisplayTimeNs, desk_guard, recenter_pending))
                stop_requested = true;
            render = stop_requested ? nullptr : callback;
            render_user = user;
            auto start = Clock::now();
            auto result = ngb::vr::runWaitedFrame(*this, m_currentTiming,
                render ? +[](void* p, const ngb::vr::FrameContext& f) { return static_cast<Runtime*>(p)->drawEyes(f); } : nullptr,
                this);
            ++frames;
            ++interval_frames;
            const auto time = m_currentTiming.predictedDisplayTimeNs, period = m_currentTiming.predictedDisplayPeriodNs;
            const int64_t delta = previous_display ? time - previous_display : 0;
            if (frames < 10) std::fprintf(stderr, "[xr] timing frame=%llu time=%lld delta_ns=%lld advertised_ns=%lld\n",
                (unsigned long long)frames, (long long)time, (long long)delta, (long long)period);
            // Ignore startup prediction corrections, then learn the median
            // cadence. Keep it fixed so a later slowdown still counts as misses.
            if (!display_step && frames > 16 && delta > 3'000'000) {
                display_samples.push_back(delta);
                if (display_samples.size() == 64) {
                    std::sort(display_samples.begin(), display_samples.end());
                    display_step = display_samples[display_samples.size() / 2];
                }
            }
            if (display_step > 0 && delta > display_step + display_step / 2)
                missed += uint64_t((delta + display_step / 2) / display_step - 1);
            previous_display = time;
            auto now = Clock::now();
            const double elapsed = std::chrono::duration<double>(now - since).count();
            if (elapsed >= 2) {
                std::fprintf(stderr, "[xr] eyes frames=%llu fps=%.2f period_ms=%.3f prediction_step_ms=%.3f missed=%llu app_ms=%.3f projection=%d\n",
                    (unsigned long long)frames, interval_frames / elapsed, period / 1e6, display_step / 1e6, (unsigned long long)missed,
                    std::chrono::duration<double, std::milli>(now - start).count(), result.submittedProjection);
                since = now;
                interval_frames = 0;
                std::fprintf(stderr, "[xr] phases_ms begin=%.3f acquire=%.3f wait=%.3f replay=%.3f release=%.3f\n",
                    begin_ms, acquire_ms, wait_ms, render_ms, release_ms);
                std::fprintf(stderr, "[xr] hud shown=%d redraws=%llu generation=%u crosshair=%u aspect=%.4f\n",
                    int(hud_now), (unsigned long long)hud_draws, hud_plan.generation, unsigned(hud_plan.crosshair), hud_plan.aspect);
                std::fprintf(stderr, "[xr] scene shown=%u world=%d transitions=%llu cuts=%llu panel_redraws=%llu cinema_redraws=%llu fade=%.3f\n",
                    unsigned(shown), int(hud_plan.world), (unsigned long long)transitions, (unsigned long long)cuts_seen,
                    (unsigned long long)panel_draws, (unsigned long long)cinema_draws, fade_alpha);
            }
            if (result.status == ngb::vr::FrameStatus::BeginFailed || result.status == ngb::vr::FrameStatus::EndFailed) {
                failed = true;
                stop_requested = true;
            }
        }
        if (failed) stop_requested = true;
        if (session_stopping) {
            bool can_stop;
            {
                std::lock_guard lock(mutex);
                can_stop = !inflight && !ready.load() && !end_ready;
                allow_wait = false;
                if (can_stop) waiter_stop = true;
                cv.notify_all();
            }
            if (can_stop) shutdown();
        }
    }
    void shutdown() {
        if (stopped) return;
        {
            std::lock_guard lock(mutex);
            waiter_stop = true;
            cv.notify_all();
        }
        if (waiter.joinable()) waiter.join();
        if (running && m_sessionState == XR_SESSION_STATE_STOPPING) {
            if (!checkXr(m_xr.endSession(m_session), "xrEndSession")) teardownFailed();
            std::fprintf(stderr, "[xr] session ended\n");
        }
        running = false;
        if (m_device && m_vk.deviceWaitIdle) {
            nv2a_vk_queue_lock();
            const VkResult result = m_vk.deviceWaitIdle(m_device);
            nv2a_vk_queue_unlock();
            if (result != VK_SUCCESS) teardownFailed();
        }
        for (auto& eye : m_eyes) if (eye.swapchain) m_xr.destroySwapchain(eye.swapchain);
        if (m_hud.swapchain) m_xr.destroySwapchain(m_hud.swapchain);
        if (m_panel.swapchain) m_xr.destroySwapchain(m_panel.swapchain);
        if (m_fade.swapchain) m_xr.destroySwapchain(m_fade.swapchain);
        ngb::vr::suspendInput();
        if (m_localSpace) m_xr.destroySpace(m_localSpace);
        if (m_session && !checkXr(m_xr.destroySession(m_session), "xrDestroySession")) teardownFailed();
        ngb::vr::destroyInput();
        m_session = XR_NULL_HANDLE;
        if (m_instance) m_xr.destroyInstance(m_instance);
        m_instance = XR_NULL_HANDLE;
        if (m_xrLibrary) dlclose(m_xrLibrary);
        m_xrLibrary = nullptr;
        std::fprintf(stderr, "[xr] shutdown frames=%llu missed=%llu; renderer Vulkan device retained\n",
                     (unsigned long long)frames, (unsigned long long)missed);
        stopped = true;
    }
    [[noreturn]] void teardownFailed() {
        std::fprintf(stderr, "[xr] session teardown failed; preserving the device until process exit\n");
        std::fflush(nullptr);
        std::_Exit(1);
    }
};
Runtime runtime;
}

extern "C" int ngb_vr_enabled() {
    static const bool enabled = !std::getenv("NGB_VR") || std::strcmp(std::getenv("NGB_VR"), "0") != 0;
    return enabled;
}
extern "C" int ngb_vr_exiting() { return ngb_vr_enabled() && stop_requested; }
extern "C" void ngb_vr_stop() {
    if (!ngb_vr_enabled() || stopped) return;
    stop_requested = true;
    auto end = Clock::now() + std::chrono::seconds(5);
    while (!stopped && Clock::now() < end) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    if (!stopped) {
        std::fprintf(stderr, "[xr] shutdown did not complete; leaving the device alive until process exit\n");
        std::fflush(nullptr);
        std::_Exit(1);
    }
}
extern "C" VkResult ngb_vr_create_instance(PFN_vkGetInstanceProcAddr get, const VkInstanceCreateInfo* info, VkInstance* out) {
    return runtime.createInstance(get, *info, out);
}
extern "C" VkResult ngb_vr_physical_device(VkInstance instance, VkPhysicalDevice* out) {
    return runtime.physicalDevice(instance, out);
}
extern "C" VkResult ngb_vr_create_device(PFN_vkGetInstanceProcAddr get, VkPhysicalDevice physical, const VkDeviceCreateInfo* info, VkDevice* out) {
    return runtime.createDevice(get, physical, *info, out);
}
namespace ngb::vr {
bool attach(VkInstance i, VkPhysicalDevice p, VkDevice d, uint32_t q, PFN_vkGetInstanceProcAddr get) {
    return !ngb_vr_enabled() || runtime.attach(i, p, d, q, get);
}
void setWake(void (*wake)(void*), void* user) {
    std::lock_guard lock(runtime.mutex);
    runtime.wake = wake;
    runtime.wake_user = user;
}
bool framePending() { return ngb_vr_enabled() && runtime.ready.load(std::memory_order_acquire); }
void service(RenderEye render, void* user, HudQuery hud) { if (ngb_vr_enabled()) runtime.service(render, user, hud); }
void setHeadOrigin(const Pose& pose) { runtime.head_origin = pose; runtime.have_head_origin = true; }
void stopOnRenderer() {
    if (!ngb_vr_enabled() || stopped) return;
    stop_requested = true;
    auto deadline = Clock::now() + std::chrono::seconds(5);
    while (!stopped && Clock::now() < deadline) {
        runtime.service(nullptr, nullptr, nullptr);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (!stopped) {
        std::fprintf(stderr, "[xr] renderer could not close the session; preserving device until process exit\n");
        std::fflush(nullptr);
        std::_Exit(1);
    }
}
}
