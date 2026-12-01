#define XR_USE_GRAPHICS_API_VULKAN
#define XR_NO_PROTOTYPES
#define VK_NO_PROTOTYPES

#include "vr/bridge.h"

#include <vulkan/vulkan.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <limits>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

namespace
{
    using Clock = std::chrono::steady_clock;
    volatile std::sig_atomic_t stopRequested = 0;
    constexpr uint32_t kEyeCount = 2;
    constexpr const char *kOpenXrLoader = "libopenxr_loader.so.1";
    constexpr const char *kVulkanLoader = "libvulkan.so.1";
    constexpr const char *kVulkanEnable = "XR_KHR_vulkan_enable";
    constexpr const char *kVulkanEnable2 = "XR_KHR_vulkan_enable2";
    constexpr const char *kRefreshRate = "XR_FB_display_refresh_rate";
    constexpr const char *kFrameController = "XR_VALVE_frame_controller_interaction";

    void handleStopSignal(int) { stopRequested = 1; }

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

    const char *frameStatusName(ngb::vr::FrameStatus status)
    {
        switch (status)
        {
        case ngb::vr::FrameStatus::Presented: return "presented";
        case ngb::vr::FrameStatus::Empty: return "empty";
        case ngb::vr::FrameStatus::WaitFailed: return "wait_failed";
        case ngb::vr::FrameStatus::BeginFailed: return "begin_failed";
        case ngb::vr::FrameStatus::LocateFailed: return "locate_failed";
        case ngb::vr::FrameStatus::InvalidFrame: return "invalid_frame";
        case ngb::vr::FrameStatus::EndFailed: return "end_failed";
        }
        return "unknown";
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
            std::fprintf(stderr, "[probe] missing OpenXR function %s (result %d)\n", name, static_cast<int>(result));
            return false;
        }
        out = reinterpret_cast<Fn>(function);
        return true;
    }

    template <typename Fn>
    bool loadVkInstanceFunction(PFN_vkGetInstanceProcAddr getProc, VkInstance instance, const char *name, Fn &out)
    {
        out = reinterpret_cast<Fn>(getProc(instance, name));
        if (!out)
            std::fprintf(stderr, "[probe] missing Vulkan instance function %s\n", name);
        return out != nullptr;
    }

    template <typename Fn>
    bool loadVkDeviceFunction(PFN_vkGetDeviceProcAddr getProc, VkDevice device, const char *name, Fn &out)
    {
        out = reinterpret_cast<Fn>(getProc(device, name));
        if (!out)
            std::fprintf(stderr, "[probe] missing Vulkan device function %s\n", name);
        return out != nullptr;
    }

    class OpenXrVulkanProbe final : public ngb::vr::XrInterface
    {
        struct Eye
        {
            XrSwapchain swapchain = XR_NULL_HANDLE;
            uint32_t width = 0;
            uint32_t height = 0;
            std::vector<XrSwapchainImageVulkanKHR> images;
            std::vector<VkImageView> imageViews;
            std::vector<VkFramebuffer> framebuffers;
            uint32_t acquiredIndex = 0;
            bool acquired = false;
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

        struct VkFunctions
        {
            PFN_vkGetPhysicalDeviceQueueFamilyProperties getQueueFamilies = nullptr;
            PFN_vkGetPhysicalDeviceProperties getPhysicalDeviceProperties = nullptr;
            PFN_vkGetPhysicalDeviceFormatProperties getFormatProperties = nullptr;
            PFN_vkDestroyInstance destroyInstance = nullptr;
            PFN_vkGetDeviceProcAddr getDeviceProcAddr = nullptr;
            PFN_vkDestroyDevice destroyDevice = nullptr;
            PFN_vkGetDeviceQueue getDeviceQueue = nullptr;
            PFN_vkCreateCommandPool createCommandPool = nullptr;
            PFN_vkDestroyCommandPool destroyCommandPool = nullptr;
            PFN_vkAllocateCommandBuffers allocateCommandBuffers = nullptr;
            PFN_vkResetCommandBuffer resetCommandBuffer = nullptr;
            PFN_vkBeginCommandBuffer beginCommandBuffer = nullptr;
            PFN_vkEndCommandBuffer endCommandBuffer = nullptr;
            PFN_vkCreateFence createFence = nullptr;
            PFN_vkDestroyFence destroyFence = nullptr;
            PFN_vkWaitForFences waitForFences = nullptr;
            PFN_vkResetFences resetFences = nullptr;
            PFN_vkQueueSubmit queueSubmit = nullptr;
            PFN_vkDeviceWaitIdle deviceWaitIdle = nullptr;
            PFN_vkCreateImageView createImageView = nullptr;
            PFN_vkDestroyImageView destroyImageView = nullptr;
            PFN_vkCreateRenderPass createRenderPass = nullptr;
            PFN_vkDestroyRenderPass destroyRenderPass = nullptr;
            PFN_vkCreateFramebuffer createFramebuffer = nullptr;
            PFN_vkDestroyFramebuffer destroyFramebuffer = nullptr;
            PFN_vkCmdBeginRenderPass cmdBeginRenderPass = nullptr;
            PFN_vkCmdEndRenderPass cmdEndRenderPass = nullptr;
            PFN_vkCmdClearAttachments cmdClearAttachments = nullptr;
        } m_vk;

        void *m_xrLibrary = nullptr;
        void *m_vkLibrary = nullptr;
        PFN_xrGetInstanceProcAddr m_getXrProc = nullptr;
        PFN_vkGetInstanceProcAddr m_getVkProc = nullptr;
        XrInstance m_instance = XR_NULL_HANDLE;
        XrSystemId m_system = XR_NULL_SYSTEM_ID;
        XrSession m_session = XR_NULL_HANDLE;
        XrSpace m_localSpace = XR_NULL_HANDLE;
        XrActionSet m_actionSet = XR_NULL_HANDLE;
        XrAction m_exitAction = XR_NULL_HANDLE;
        XrPath m_rightHand = XR_NULL_PATH;
        VkInstance m_vkInstance = VK_NULL_HANDLE;
        VkPhysicalDevice m_physicalDevice = VK_NULL_HANDLE;
        VkDevice m_device = VK_NULL_HANDLE;
        VkQueue m_queue = VK_NULL_HANDLE;
        VkCommandPool m_commandPool = VK_NULL_HANDLE;
        VkCommandBuffer m_commandBuffer = VK_NULL_HANDLE;
        VkFence m_fence = VK_NULL_HANDLE;
        VkRenderPass m_renderPass = VK_NULL_HANDLE;
        uint32_t m_queueFamily = 0;
        VkFormat m_format = VK_FORMAT_UNDEFINED;
        XrEnvironmentBlendMode m_blendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
        XrSessionState m_sessionState = XR_SESSION_STATE_UNKNOWN;
        ngb::vr::FrameTiming m_currentTiming{};
        std::array<Eye, kEyeCount> m_eyes{};
        bool m_sessionRunning = false;
        bool m_sessionStarted = false;
        bool m_sessionEnded = false;
        bool m_runtimeFailed = false;
        bool m_shutdownComplete = false;
        bool m_shutdownClean = true;
        bool m_shouldExit = false;
        bool m_exitActionPressed = false;
        bool m_renderFailed = false;
        bool m_profileLogged = false;
        bool m_hasRefreshRate = false;
        bool m_hasFrameController = false;
        uint64_t m_frameCount = 0;
        uint64_t m_missedFrames = 0;
        int64_t m_previousDisplayTimeNs = 0;

        bool loadOpenXrLibrary()
        {
            m_xrLibrary = dlopen(kOpenXrLoader, RTLD_NOW | RTLD_LOCAL);
            if (!m_xrLibrary)
            {
                std::fprintf(stderr, "[probe] can't open %s: %s\n", kOpenXrLoader, dlerror());
                return false;
            }
            m_getXrProc = reinterpret_cast<PFN_xrGetInstanceProcAddr>(dlsym(m_xrLibrary, "xrGetInstanceProcAddr"));
            if (!m_getXrProc)
            {
                std::fprintf(stderr, "[probe] OpenXR loader has no xrGetInstanceProcAddr\n");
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
                std::fprintf(stderr, "[probe] runtime does not offer %s\n", kVulkanEnable2);
                return false;
            }
            if (!hasExtension(extensions, kVulkanEnable))
            {
                std::fprintf(stderr, "[probe] runtime does not offer %s, needed to list Vulkan extensions\n", kVulkanEnable);
                return false;
            }

            m_hasRefreshRate = hasExtension(extensions, kRefreshRate);
            m_hasFrameController = hasExtension(extensions, kFrameController);
            if (!m_hasFrameController)
            {
                std::fprintf(stderr, "[probe] runtime does not offer required %s\n", kFrameController);
                return false;
            }
            std::vector<std::string> enabledNames{kVulkanEnable, kVulkanEnable2};
            if (m_hasRefreshRate)
                enabledNames.emplace_back(kRefreshRate);
            if (m_hasFrameController)
                enabledNames.emplace_back(kFrameController);
            std::vector<const char *> enabled;
            enabled.reserve(enabledNames.size());
            for (const std::string &name : enabledNames)
                enabled.push_back(name.c_str());

            XrInstanceCreateInfo createInfo{XR_TYPE_INSTANCE_CREATE_INFO};
            std::snprintf(createInfo.applicationInfo.applicationName, XR_MAX_APPLICATION_NAME_SIZE, "NGB Frame VR Probe");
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
            LOAD_XR(pathToString, "xrPathToString");
            LOAD_XR(createActionSet, "xrCreateActionSet");
            LOAD_XR(destroyActionSet, "xrDestroyActionSet");
            LOAD_XR(createAction, "xrCreateAction");
            LOAD_XR(suggestBindings, "xrSuggestInteractionProfileBindings");
            LOAD_XR(attachActionSets, "xrAttachSessionActionSets");
            LOAD_XR(syncActions, "xrSyncActions");
            LOAD_XR(getActionStateBoolean, "xrGetActionStateBoolean");
            LOAD_XR(getCurrentInteractionProfile, "xrGetCurrentInteractionProfile");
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
                std::fprintf(stderr, "[probe] runtime=%s version=%u.%u.%u\n", instanceProperties.runtimeName,
                             XR_VERSION_MAJOR(instanceProperties.runtimeVersion), XR_VERSION_MINOR(instanceProperties.runtimeVersion),
                             XR_VERSION_PATCH(instanceProperties.runtimeVersion));

            XrSystemGetInfo systemInfo{XR_TYPE_SYSTEM_GET_INFO};
            systemInfo.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
            if (!checkXr(m_xr.getSystem(m_instance, &systemInfo, &m_system), "xrGetSystem"))
                return false;
            XrSystemProperties systemProperties{XR_TYPE_SYSTEM_PROPERTIES};
            if (checkXr(m_xr.getSystemProperties(m_instance, m_system, &systemProperties), "xrGetSystemProperties"))
                std::fprintf(stderr, "[probe] system=%s vendor=%u\n", systemProperties.systemName, systemProperties.vendorId);
            return true;
        }

        bool loadVulkanLibrary()
        {
            m_vkLibrary = dlopen(kVulkanLoader, RTLD_NOW | RTLD_LOCAL);
            if (!m_vkLibrary)
            {
                std::fprintf(stderr, "[probe] can't open %s: %s\n", kVulkanLoader, dlerror());
                return false;
            }
            m_getVkProc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(m_vkLibrary, "vkGetInstanceProcAddr"));
            if (!m_getVkProc)
            {
                std::fprintf(stderr, "[probe] Vulkan loader has no vkGetInstanceProcAddr\n");
                return false;
            }
            return true;
        }

        bool createVulkanDevice()
        {
            XrGraphicsRequirementsVulkan2KHR requirements{XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN2_KHR};
            if (!checkXr(m_xr.getVulkanRequirements(m_instance, m_system, &requirements), "xrGetVulkanGraphicsRequirements2KHR"))
                return false;
            std::fprintf(stderr, "[probe] Vulkan API %u.%u through %u.%u\n", XR_VERSION_MAJOR(requirements.minApiVersionSupported),
                         XR_VERSION_MINOR(requirements.minApiVersionSupported), XR_VERSION_MAJOR(requirements.maxApiVersionSupported),
                         XR_VERSION_MINOR(requirements.maxApiVersionSupported));

            uint32_t instanceExtensionLength = 0;
            if (!checkXr(m_xr.getVulkanInstanceExtensions(m_instance, m_system, 0, &instanceExtensionLength, nullptr),
                         "xrGetVulkanInstanceExtensionsKHR(size)"))
                return false;
            std::vector<char> instanceExtensionText(instanceExtensionLength + 1, '\0');
            if (instanceExtensionLength &&
                !checkXr(m_xr.getVulkanInstanceExtensions(m_instance, m_system, instanceExtensionLength, &instanceExtensionLength,
                                                         instanceExtensionText.data()),
                         "xrGetVulkanInstanceExtensionsKHR"))
                return false;
            const std::vector<std::string> instanceExtensions = splitExtensions(instanceExtensionText.data());
            std::vector<const char *> instanceExtensionNames;
            for (const std::string &name : instanceExtensions)
                instanceExtensionNames.push_back(name.c_str());

            const uint32_t apiMajor = std::max(1u, static_cast<uint32_t>(XR_VERSION_MAJOR(requirements.minApiVersionSupported)));
            const uint32_t apiMinor = static_cast<uint32_t>(XR_VERSION_MINOR(requirements.minApiVersionSupported));
            const uint32_t apiPatch = static_cast<uint32_t>(XR_VERSION_PATCH(requirements.minApiVersionSupported));
            VkApplicationInfo appInfo{VK_STRUCTURE_TYPE_APPLICATION_INFO};
            appInfo.pApplicationName = "NGB Frame VR Probe";
            appInfo.applicationVersion = VK_MAKE_VERSION(1, 0, 0);
            appInfo.pEngineName = "NGB VR Bridge";
            appInfo.engineVersion = VK_MAKE_VERSION(1, 0, 0);
            appInfo.apiVersion = VK_MAKE_VERSION(apiMajor, apiMinor, apiPatch);
            VkInstanceCreateInfo vkCreateInfo{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
            vkCreateInfo.pApplicationInfo = &appInfo;
            vkCreateInfo.enabledExtensionCount = static_cast<uint32_t>(instanceExtensionNames.size());
            vkCreateInfo.ppEnabledExtensionNames = instanceExtensionNames.data();

            XrVulkanInstanceCreateInfoKHR xrCreateInfo{XR_TYPE_VULKAN_INSTANCE_CREATE_INFO_KHR};
            xrCreateInfo.systemId = m_system;
            xrCreateInfo.pfnGetInstanceProcAddr = m_getVkProc;
            xrCreateInfo.vulkanCreateInfo = &vkCreateInfo;
            VkResult vkResult = VK_ERROR_INITIALIZATION_FAILED;
            if (!checkXr(m_xr.createVulkanInstance(m_instance, &xrCreateInfo, &m_vkInstance, &vkResult), "xrCreateVulkanInstanceKHR") ||
                vkResult != VK_SUCCESS)
            {
                std::fprintf(stderr, "[probe] Vulkan instance creation returned VkResult %d\n", static_cast<int>(vkResult));
                return false;
            }

            if (!loadVkInstanceFunction(m_getVkProc, m_vkInstance, "vkGetPhysicalDeviceQueueFamilyProperties", m_vk.getQueueFamilies) ||
                !loadVkInstanceFunction(m_getVkProc, m_vkInstance, "vkGetPhysicalDeviceProperties", m_vk.getPhysicalDeviceProperties) ||
                !loadVkInstanceFunction(m_getVkProc, m_vkInstance, "vkGetPhysicalDeviceFormatProperties", m_vk.getFormatProperties) ||
                !loadVkInstanceFunction(m_getVkProc, m_vkInstance, "vkDestroyInstance", m_vk.destroyInstance) ||
                !loadVkInstanceFunction(m_getVkProc, m_vkInstance, "vkGetDeviceProcAddr", m_vk.getDeviceProcAddr))
                return false;

            XrVulkanGraphicsDeviceGetInfoKHR deviceInfo{XR_TYPE_VULKAN_GRAPHICS_DEVICE_GET_INFO_KHR};
            deviceInfo.systemId = m_system;
            deviceInfo.vulkanInstance = m_vkInstance;
            if (!checkXr(m_xr.getVulkanGraphicsDevice(m_instance, &deviceInfo, &m_physicalDevice), "xrGetVulkanGraphicsDevice2KHR"))
                return false;

            VkPhysicalDeviceProperties properties{};
            m_vk.getPhysicalDeviceProperties(m_physicalDevice, &properties);
            std::fprintf(stderr, "[probe] OpenXR Vulkan device=%s API=%u.%u.%u\n", properties.deviceName,
                         VK_VERSION_MAJOR(properties.apiVersion), VK_VERSION_MINOR(properties.apiVersion),
                         VK_VERSION_PATCH(properties.apiVersion));

            uint32_t familyCount = 0;
            m_vk.getQueueFamilies(m_physicalDevice, &familyCount, nullptr);
            std::vector<VkQueueFamilyProperties> families(familyCount);
            m_vk.getQueueFamilies(m_physicalDevice, &familyCount, families.data());
            bool foundQueue = false;
            for (uint32_t i = 0; i < familyCount; ++i)
            {
                if (families[i].queueCount && (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT))
                {
                    m_queueFamily = i;
                    foundQueue = true;
                    break;
                }
            }
            if (!foundQueue)
            {
                std::fprintf(stderr, "[probe] OpenXR Vulkan device has no graphics queue\n");
                return false;
            }

            uint32_t deviceExtensionLength = 0;
            if (!checkXr(m_xr.getVulkanDeviceExtensions(m_instance, m_system, 0, &deviceExtensionLength, nullptr),
                         "xrGetVulkanDeviceExtensionsKHR(size)"))
                return false;
            std::vector<char> deviceExtensionText(deviceExtensionLength + 1, '\0');
            if (deviceExtensionLength &&
                !checkXr(m_xr.getVulkanDeviceExtensions(m_instance, m_system, deviceExtensionLength, &deviceExtensionLength,
                                                       deviceExtensionText.data()),
                         "xrGetVulkanDeviceExtensionsKHR"))
                return false;
            const std::vector<std::string> deviceExtensions = splitExtensions(deviceExtensionText.data());
            std::vector<const char *> deviceExtensionNames;
            for (const std::string &name : deviceExtensions)
                deviceExtensionNames.push_back(name.c_str());

            const float queuePriority = 1.0f;
            VkDeviceQueueCreateInfo queueInfo{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
            queueInfo.queueFamilyIndex = m_queueFamily;
            queueInfo.queueCount = 1;
            queueInfo.pQueuePriorities = &queuePriority;
            VkDeviceCreateInfo deviceCreateInfo{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
            deviceCreateInfo.queueCreateInfoCount = 1;
            deviceCreateInfo.pQueueCreateInfos = &queueInfo;
            deviceCreateInfo.enabledExtensionCount = static_cast<uint32_t>(deviceExtensionNames.size());
            deviceCreateInfo.ppEnabledExtensionNames = deviceExtensionNames.data();
            XrVulkanDeviceCreateInfoKHR xrDeviceInfo{XR_TYPE_VULKAN_DEVICE_CREATE_INFO_KHR};
            xrDeviceInfo.systemId = m_system;
            xrDeviceInfo.pfnGetInstanceProcAddr = m_getVkProc;
            xrDeviceInfo.vulkanPhysicalDevice = m_physicalDevice;
            xrDeviceInfo.vulkanCreateInfo = &deviceCreateInfo;
            vkResult = VK_ERROR_INITIALIZATION_FAILED;
            if (!checkXr(m_xr.createVulkanDevice(m_instance, &xrDeviceInfo, &m_device, &vkResult), "xrCreateVulkanDeviceKHR") ||
                vkResult != VK_SUCCESS)
            {
                std::fprintf(stderr, "[probe] Vulkan device creation returned VkResult %d\n", static_cast<int>(vkResult));
                return false;
            }
            if (!loadDeviceFunctions())
                return false;
            m_vk.getDeviceQueue(m_device, m_queueFamily, 0, &m_queue);
            std::fprintf(stderr, "[probe] graphics queue family=%u index=0 (OpenXR selected device)\n", m_queueFamily);
            return true;
        }

        bool loadDeviceFunctions()
        {
#define LOAD_VK(member, name)                                                                                              \
    if (!loadVkDeviceFunction(m_vk.getDeviceProcAddr, m_device, name, m_vk.member))                                         \
        return false
            LOAD_VK(destroyDevice, "vkDestroyDevice");
            LOAD_VK(getDeviceQueue, "vkGetDeviceQueue");
            LOAD_VK(createCommandPool, "vkCreateCommandPool");
            LOAD_VK(destroyCommandPool, "vkDestroyCommandPool");
            LOAD_VK(allocateCommandBuffers, "vkAllocateCommandBuffers");
            LOAD_VK(resetCommandBuffer, "vkResetCommandBuffer");
            LOAD_VK(beginCommandBuffer, "vkBeginCommandBuffer");
            LOAD_VK(endCommandBuffer, "vkEndCommandBuffer");
            LOAD_VK(createFence, "vkCreateFence");
            LOAD_VK(destroyFence, "vkDestroyFence");
            LOAD_VK(waitForFences, "vkWaitForFences");
            LOAD_VK(resetFences, "vkResetFences");
            LOAD_VK(queueSubmit, "vkQueueSubmit");
            LOAD_VK(deviceWaitIdle, "vkDeviceWaitIdle");
            LOAD_VK(createImageView, "vkCreateImageView");
            LOAD_VK(destroyImageView, "vkDestroyImageView");
            LOAD_VK(createRenderPass, "vkCreateRenderPass");
            LOAD_VK(destroyRenderPass, "vkDestroyRenderPass");
            LOAD_VK(createFramebuffer, "vkCreateFramebuffer");
            LOAD_VK(destroyFramebuffer, "vkDestroyFramebuffer");
            LOAD_VK(cmdBeginRenderPass, "vkCmdBeginRenderPass");
            LOAD_VK(cmdEndRenderPass, "vkCmdEndRenderPass");
            LOAD_VK(cmdClearAttachments, "vkCmdClearAttachments");
#undef LOAD_VK
            VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
            poolInfo.queueFamilyIndex = m_queueFamily;
            poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
            if (!checkVk(m_vk.createCommandPool(m_device, &poolInfo, nullptr, &m_commandPool), "vkCreateCommandPool"))
                return false;
            VkCommandBufferAllocateInfo commandInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
            commandInfo.commandPool = m_commandPool;
            commandInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            commandInfo.commandBufferCount = 1;
            if (!checkVk(m_vk.allocateCommandBuffers(m_device, &commandInfo, &m_commandBuffer), "vkAllocateCommandBuffers"))
                return false;
            VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;
            return checkVk(m_vk.createFence(m_device, &fenceInfo, nullptr, &m_fence), "vkCreateFence");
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
            std::fprintf(stderr, "[probe] OpenXR session uses the runtime-selected Vulkan device through %s\n", kVulkanEnable2);

            XrReferenceSpaceCreateInfo spaceInfo{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
            spaceInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
            spaceInfo.poseInReferenceSpace.orientation.w = 1.0f;
            if (!checkXr(m_xr.createReferenceSpace(m_session, &spaceInfo, &m_localSpace), "xrCreateReferenceSpace(LOCAL)"))
                return false;
            return true;
        }

        bool chooseFormat(const std::vector<int64_t> &formats)
        {
            const std::array<VkFormat, 6> preferred = {
                VK_FORMAT_R8G8B8A8_SRGB,
                VK_FORMAT_B8G8R8A8_SRGB,
                VK_FORMAT_R8G8B8A8_UNORM,
                VK_FORMAT_B8G8R8A8_UNORM,
                VK_FORMAT_A2B10G10R10_UNORM_PACK32,
                VK_FORMAT_R16G16B16A16_SFLOAT,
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
            for (int64_t formatValue : formats)
            {
                const VkFormat candidate = static_cast<VkFormat>(formatValue);
                VkFormatProperties properties{};
                m_vk.getFormatProperties(m_physicalDevice, candidate, &properties);
                if (properties.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)
                {
                    m_format = candidate;
                    return true;
                }
            }
            std::fprintf(stderr, "[probe] runtime has no color attachment format this Vulkan device can render to\n");
            return false;
        }

        bool createRenderPass()
        {
            VkAttachmentDescription color{};
            color.format = m_format;
            color.samples = VK_SAMPLE_COUNT_1_BIT;
            color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            color.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            color.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            color.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            color.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            VkAttachmentReference colorReference{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
            VkSubpassDescription subpass{};
            subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
            subpass.colorAttachmentCount = 1;
            subpass.pColorAttachments = &colorReference;
            VkSubpassDependency dependency{};
            dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
            dependency.dstSubpass = 0;
            dependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            dependency.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            dependency.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
            info.attachmentCount = 1;
            info.pAttachments = &color;
            info.subpassCount = 1;
            info.pSubpasses = &subpass;
            info.dependencyCount = 1;
            info.pDependencies = &dependency;
            return checkVk(m_vk.createRenderPass(m_device, &info, nullptr, &m_renderPass), "vkCreateRenderPass");
        }

        bool createEyeSwapchain(uint32_t eyeIndex, const XrViewConfigurationView &viewConfig)
        {
            Eye &eye = m_eyes[eyeIndex];
            eye.width = std::min(viewConfig.recommendedImageRectWidth, viewConfig.maxImageRectWidth);
            eye.height = std::min(viewConfig.recommendedImageRectHeight, viewConfig.maxImageRectHeight);
            if (!eye.width || !eye.height)
                return false;

            XrSwapchainCreateInfo createInfo{XR_TYPE_SWAPCHAIN_CREATE_INFO};
            createInfo.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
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

            eye.imageViews.resize(imageCount, VK_NULL_HANDLE);
            eye.framebuffers.resize(imageCount, VK_NULL_HANDLE);
            for (uint32_t i = 0; i < imageCount; ++i)
            {
                VkImageViewCreateInfo viewInfo{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
                viewInfo.image = eye.images[i].image;
                viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
                viewInfo.format = m_format;
                viewInfo.components = {VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
                                       VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY};
                viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                viewInfo.subresourceRange.baseMipLevel = 0;
                viewInfo.subresourceRange.levelCount = 1;
                viewInfo.subresourceRange.baseArrayLayer = 0;
                viewInfo.subresourceRange.layerCount = 1;
                if (!checkVk(m_vk.createImageView(m_device, &viewInfo, nullptr, &eye.imageViews[i]), "vkCreateImageView"))
                    return false;
                VkFramebufferCreateInfo framebufferInfo{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
                framebufferInfo.renderPass = m_renderPass;
                framebufferInfo.attachmentCount = 1;
                framebufferInfo.pAttachments = &eye.imageViews[i];
                framebufferInfo.width = eye.width;
                framebufferInfo.height = eye.height;
                framebufferInfo.layers = 1;
                if (!checkVk(m_vk.createFramebuffer(m_device, &framebufferInfo, nullptr, &eye.framebuffers[i]), "vkCreateFramebuffer"))
                    return false;
            }
            std::fprintf(stderr, "[probe] eye %s recommended=%ux%u max=%ux%u swapchain=%ux%u images=%u\n",
                         eyeIndex == 0 ? "left" : "right", viewConfig.recommendedImageRectWidth,
                         viewConfig.recommendedImageRectHeight, viewConfig.maxImageRectWidth,
                         viewConfig.maxImageRectHeight, eye.width, eye.height, imageCount);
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
                std::fprintf(stderr, "[probe] runtime does not offer opaque environment blending\n");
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
                std::fprintf(stderr, "[probe] expected two primary stereo views, runtime reported %u\n", viewCount);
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
            std::fprintf(stderr, "[probe] swapchain format=%s (%d) blend=OPAQUE\n", vkFormatName(m_format), static_cast<int>(m_format));
            if (!createRenderPass())
                return false;
            for (uint32_t eye = 0; eye < kEyeCount; ++eye)
                if (!createEyeSwapchain(eye, viewConfigs[eye]))
                    return false;
            return true;
        }

        bool suggestExitBinding(XrPath interactionProfile, const char *profileName, const char *component)
        {
            XrPath componentPath = XR_NULL_PATH;
            if (!checkXr(m_xr.stringToPath(m_instance, component, &componentPath), "xrStringToPath(controller component)"))
                return false;
            XrActionSuggestedBinding binding{m_exitAction, componentPath};
            XrInteractionProfileSuggestedBinding suggestion{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
            suggestion.interactionProfile = interactionProfile;
            suggestion.countSuggestedBindings = 1;
            suggestion.suggestedBindings = &binding;
            const XrResult result = m_xr.suggestBindings(m_instance, &suggestion);
            std::fprintf(stderr, "[probe] controller binding %s %s: %s (%d)\n", profileName, component,
                         XR_SUCCEEDED(result) ? "accepted" : "unavailable", static_cast<int>(result));
            return XR_SUCCEEDED(result);
        }

        bool createActions()
        {
            XrActionSetCreateInfo setInfo{XR_TYPE_ACTION_SET_CREATE_INFO};
            std::snprintf(setInfo.actionSetName, XR_MAX_ACTION_SET_NAME_SIZE, "probe");
            std::snprintf(setInfo.localizedActionSetName, XR_MAX_LOCALIZED_ACTION_NAME_SIZE, "VR Probe");
            setInfo.priority = 0;
            if (!checkXr(m_xr.createActionSet(m_instance, &setInfo, &m_actionSet), "xrCreateActionSet"))
                return false;
            if (!checkXr(m_xr.stringToPath(m_instance, "/user/hand/right", &m_rightHand), "xrStringToPath(right hand)"))
                return false;
            XrActionCreateInfo actionInfo{XR_TYPE_ACTION_CREATE_INFO};
            actionInfo.actionType = XR_ACTION_TYPE_BOOLEAN_INPUT;
            actionInfo.countSubactionPaths = 1;
            actionInfo.subactionPaths = &m_rightHand;
            std::snprintf(actionInfo.actionName, XR_MAX_ACTION_NAME_SIZE, "exit_probe");
            std::snprintf(actionInfo.localizedActionName, XR_MAX_LOCALIZED_ACTION_NAME_SIZE, "Exit Probe");
            if (!checkXr(m_xr.createAction(m_actionSet, &actionInfo, &m_exitAction), "xrCreateAction(exit)"))
                return false;

            XrPath profile = XR_NULL_PATH;
            const bool bound = checkXr(m_xr.stringToPath(m_instance, "/interaction_profiles/valve/frame_controller_valve", &profile),
                                       "xrStringToPath(Frame profile)") &&
                               suggestExitBinding(profile, "Frame", "/user/hand/right/input/a/click");
            if (!bound)
            {
                std::fprintf(stderr, "[probe] required right A binding for the Frame controller profile was not accepted\n");
                return false;
            }

            XrSessionActionSetsAttachInfo attachInfo{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
            attachInfo.countActionSets = 1;
            attachInfo.actionSets = &m_actionSet;
            return checkXr(m_xr.attachActionSets(m_session, &attachInfo), "xrAttachSessionActionSets");
        }

        void logRefreshRate()
        {
            if (!m_hasRefreshRate)
            {
                std::fprintf(stderr, "[probe] XR_FB_display_refresh_rate unavailable; rate will come from display period\n");
                return;
            }
            uint32_t count = 0;
            if (checkXr(m_xr.enumerateDisplayRefreshRates(m_session, 0, &count, nullptr), "xrEnumerateDisplayRefreshRatesFB(size)"))
            {
                std::vector<float> rates(count);
                if (checkXr(m_xr.enumerateDisplayRefreshRates(m_session, count, &count, rates.data()),
                            "xrEnumerateDisplayRefreshRatesFB"))
                {
                    std::fprintf(stderr, "[probe] refresh rates offered=");
                    for (uint32_t i = 0; i < count; ++i)
                        std::fprintf(stderr, "%s%.2f", i ? "," : "", rates[i]);
                    std::fputc('\n', stderr);
                }
            }
            float current = 0.0f;
            if (checkXr(m_xr.getDisplayRefreshRate(m_session, &current), "xrGetDisplayRefreshRateFB"))
                std::fprintf(stderr, "[probe] refresh current=%.2f Hz\n", current);
        }

        bool initialize()
        {
            if (!loadOpenXrLibrary() || !loadVulkanLibrary() || !createVulkanDevice() || !createSession() ||
                !createSwapchains() || !createActions())
                return false;
            return true;
        }

        bool renderEyes(const ngb::vr::FrameContext &frame)
        {
            std::array<Eye *, kEyeCount> acquired{};
            const auto releaseAcquired = [&]() {
                const bool any = acquired[0] != nullptr || acquired[1] != nullptr;
                if (any && m_device)
                    m_vk.deviceWaitIdle(m_device);
                for (Eye *eye : acquired)
                {
                    if (eye && eye->acquired)
                    {
                        XrSwapchainImageReleaseInfo releaseInfo{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
                        m_xr.releaseSwapchainImage(eye->swapchain, &releaseInfo);
                        eye->acquired = false;
                    }
                }
            };
            for (uint32_t index = 0; index < kEyeCount; ++index)
            {
                Eye &eye = m_eyes[index];
                XrSwapchainImageAcquireInfo acquireInfo{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
                if (!checkXr(m_xr.acquireSwapchainImage(eye.swapchain, &acquireInfo, &eye.acquiredIndex),
                             index == 0 ? "xrAcquireSwapchainImage(left)" : "xrAcquireSwapchainImage(right)"))
                {
                    releaseAcquired();
                    return false;
                }
                eye.acquired = true;
                acquired[index] = &eye;
                if (eye.acquiredIndex >= eye.framebuffers.size())
                {
                    std::fprintf(stderr, "[probe] runtime returned an out-of-range swapchain image index\n");
                    releaseAcquired();
                    return false;
                }
                XrSwapchainImageWaitInfo waitInfo{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
                waitInfo.timeout = XR_INFINITE_DURATION;
                if (!checkXr(m_xr.waitSwapchainImage(eye.swapchain, &waitInfo),
                             index == 0 ? "xrWaitSwapchainImage(left)" : "xrWaitSwapchainImage(right)"))
                {
                    releaseAcquired();
                    return false;
                }
            }

            if (!checkVk(m_vk.waitForFences(m_device, 1, &m_fence, VK_TRUE, std::numeric_limits<uint64_t>::max()),
                         "vkWaitForFences(before eye render)"))
            {
                releaseAcquired();
                return false;
            }
            if (!checkVk(m_vk.resetFences(m_device, 1, &m_fence), "vkResetFences") ||
                !checkVk(m_vk.resetCommandBuffer(m_commandBuffer, 0), "vkResetCommandBuffer"))
            {
                releaseAcquired();
                return false;
            }
            VkCommandBufferBeginInfo beginInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            if (!checkVk(m_vk.beginCommandBuffer(m_commandBuffer, &beginInfo), "vkBeginCommandBuffer"))
            {
                releaseAcquired();
                return false;
            }

            for (uint32_t index = 0; index < kEyeCount; ++index)
            {
                Eye &eye = m_eyes[index];
                VkClearValue clear{};
                if (index == 0)
                {
                    clear.color.float32[0] = 0.12f;
                    clear.color.float32[1] = 0.015f;
                    clear.color.float32[2] = 0.02f;
                }
                else
                {
                    clear.color.float32[0] = 0.015f;
                    clear.color.float32[1] = 0.025f;
                    clear.color.float32[2] = 0.14f;
                }
                clear.color.float32[3] = 1.0f;
                VkRenderPassBeginInfo renderInfo{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
                renderInfo.renderPass = m_renderPass;
                renderInfo.framebuffer = eye.framebuffers[eye.acquiredIndex];
                renderInfo.renderArea = {{0, 0}, {eye.width, eye.height}};
                renderInfo.clearValueCount = 1;
                renderInfo.pClearValues = &clear;
                m_vk.cmdBeginRenderPass(m_commandBuffer, &renderInfo, VK_SUBPASS_CONTENTS_INLINE);
                constexpr uint32_t rectCount = 1;
                const VkClearRect marker = markerRect(frame.eyes[index], eye.width, eye.height);
                if (marker.rect.extent.width && marker.rect.extent.height)
                {
                    VkClearAttachment attachment{};
                    attachment.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                    attachment.colorAttachment = 0;
                    attachment.clearValue.color.float32[0] = 1.0f;
                    attachment.clearValue.color.float32[1] = 1.0f;
                    attachment.clearValue.color.float32[2] = 1.0f;
                    attachment.clearValue.color.float32[3] = 1.0f;
                    m_vk.cmdClearAttachments(m_commandBuffer, 1, &attachment, rectCount, &marker);
                }
                m_vk.cmdEndRenderPass(m_commandBuffer);
            }
            if (!checkVk(m_vk.endCommandBuffer(m_commandBuffer), "vkEndCommandBuffer"))
            {
                releaseAcquired();
                return false;
            }
            {
                VkSubmitInfo submitInfo{VK_STRUCTURE_TYPE_SUBMIT_INFO};
                submitInfo.commandBufferCount = 1;
                submitInfo.pCommandBuffers = &m_commandBuffer;
                if (!checkVk(m_vk.queueSubmit(m_queue, 1, &submitInfo, m_fence), "vkQueueSubmit") ||
                    !checkVk(m_vk.waitForFences(m_device, 1, &m_fence, VK_TRUE, std::numeric_limits<uint64_t>::max()),
                             "vkWaitForFences(after eye render)"))
                {
                    releaseAcquired();
                    return false;
                }
            }
            for (uint32_t index = 0; index < kEyeCount; ++index)
            {
                XrSwapchainImageReleaseInfo releaseInfo{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
                if (!checkXr(m_xr.releaseSwapchainImage(m_eyes[index].swapchain, &releaseInfo),
                             index == 0 ? "xrReleaseSwapchainImage(left)" : "xrReleaseSwapchainImage(right)"))
                {
                    releaseAcquired();
                    return false;
                }
                m_eyes[index].acquired = false;
            }
            return true;
        }

        static VkClearRect markerRect(const ngb::vr::EyeMatrices &matrices, uint32_t width, uint32_t height)
        {
            const float worldPoint[4] = {0.0f, 0.0f, -2.0f, 1.0f};
            float viewPoint[4]{};
            for (int row = 0; row < 4; ++row)
                for (int column = 0; column < 4; ++column)
                    viewPoint[row] += matrices.view[column * 4 + row] * worldPoint[column];
            float clip[4]{};
            for (int row = 0; row < 4; ++row)
                for (int column = 0; column < 4; ++column)
                    clip[row] += matrices.projection[column * 4 + row] * viewPoint[column];

            VkClearRect result{};
            result.layerCount = 1;
            if (clip[3] <= 0.0f || !std::isfinite(clip[0]) || !std::isfinite(clip[1]) || !std::isfinite(clip[3]))
                return result;
            const float ndcX = clip[0] / clip[3];
            const float ndcY = clip[1] / clip[3];
            const float centerX = (ndcX + 1.0f) * 0.5f * static_cast<float>(width);
            const float centerY = (ndcY + 1.0f) * 0.5f * static_cast<float>(height);
            const float size = std::max(2.0f, std::fabs(matrices.projection[0]) * 0.05f / clip[3] *
                                                   static_cast<float>(width) * 0.5f);
            const int32_t left = std::clamp(static_cast<int32_t>(std::floor(centerX - size * 0.5f)), 0,
                                            static_cast<int32_t>(width));
            const int32_t top = std::clamp(static_cast<int32_t>(std::floor(centerY - size * 0.5f)), 0,
                                           static_cast<int32_t>(height));
            const int32_t right = std::clamp(static_cast<int32_t>(std::ceil(centerX + size * 0.5f)), 0,
                                             static_cast<int32_t>(width));
            const int32_t bottom = std::clamp(static_cast<int32_t>(std::ceil(centerY + size * 0.5f)), 0,
                                              static_cast<int32_t>(height));
            result.rect.offset = {left, top};
            result.rect.extent = {static_cast<uint32_t>(std::max(0, right - left)),
                                  static_cast<uint32_t>(std::max(0, bottom - top))};
            return result;
        }

        bool pollActions()
        {
            if (!m_actionSet || !m_exitAction)
                return true;
            XrActiveActionSet active{m_actionSet, XR_NULL_PATH};
            XrActionsSyncInfo syncInfo{XR_TYPE_ACTIONS_SYNC_INFO};
            syncInfo.countActiveActionSets = 1;
            syncInfo.activeActionSets = &active;
            if (!checkXr(m_xr.syncActions(m_session, &syncInfo), "xrSyncActions"))
                return false;
            XrActionStateGetInfo getInfo{XR_TYPE_ACTION_STATE_GET_INFO};
            getInfo.action = m_exitAction;
            getInfo.subactionPath = m_rightHand;
            XrActionStateBoolean state{XR_TYPE_ACTION_STATE_BOOLEAN};
            if (!checkXr(m_xr.getActionStateBoolean(m_session, &getInfo, &state), "xrGetActionStateBoolean(exit)"))
                return false;
            if (state.isActive && state.currentState)
                m_exitActionPressed = true;
            return true;
        }

        void logActiveProfile()
        {
            if (m_profileLogged)
                return;
            m_profileLogged = true;
            XrInteractionProfileState profile{XR_TYPE_INTERACTION_PROFILE_STATE};
            if (!checkXr(m_xr.getCurrentInteractionProfile(m_session, m_rightHand, &profile), "xrGetCurrentInteractionProfile"))
                return;
            char path[XR_MAX_PATH_LENGTH]{};
            uint32_t length = 0;
            if (profile.interactionProfile != XR_NULL_PATH &&
                checkXr(m_xr.pathToString(m_instance, profile.interactionProfile, sizeof(path), &length, path),
                        "xrPathToString(active profile)"))
                std::fprintf(stderr, "[probe] active right controller profile=%s\n", path);
        }

    public:
        ~OpenXrVulkanProbe() { shutdown(); }

        bool start()
        {
            if (!initialize())
                return false;
            return true;
        }

        bool waitFrame(ngb::vr::FrameTiming &timing) override
        {
            XrFrameWaitInfo waitInfo{XR_TYPE_FRAME_WAIT_INFO};
            XrFrameState frameState{XR_TYPE_FRAME_STATE};
            if (!checkXr(m_xr.waitFrame(m_session, &waitInfo, &frameState), "xrWaitFrame"))
                return false;
            m_currentTiming = {frameState.predictedDisplayTime, frameState.predictedDisplayPeriod, frameState.shouldRender == XR_TRUE};
            timing = m_currentTiming;
            return true;
        }

        bool beginFrame() override
        {
            XrFrameBeginInfo beginInfo{XR_TYPE_FRAME_BEGIN_INFO};
            return checkXr(m_xr.beginFrame(m_session, &beginInfo), "xrBeginFrame");
        }

        bool locateViews(int64_t displayTimeNs, ngb::vr::LocatedViews &views) override
        {
            if (m_sessionState == XR_SESSION_STATE_FOCUSED)
                pollActions();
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
            return true;
        }

        bool endFrame(const ngb::vr::FrameContext *projection) override
        {
            std::array<XrCompositionLayerProjectionView, kEyeCount> views{};
            XrCompositionLayerProjection layer{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
            if (projection)
            {
                for (uint32_t i = 0; i < kEyeCount; ++i)
                {
                    XrCompositionLayerProjectionView &view = views[i];
                    view.type = XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW;
                    view.pose.orientation = {projection->views.eyes[i].pose.orientation[0],
                                             projection->views.eyes[i].pose.orientation[1],
                                             projection->views.eyes[i].pose.orientation[2],
                                             projection->views.eyes[i].pose.orientation[3]};
                    view.pose.position = {projection->views.eyes[i].pose.positionMeters[0],
                                          projection->views.eyes[i].pose.positionMeters[1],
                                          projection->views.eyes[i].pose.positionMeters[2]};
                    view.fov = {projection->views.eyes[i].fov.angleLeft, projection->views.eyes[i].fov.angleRight,
                                projection->views.eyes[i].fov.angleUp, projection->views.eyes[i].fov.angleDown};
                    view.subImage.swapchain = m_eyes[i].swapchain;
                    view.subImage.imageRect.offset = {0, 0};
                    view.subImage.imageRect.extent = {static_cast<int32_t>(m_eyes[i].width),
                                                      static_cast<int32_t>(m_eyes[i].height)};
                    view.subImage.imageArrayIndex = 0;
                }
                layer.space = m_localSpace;
                layer.viewCount = kEyeCount;
                layer.views = views.data();
            }
            const XrCompositionLayerBaseHeader *layers[] = {
                reinterpret_cast<const XrCompositionLayerBaseHeader *>(&layer),
            };
            XrFrameEndInfo endInfo{XR_TYPE_FRAME_END_INFO};
            endInfo.displayTime = m_currentTiming.predictedDisplayTimeNs;
            endInfo.environmentBlendMode = m_blendMode;
            endInfo.layerCount = projection ? 1u : 0u;
            endInfo.layers = projection ? layers : nullptr;
            return checkXr(m_xr.endFrame(m_session, &endInfo), "xrEndFrame");
        }

        bool draw(const ngb::vr::FrameContext &frame)
        {
            m_renderFailed = !renderEyes(frame);
            return !m_renderFailed;
        }

        void noteFrame(const ngb::vr::FrameResult &result, double cpuMs)
        {
            ++m_frameCount;
            const int64_t displayTime = result.context.timing.predictedDisplayTimeNs;
            const int64_t period = result.context.timing.predictedDisplayPeriodNs;
            uint64_t missed = 0;
            if (m_previousDisplayTimeNs > 0 && period > 0 && displayTime > m_previousDisplayTimeNs)
            {
                const int64_t delta = displayTime - m_previousDisplayTimeNs;
                if (delta > period + period / 2)
                {
                    const uint64_t periods = static_cast<uint64_t>((delta + period / 2) / period);
                    missed = periods > 0 ? periods - 1 : 0;
                }
            }
            m_previousDisplayTimeNs = displayTime;
            m_missedFrames += missed;
            const double hz = period > 0 ? 1.0e9 / static_cast<double>(period) : 0.0;
            std::fprintf(stderr, "[probe] frame=%llu predicted_ns=%lld period_ms=%.3f rate_hz=%.2f shouldRender=%d "
                                 "status=%s layer=%s missed=%llu total_missed=%llu app_ms=%.3f\n",
                         static_cast<unsigned long long>(m_frameCount), static_cast<long long>(displayTime),
                         static_cast<double>(period) / 1.0e6, hz, result.context.timing.shouldRender ? 1 : 0,
                         frameStatusName(result.status), result.submittedProjection ? "projection" : "none",
                         static_cast<unsigned long long>(missed),
                         static_cast<unsigned long long>(m_missedFrames), cpuMs);
            if (result.hasContext)
            {
                for (uint32_t i = 0; i < kEyeCount; ++i)
                {
                    const ngb::vr::View &view = result.context.views.eyes[i];
                    constexpr double toDegrees = 57.29577951308232;
                    std::fprintf(stderr, "[probe] view=%s pose_m=(%.4f,%.4f,%.4f) quat_xyzw=(%.5f,%.5f,%.5f,%.5f) "
                                         "fov_deg=(L%.2f,R%.2f,U%.2f,D%.2f)\n",
                                 i == 0 ? "left" : "right", view.pose.positionMeters[0], view.pose.positionMeters[1],
                                 view.pose.positionMeters[2], view.pose.orientation[0], view.pose.orientation[1],
                                 view.pose.orientation[2], view.pose.orientation[3], view.fov.angleLeft * toDegrees,
                                 view.fov.angleRight * toDegrees, view.fov.angleUp * toDegrees, view.fov.angleDown * toDegrees);
                }
            }
        }

        void pollEvents()
        {
            XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
            while (m_xr.pollEvent(m_instance, &event) == XR_SUCCESS)
            {
                if (event.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED)
                {
                    const auto *changed = reinterpret_cast<const XrEventDataSessionStateChanged *>(&event);
                    m_sessionState = changed->state;
                    std::fprintf(stderr, "[probe] session state=%s time=%lld\n", sessionStateName(m_sessionState),
                                 static_cast<long long>(changed->time));
                    if (m_sessionState == XR_SESSION_STATE_READY && !m_sessionRunning)
                    {
                        XrSessionBeginInfo beginInfo{XR_TYPE_SESSION_BEGIN_INFO};
                        beginInfo.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                        if (checkXr(m_xr.beginSession(m_session, &beginInfo), "xrBeginSession"))
                        {
                            m_sessionRunning = true;
                            m_sessionStarted = true;
                            logRefreshRate();
                        }
                    }
                    else if (m_sessionState == XR_SESSION_STATE_FOCUSED)
                    {
                        m_profileLogged = false;
                        logActiveProfile();
                    }
                    else if (m_sessionState == XR_SESSION_STATE_STOPPING && m_sessionRunning)
                    {
                        if (checkXr(m_xr.endSession(m_session), "xrEndSession"))
                        {
                            m_sessionRunning = false;
                            m_sessionEnded = true;
                            std::fprintf(stderr, "[probe] xrEndSession completed\n");
                        }
                        else
                        {
                            m_runtimeFailed = true;
                            m_shouldExit = true;
                        }
                    }
                    else if (m_sessionState == XR_SESSION_STATE_EXITING || m_sessionState == XR_SESSION_STATE_LOSS_PENDING)
                        m_shouldExit = true;
                }
                event = {XR_TYPE_EVENT_DATA_BUFFER};
            }
        }

        void requestExit()
        {
            if (m_sessionRunning)
            {
                if (!checkXr(m_xr.requestExitSession(m_session), "xrRequestExitSession"))
                    m_runtimeFailed = true;
            }
            else
                m_shouldExit = true;
        }

        int run(double seconds)
        {
            if (!start())
                return 1;
            const auto startedAt = Clock::now();
            const auto duration = std::chrono::duration<double>(seconds);
            bool exitRequested = false;
            Clock::time_point exitDeadline = Clock::time_point::max();
            while (!m_shouldExit && !m_exitActionPressed && !stopRequested)
            {
                pollEvents();
                const auto now = Clock::now();
                if (!exitRequested && now - startedAt >= duration)
                {
                    std::fprintf(stderr, "[probe] time limit reached after %.1f seconds\n", seconds);
                    requestExit();
                    exitRequested = true;
                    exitDeadline = Clock::now() + std::chrono::seconds(3);
                }
                if (m_shouldExit || m_exitActionPressed)
                    break;
                if (m_sessionRunning)
                {
                    const auto frameStarted = Clock::now();
                    const ngb::vr::FrameResult result = ngb::vr::runFrame(*this, renderCallback, this, 1.0f, 0.05f, 100.0f);
                    const double frameMs = std::chrono::duration<double, std::milli>(Clock::now() - frameStarted).count();
                    noteFrame(result, frameMs);
                    if (result.status == ngb::vr::FrameStatus::WaitFailed || result.status == ngb::vr::FrameStatus::BeginFailed ||
                        result.status == ngb::vr::FrameStatus::EndFailed || m_renderFailed)
                    {
                        m_runtimeFailed = true;
                        if (m_renderFailed)
                            std::fprintf(stderr, "[probe] eye render failed; exiting the session\n");
                        requestExit();
                        exitRequested = true;
                        exitDeadline = Clock::now() + std::chrono::seconds(3);
                    }
                    if (m_exitActionPressed && !exitRequested)
                    {
                        std::fprintf(stderr, "[probe] right controller exit button pressed\n");
                        requestExit();
                        exitRequested = true;
                        exitDeadline = Clock::now() + std::chrono::seconds(3);
                    }
                }
                else
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                if (exitRequested && Clock::now() >= exitDeadline)
                    break;
            }
            const auto endAt = Clock::now();
            std::fprintf(stderr, "[probe] summary frames=%llu missed_by_predicted_time=%llu elapsed_s=%.2f\n",
                         static_cast<unsigned long long>(m_frameCount), static_cast<unsigned long long>(m_missedFrames),
                         std::chrono::duration<double>(endAt - startedAt).count());
            const bool cleanShutdown = shutdown();
            const bool success = m_sessionStarted && m_sessionEnded && m_frameCount != 0 && !m_runtimeFailed && cleanShutdown;
            std::fprintf(stderr, "[probe] result=%s session_started=%d session_ended=%d runtime_failed=%d\n",
                         success ? "ok" : "failed", m_sessionStarted ? 1 : 0, m_sessionEnded ? 1 : 0,
                         m_runtimeFailed ? 1 : 0);
            return success ? 0 : 1;
        }

        static bool renderCallback(void *user, const ngb::vr::FrameContext &frame)
        {
            return static_cast<OpenXrVulkanProbe *>(user)->draw(frame);
        }

        bool shutdown()
        {
            if (m_shutdownComplete)
                return m_shutdownClean;
            bool clean = true;
            if (m_session && m_sessionRunning && m_xr.requestExitSession &&
                m_sessionState != XR_SESSION_STATE_STOPPING && m_sessionState != XR_SESSION_STATE_EXITING &&
                m_sessionState != XR_SESSION_STATE_LOSS_PENDING)
            {
                if (!checkXr(m_xr.requestExitSession(m_session), "xrRequestExitSession(shutdown)"))
                    clean = false;
                const auto deadline = Clock::now() + std::chrono::seconds(2);
                while (m_sessionRunning && Clock::now() < deadline && m_sessionState != XR_SESSION_STATE_EXITING &&
                       m_sessionState != XR_SESSION_STATE_LOSS_PENDING)
                {
                    pollEvents();
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
            }
            if (m_sessionRunning && m_sessionState != XR_SESSION_STATE_EXITING &&
                m_sessionState != XR_SESSION_STATE_LOSS_PENDING)
            {
                std::fprintf(stderr, "[probe] session did not stop before cleanup\n");
                clean = false;
            }
            if (m_sessionStarted && !m_sessionEnded)
            {
                std::fprintf(stderr, "[probe] session did not complete xrEndSession\n");
                clean = false;
            }
            if (m_device && m_vk.deviceWaitIdle)
                m_vk.deviceWaitIdle(m_device);
            for (Eye &eye : m_eyes)
            {
                for (VkFramebuffer framebuffer : eye.framebuffers)
                    if (framebuffer && m_vk.destroyFramebuffer)
                        m_vk.destroyFramebuffer(m_device, framebuffer, nullptr);
                for (VkImageView imageView : eye.imageViews)
                    if (imageView && m_vk.destroyImageView)
                        m_vk.destroyImageView(m_device, imageView, nullptr);
                eye.framebuffers.clear();
                eye.imageViews.clear();
                if (eye.swapchain && m_xr.destroySwapchain)
                    m_xr.destroySwapchain(eye.swapchain), eye.swapchain = XR_NULL_HANDLE;
            }
            if (m_renderPass && m_vk.destroyRenderPass)
                m_vk.destroyRenderPass(m_device, m_renderPass, nullptr), m_renderPass = VK_NULL_HANDLE;
            if (m_fence && m_vk.destroyFence)
                m_vk.destroyFence(m_device, m_fence, nullptr), m_fence = VK_NULL_HANDLE;
            if (m_commandPool && m_vk.destroyCommandPool)
                m_vk.destroyCommandPool(m_device, m_commandPool, nullptr), m_commandPool = VK_NULL_HANDLE;
            m_commandBuffer = VK_NULL_HANDLE;
            if (m_localSpace && m_xr.destroySpace)
                m_xr.destroySpace(m_localSpace), m_localSpace = XR_NULL_HANDLE;
            if (m_session && m_xr.destroySession)
                m_xr.destroySession(m_session), m_session = XR_NULL_HANDLE;
            if (m_actionSet && m_xr.destroyActionSet)
                m_xr.destroyActionSet(m_actionSet), m_actionSet = XR_NULL_HANDLE;
            if (m_device && m_vk.destroyDevice)
                m_vk.destroyDevice(m_device, nullptr), m_device = VK_NULL_HANDLE;
            if (m_vkInstance && m_vk.destroyInstance)
                m_vk.destroyInstance(m_vkInstance, nullptr), m_vkInstance = VK_NULL_HANDLE;
            if (m_instance && m_xr.destroyInstance)
                m_xr.destroyInstance(m_instance), m_instance = XR_NULL_HANDLE;
            if (m_vkLibrary)
                dlclose(m_vkLibrary), m_vkLibrary = nullptr;
            if (m_xrLibrary)
                dlclose(m_xrLibrary), m_xrLibrary = nullptr;
            m_shutdownClean = clean;
            m_shutdownComplete = true;
            if (m_sessionStarted && m_sessionEnded)
                std::fprintf(stderr, "[probe] session end=clean state=%s\n", sessionStateName(m_sessionState));
            return clean;
        }

    private:
        bool checkXr(XrResult result, const char *call)
        {
            if (XR_SUCCEEDED(result))
                return true;
            char text[XR_MAX_RESULT_STRING_SIZE]{};
            const bool hasText = m_xr.resultToString && m_instance &&
                                 XR_SUCCEEDED(m_xr.resultToString(m_instance, result, text));
            std::fprintf(stderr, "[probe] %s failed: %s (%d)\n", call, hasText ? text : "OpenXR error",
                         static_cast<int>(result));
            return false;
        }

        static bool checkVk(VkResult result, const char *call)
        {
            if (result == VK_SUCCESS)
                return true;
            std::fprintf(stderr, "[probe] %s failed: VkResult %d\n", call, static_cast<int>(result));
            return false;
        }
    };

    bool parseSeconds(int argc, char **argv, double &seconds)
    {
        seconds = 30.0;
        for (int i = 1; i < argc; ++i)
        {
            if (std::strcmp(argv[i], "--help") == 0 || std::strcmp(argv[i], "-h") == 0)
            {
                std::puts("Usage: NGBFrameVRProbe [--seconds N]\n"
                          "Runs a bounded OpenXR Vulkan session. Press right A to quit when the Frame profile is active.");
                return false;
            }
            if (std::strcmp(argv[i], "--seconds") != 0 || i + 1 >= argc)
            {
                std::fprintf(stderr, "Usage: NGBFrameVRProbe [--seconds N]\n");
                return false;
            }
            char *end = nullptr;
            const double parsed = std::strtod(argv[++i], &end);
            if (!end || *end != '\0' || !std::isfinite(parsed) || parsed < 1.0 || parsed > 3600.0)
            {
                std::fprintf(stderr, "--seconds must be from 1 to 3600\n");
                return false;
            }
            seconds = parsed;
        }
        return true;
    }
}

int main(int argc, char **argv)
{
    const char *logPath = std::getenv("NGB_VR_PROBE_LOG");
    if (logPath == nullptr || logPath[0] == '\0')
        logPath = "NGBFrameVRProbe.log";
    FILE *log = std::fopen(logPath, "w");
    if (log == nullptr)
    {
        std::fprintf(stderr, "[probe] can't open log %s: %s\n", logPath, std::strerror(errno));
        return 2;
    }
    if (dup2(fileno(log), STDERR_FILENO) < 0)
    {
        std::fprintf(stderr, "[probe] can't redirect log %s: %s\n", logPath, std::strerror(errno));
        std::fclose(log);
        return 2;
    }
    std::fclose(log);
    std::setvbuf(stderr, nullptr, _IOLBF, 0);

    double seconds = 30.0;
    if (!parseSeconds(argc, argv, seconds))
        return (argc > 1 && (std::strcmp(argv[1], "--help") == 0 || std::strcmp(argv[1], "-h") == 0)) ? 0 : 2;
    std::signal(SIGINT, handleStopSignal);
    std::signal(SIGTERM, handleStopSignal);
    OpenXrVulkanProbe probe;
    return probe.run(seconds);
}
