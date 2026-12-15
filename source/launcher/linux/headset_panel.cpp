// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
#include "headset_panel.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <sstream>
#include <stdexcept>
#include <utility>

#include <vulkan/vulkan.h>
#define XR_USE_GRAPHICS_API_VULKAN
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

namespace Launcher {
namespace {
using namespace std::chrono_literals;

constexpr float PanelWidth = 1.7f, PanelDistance = 1.5f; // metres
constexpr float TriggerPress = .6f, TriggerRelease = .4f, StickDeadZone = .25f;

// What went wrong, in words for the player. Ends the session.
struct Problem : std::runtime_error {
    using std::runtime_error::runtime_error;
};
void Need(XrResult result, const char* problem) {
    if (XR_FAILED(result)) throw Problem(problem);
}
void Need(VkResult result, const char* problem) {
    if (result != VK_SUCCESS) throw Problem(problem);
}

XrVector3f Add(XrVector3f a, XrVector3f b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
XrVector3f Sub(XrVector3f a, XrVector3f b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
XrVector3f Mul(XrVector3f a, float k) { return {a.x * k, a.y * k, a.z * k}; }
XrVector3f Cross(XrVector3f a, XrVector3f b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
XrVector3f Turn(const XrQuaternionf& q, XrVector3f v) {
    const XrVector3f axis{q.x, q.y, q.z};
    const XrVector3f t = Mul(Cross(axis, v), 2);
    return Add(Add(v, Mul(t, q.w)), Cross(axis, t));
}
XrQuaternionf Inverse(const XrQuaternionf& q) { return {-q.x, -q.y, -q.z, q.w}; }

struct Hit {
    bool over{};
    float u{}, v{};
};
// Where a controller's aim ray meets the panel. In the panel's own axes it is the plane z = 0.
Hit PointAt(const XrPosef& panel, XrExtent2Df size, const XrPosef& aim) {
    const XrQuaternionf to_panel = Inverse(panel.orientation);
    const XrVector3f from = Turn(to_panel, Sub(aim.position, panel.position));
    const XrVector3f along = Turn(to_panel, Turn(aim.orientation, {0, 0, -1}));
    if (from.z <= 0 || along.z > -1e-4f) return {}; // behind it, or pointing away
    const float reach = -from.z / along.z;
    Hit hit;
    hit.u = (from.x + along.x * reach) / size.width + .5f;
    hit.v = .5f - (from.y + along.y * reach) / size.height;
    hit.over = hit.u >= 0 && hit.u <= 1 && hit.v >= 0 && hit.v <= 1;
    return hit;
}

constexpr XrSpaceLocationFlags Located =
    XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
} // namespace

// Everything of one stay in the headset; made, used and destroyed on the panel's thread.
class HeadsetPanel::Session {
public:
    explicit Session(HeadsetPanel& owner) : panel(owner) {}
    ~Session();
    void Open();
    void Loop();

private:
    enum Hand { Left, Right };

    template <class T> T Function(const char* name) const {
        T function{};
        if (XR_FAILED(xrGetInstanceProcAddr(instance, name,
                                            reinterpret_cast<PFN_xrVoidFunction*>(&function))))
            throw Problem("This OpenXR runtime has no Vulkan support.");
        return function;
    }
    void FindHeadset();
    void OpenVulkan();
    void OpenActions(bool frame_controllers, bool pico_controllers);
    void Resize(int width, int height);
    void Upload();
    void Place(XrTime time);
    void ReadControllers(XrTime time);
    void Events();
    void Frame();

    HeadsetPanel& panel;
    XrInstance instance{};
    XrSystemId system{};
    XrSession session{};
    XrSessionState state{XR_SESSION_STATE_UNKNOWN};
    bool running{}, ended{};
    uint32_t largest{};
    XrEnvironmentBlendMode blend{XR_ENVIRONMENT_BLEND_MODE_OPAQUE};
    XrSpace room{}, head{};
    bool placed{};
    XrTime place_again{}, now{}; // 0: not asked for; the last frame's time
    XrPosef pose{{0, 0, 0, 1}, {0, 0, -PanelDistance}};
    XrExtent2Df size{PanelWidth, PanelWidth * .75f};

    XrActionSet actions{};
    std::array<XrAction, 2> aim{}, trigger{}, stick{}, recenter{};
    XrAction back{};
    std::array<XrSpace, 2> aim_space{};
    std::array<bool, 2> held{}, recenter_held{};
    bool back_held{};
    Hand pointing{Right};

    VkInstance vulkan{};
    VkPhysicalDevice card{};
    VkDevice device{};
    uint32_t family{};
    VkQueue queue{};
    VkCommandPool pool{};
    VkCommandBuffer commands{};
    VkFence done{};
    VkBuffer staging{};
    VkDeviceMemory staging_memory{};
    uint8_t* staging_pixels{};

    XrSwapchain swapchain{};
    std::vector<XrSwapchainImageVulkanKHR> images;
    VkFormat format{};
    int width{}, height{};
    uint64_t shown{}; // the picture's serial in the last released image; 0: none yet
    Picture taken;    // keeps its memory between pictures
};

HeadsetPanel::Session::~Session() {
    if (device) vkDeviceWaitIdle(device);
    if (swapchain) xrDestroySwapchain(swapchain);
    if (session) xrDestroySession(session); // with its spaces
    if (device) {
        if (staging) vkDestroyBuffer(device, staging, nullptr);
        if (staging_memory) vkFreeMemory(device, staging_memory, nullptr);
        if (done) vkDestroyFence(device, done, nullptr);
        if (pool) vkDestroyCommandPool(device, pool, nullptr);
        vkDestroyDevice(device, nullptr);
    }
    if (vulkan) vkDestroyInstance(vulkan, nullptr);
    if (instance) xrDestroyInstance(instance); // with its actions
}

void HeadsetPanel::Session::Open() {
    uint32_t count{};
    std::vector<XrExtensionProperties> offered;
    if (XR_SUCCEEDED(xrEnumerateInstanceExtensionProperties(nullptr, 0, &count, nullptr))) {
        offered.resize(count, {XR_TYPE_EXTENSION_PROPERTIES});
        if (XR_FAILED(xrEnumerateInstanceExtensionProperties(nullptr, count, &count, offered.data())))
            offered.clear();
    }
    const auto has = [&](const char* name) {
        return std::any_of(offered.begin(), offered.end(),
                           [&](const auto& e) { return std::strcmp(e.extensionName, name) == 0; });
    };
    if (offered.empty())
        throw Problem("No OpenXR runtime found. Start SteamVR, Monado or WiVRn.");
    if (!has(XR_KHR_VULKAN_ENABLE_EXTENSION_NAME))
        throw Problem("This OpenXR runtime has no Vulkan support.");
    std::vector<const char*> extensions{XR_KHR_VULKAN_ENABLE_EXTENSION_NAME};
    constexpr const char* frame = "XR_VALVE_frame_controller_interaction";
    if (has(frame)) extensions.push_back(frame);
    constexpr const char* pico = "XR_BD_controller_interaction";
    if (has(pico)) extensions.push_back(pico);
    if (has(XR_EXT_USER_PRESENCE_EXTENSION_NAME)) extensions.push_back(XR_EXT_USER_PRESENCE_EXTENSION_NAME);

    XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
    std::strcpy(create.applicationInfo.applicationName, "Bldbrne-VR launcher");
    create.applicationInfo.applicationVersion = 1;
    create.applicationInfo.apiVersion = XR_API_VERSION_1_0;
    create.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    create.enabledExtensionNames = extensions.data();
    Need(xrCreateInstance(&create, &instance),
         "The OpenXR runtime did not answer. Start your VR software.");
    FindHeadset();
    if (panel.stopping) return;

    XrSystemProperties properties{XR_TYPE_SYSTEM_PROPERTIES};
    Need(xrGetSystemProperties(instance, system, &properties), "The headset could not be read.");
    largest = std::min(properties.graphicsProperties.maxSwapchainImageWidth,
                       properties.graphicsProperties.maxSwapchainImageHeight);
    XrEnvironmentBlendMode modes[8]{};
    if (XR_SUCCEEDED(xrEnumerateEnvironmentBlendModes(instance, system,
            XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 8, &count, modes)) && count)
        blend = modes[0]; // the runtime's preferred one

    OpenVulkan();
    XrGraphicsBindingVulkanKHR binding{XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR};
    binding.instance = vulkan;
    binding.physicalDevice = card;
    binding.device = device;
    binding.queueFamilyIndex = family;
    XrSessionCreateInfo session_info{XR_TYPE_SESSION_CREATE_INFO, &binding};
    session_info.systemId = system;
    Need(xrCreateSession(instance, &session_info, &session),
         "The headset is busy. Close other VR programs.");

    XrReferenceSpaceCreateInfo space{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    space.poseInReferenceSpace.orientation.w = 1;
    space.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    Need(xrCreateReferenceSpace(session, &space, &room), "Head tracking is unavailable.");
    space.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    Need(xrCreateReferenceSpace(session, &space, &head), "Head tracking is unavailable.");

    uint32_t formats_count{};
    xrEnumerateSwapchainFormats(session, 0, &formats_count, nullptr);
    std::vector<int64_t> formats(formats_count);
    xrEnumerateSwapchainFormats(session, formats_count, &formats_count, formats.data());
    for (const VkFormat wanted : {VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_B8G8R8A8_SRGB}) {
        if (std::find(formats.begin(), formats.end(), wanted) != formats.end()) {
            format = wanted;
            break;
        }
    }
    if (format == VK_FORMAT_UNDEFINED) throw Problem("This headset offers no usable picture format.");
    OpenActions(has(frame), has(pico));
}

// A headset that sleeps, or VR software still starting, answers later. A minute, no longer.
void HeadsetPanel::Session::FindHeadset() {
    XrSystemGetInfo get{XR_TYPE_SYSTEM_GET_INFO};
    get.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    const auto give_up = std::chrono::steady_clock::now() + 60s;
    while (!panel.stopping) {
        const XrResult result = xrGetSystem(instance, &get, &system);
        if (XR_SUCCEEDED(result)) return;
        if (result != XR_ERROR_FORM_FACTOR_UNAVAILABLE || std::chrono::steady_clock::now() > give_up)
            throw Problem("No headset found. Connect and wake it.");
        panel.SetStatus("Waiting for the headset...");
        for (int i = 0; i < 20 && !panel.stopping; ++i) std::this_thread::sleep_for(50ms);
    }
}

void HeadsetPanel::Session::OpenVulkan() {
    XrGraphicsRequirementsVulkanKHR limits{XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN_KHR};
    Need(Function<PFN_xrGetVulkanGraphicsRequirementsKHR>("xrGetVulkanGraphicsRequirementsKHR")(
             instance, system, &limits),
         "The headset's Vulkan needs could not be read.");
    // The runtime names the Vulkan extensions it needs, separated by spaces.
    struct Names {
        std::vector<std::string> text;
        std::vector<const char*> pointers;
    };
    const auto needed = [&](const char* function) {
        const auto query = Function<PFN_xrGetVulkanInstanceExtensionsKHR>(function);
        uint32_t length{};
        Need(query(instance, system, 0, &length, nullptr), "The headset's Vulkan needs could not be read.");
        std::string list(length, '\0');
        if (length)
            Need(query(instance, system, length, &length, list.data()),
                 "The headset's Vulkan needs could not be read.");
        Names names;
        std::istringstream words(std::string(list.c_str()));
        for (std::string word; words >> word;) names.text.push_back(word);
        for (const auto& name : names.text) names.pointers.push_back(name.c_str());
        return names;
    };
    const Names for_instance = needed("xrGetVulkanInstanceExtensionsKHR");
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "Bldbrne-VR launcher";
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo instance_info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    instance_info.pApplicationInfo = &app;
    instance_info.enabledExtensionCount = static_cast<uint32_t>(for_instance.pointers.size());
    instance_info.ppEnabledExtensionNames = for_instance.pointers.data();
    Need(vkCreateInstance(&instance_info, nullptr, &vulkan), "Vulkan could not start.");
    Need(Function<PFN_xrGetVulkanGraphicsDeviceKHR>("xrGetVulkanGraphicsDeviceKHR")(
             instance, system, vulkan, &card),
         "The headset's graphics card was not found.");

    uint32_t count{};
    vkGetPhysicalDeviceQueueFamilyProperties(card, &count, nullptr);
    std::vector<VkQueueFamilyProperties> families(count);
    vkGetPhysicalDeviceQueueFamilyProperties(card, &count, families.data());
    const auto graphics = std::find_if(families.begin(), families.end(), [](const auto& f) {
        return (f.queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0;
    });
    if (graphics == families.end()) throw Problem("The headset's graphics card cannot draw.");
    family = static_cast<uint32_t>(graphics - families.begin());
    const float priority = 1;
    VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue_info.queueFamilyIndex = family;
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    const Names for_device = needed("xrGetVulkanDeviceExtensionsKHR");
    VkDeviceCreateInfo device_info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    device_info.queueCreateInfoCount = 1;
    device_info.pQueueCreateInfos = &queue_info;
    device_info.enabledExtensionCount = static_cast<uint32_t>(for_device.pointers.size());
    device_info.ppEnabledExtensionNames = for_device.pointers.data();
    Need(vkCreateDevice(card, &device_info, nullptr, &device), "Vulkan could not start.");
    vkGetDeviceQueue(device, family, 0, &queue);

    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool_info.queueFamilyIndex = family;
    Need(vkCreateCommandPool(device, &pool_info, nullptr, &pool), "Vulkan could not start.");
    VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate.commandPool = pool;
    allocate.commandBufferCount = 1;
    Need(vkAllocateCommandBuffers(device, &allocate, &commands), "Vulkan could not start.");
    VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    Need(vkCreateFence(device, &fence, nullptr, &done), "Vulkan could not start.");
}

void HeadsetPanel::Session::OpenActions(bool frame_controllers, bool pico_controllers) {
    constexpr const char* failed = "The controllers could not be set up.";
    XrActionSetCreateInfo set{XR_TYPE_ACTION_SET_CREATE_INFO};
    std::strcpy(set.actionSetName, "launcher");
    std::strcpy(set.localizedActionSetName, "Launcher");
    Need(xrCreateActionSet(instance, &set, &actions), failed);
    const auto make = [&](XrAction& action, const char* name, const char* label, XrActionType type) {
        XrActionCreateInfo info{XR_TYPE_ACTION_CREATE_INFO};
        info.actionType = type;
        std::strcpy(info.actionName, name);
        std::strcpy(info.localizedActionName, label);
        Need(xrCreateAction(actions, &info, &action), failed);
    };
    make(aim[Left], "aim_left", "Point, left", XR_ACTION_TYPE_POSE_INPUT);
    make(aim[Right], "aim_right", "Point, right", XR_ACTION_TYPE_POSE_INPUT);
    make(trigger[Left], "trigger_left", "Click, left", XR_ACTION_TYPE_FLOAT_INPUT);
    make(trigger[Right], "trigger_right", "Click, right", XR_ACTION_TYPE_FLOAT_INPUT);
    make(stick[Left], "move", "Scroll, left", XR_ACTION_TYPE_VECTOR2F_INPUT);
    make(stick[Right], "turn", "Scroll, right", XR_ACTION_TYPE_VECTOR2F_INPUT);
    make(recenter[Left], "stick_left", "Bring the panel here, left", XR_ACTION_TYPE_BOOLEAN_INPUT);
    make(recenter[Right], "stick_right", "Bring the panel here, right", XR_ACTION_TYPE_BOOLEAN_INPUT);
    make(back, "button_b", "Back", XR_ACTION_TYPE_BOOLEAN_INPUT);

    // The same parts on both hands of every controller, under that controller's names for them.
    struct Controller {
        const char* profile;
        const char *click, *scroll, *recenter; // null: it has none
        std::vector<std::string> back;
    };
    const std::string left = "/user/hand/left/input/", right = "/user/hand/right/input/";
    const char *trigger_value = "trigger/value", *thumb = "thumbstick", *thumb_click = "thumbstick/click";
    std::vector<Controller> controllers{
        {"/interaction_profiles/khr/simple_controller", "select/click", nullptr, nullptr,
         {left + "menu/click", right + "menu/click"}},
        {"/interaction_profiles/oculus/touch_controller", trigger_value, thumb, thumb_click,
         {right + "b/click", left + "y/click"}},
        {"/interaction_profiles/valve/index_controller", trigger_value, thumb, thumb_click,
         {left + "b/click", right + "b/click"}},
        {"/interaction_profiles/htc/vive_controller", trigger_value, "trackpad", "trackpad/click",
         {left + "menu/click", right + "menu/click"}},
        {"/interaction_profiles/microsoft/motion_controller", trigger_value, thumb, thumb_click,
         {left + "menu/click", right + "menu/click"}},
    };
    if (pico_controllers)
        controllers.push_back({"/interaction_profiles/bytedance/pico4_controller", trigger_value,
                               thumb, thumb_click, {right + "b/click", left + "y/click"}});
    if (frame_controllers)
        controllers.push_back({"/interaction_profiles/valve/frame_controller_valve", trigger_value,
                               thumb, thumb_click, {right + "b/click"}});
    const auto path = [&](const std::string& text) {
        XrPath result{};
        xrStringToPath(instance, text.c_str(), &result);
        return result;
    };
    for (const auto& c : controllers) {
        std::vector<XrActionSuggestedBinding> bindings;
        for (const Hand hand : {Left, Right}) {
            const std::string& side = hand == Left ? left : right;
            bindings.push_back({aim[hand], path(side + "aim/pose")});
            bindings.push_back({trigger[hand], path(side + c.click)});
            if (c.scroll) bindings.push_back({stick[hand], path(side + c.scroll)});
            if (c.recenter) bindings.push_back({recenter[hand], path(side + c.recenter)});
        }
        for (const auto& button : c.back) bindings.push_back({back, path(button)});
        XrInteractionProfileSuggestedBinding suggest{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
        suggest.interactionProfile = path(c.profile);
        suggest.countSuggestedBindings = static_cast<uint32_t>(bindings.size());
        suggest.suggestedBindings = bindings.data();
        xrSuggestInteractionProfileBindings(instance, &suggest); // one it does not know stays out
    }
    for (const Hand hand : {Left, Right}) {
        XrActionSpaceCreateInfo space{XR_TYPE_ACTION_SPACE_CREATE_INFO};
        space.action = aim[hand];
        space.poseInActionSpace.orientation.w = 1;
        Need(xrCreateActionSpace(session, &space, &aim_space[hand]), failed);
    }
    XrSessionActionSetsAttachInfo attach{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
    attach.countActionSets = 1;
    attach.actionSets = &actions;
    Need(xrAttachSessionActionSets(session, &attach), failed);
}

void HeadsetPanel::Session::Resize(int new_width, int new_height) {
    if (static_cast<uint32_t>(std::max(new_width, new_height)) > largest)
        throw Problem("The launcher's window is too large for the headset. Make it smaller.");
    vkQueueWaitIdle(queue);
    shown = 0;
    if (swapchain) xrDestroySwapchain(swapchain);
    swapchain = {};
    if (staging) vkDestroyBuffer(device, staging, nullptr);
    if (staging_memory) vkFreeMemory(device, staging_memory, nullptr);
    staging = {};
    staging_memory = {};
    width = new_width;
    height = new_height;
    size = {PanelWidth, PanelWidth * static_cast<float>(height) / static_cast<float>(width)};

    XrSwapchainCreateInfo info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    info.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT |
                      XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
    info.format = format;
    info.sampleCount = info.faceCount = info.arraySize = info.mipCount = 1;
    info.width = static_cast<uint32_t>(width);
    info.height = static_cast<uint32_t>(height);
    Need(xrCreateSwapchain(session, &info, &swapchain), "The headset took no picture.");
    uint32_t count{};
    xrEnumerateSwapchainImages(swapchain, 0, &count, nullptr);
    images.assign(count, {XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR});
    Need(xrEnumerateSwapchainImages(swapchain, count, &count,
                                    reinterpret_cast<XrSwapchainImageBaseHeader*>(images.data())),
         "The headset took no picture.");

    constexpr const char* memory_problem = "Not enough memory for the headset's picture.";
    VkBufferCreateInfo buffer{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    buffer.size = static_cast<VkDeviceSize>(width) * height * 4;
    buffer.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    Need(vkCreateBuffer(device, &buffer, nullptr, &staging), memory_problem);
    VkMemoryRequirements need{};
    vkGetBufferMemoryRequirements(device, staging, &need);
    VkPhysicalDeviceMemoryProperties memory{};
    vkGetPhysicalDeviceMemoryProperties(card, &memory);
    constexpr VkMemoryPropertyFlags host =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    uint32_t type = 0;
    while (type < memory.memoryTypeCount && !((need.memoryTypeBits >> type & 1) &&
                                              (memory.memoryTypes[type].propertyFlags & host) == host))
        ++type;
    if (type == memory.memoryTypeCount) throw Problem(memory_problem);
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.allocationSize = need.size;
    allocate.memoryTypeIndex = type;
    Need(vkAllocateMemory(device, &allocate, nullptr, &staging_memory), memory_problem);
    Need(vkBindBufferMemory(device, staging, staging_memory, 0), memory_problem);
    void* mapped{};
    Need(vkMapMemory(device, staging_memory, 0, VK_WHOLE_SIZE, 0, &mapped), memory_problem);
    staging_pixels = static_cast<uint8_t*>(mapped);
}

// The launcher's newest picture into the next image, when there is a new one.
void HeadsetPanel::Session::Upload() {
    {
        std::lock_guard lock(panel.mutex);
        if (panel.picture.serial == shown || panel.picture.pixels.empty()) return;
        taken = panel.picture;
    }
    if (taken.width != width || taken.height != height) Resize(taken.width, taken.height);
    const uint8_t* from = taken.pixels.data();
    const size_t bytes = taken.pixels.size();
    const int red = format == VK_FORMAT_B8G8R8A8_SRGB ? 2 : 0;
    for (size_t i = 0; i < bytes; i += 4) {
        staging_pixels[i] = from[i + red];
        staging_pixels[i + 1] = from[i + 1];
        staging_pixels[i + 2] = from[i + 2 - red];
        staging_pixels[i + 3] = 255;
    }

    constexpr const char* lost = "The headset stopped taking pictures.";
    uint32_t index{};
    Need(xrAcquireSwapchainImage(swapchain, nullptr, &index), lost);
    XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
    wait.timeout = 1'000'000'000;
    if (xrWaitSwapchainImage(swapchain, &wait) != XR_SUCCESS) throw Problem(lost);

    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    Need(vkBeginCommandBuffer(commands, &begin), lost);
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.image = images[index].image;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    // The whole image is written: what it held does not matter.
    barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {static_cast<uint32_t>(width), static_cast<uint32_t>(height), 1};
    vkCmdCopyBufferToImage(commands, staging, barrier.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    // XR_KHR_vulkan_enable takes colour images back in this layout.
    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT;
    vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, nullptr, 0, nullptr, 1,
                         &barrier);
    Need(vkEndCommandBuffer(commands), lost);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &commands;
    Need(vkResetFences(device, 1, &done), lost);
    Need(vkQueueSubmit(queue, 1, &submit, done), lost);
    Need(vkWaitForFences(device, 1, &done, VK_TRUE, 1'000'000'000), lost); // the staging is free again
    Need(xrReleaseSwapchainImage(swapchain, nullptr), lost);
    shown = taken.serial;
}

// In front of the player at eye height, upright, turned to face them.
void HeadsetPanel::Session::Place(XrTime time) {
    XrSpaceLocation at{XR_TYPE_SPACE_LOCATION};
    if (XR_FAILED(xrLocateSpace(head, room, time, &at)) || (at.locationFlags & Located) != Located)
        return;
    const XrVector3f ahead = Turn(at.pose.orientation, {0, 0, -1});
    const float turned = std::atan2(-ahead.x, -ahead.z);
    pose.orientation = {0, std::sin(turned / 2), 0, std::cos(turned / 2)};
    pose.position = Add(at.pose.position, Turn(pose.orientation, {0, 0, -PanelDistance}));
    placed = true;
}

void HeadsetPanel::Session::ReadControllers(XrTime time) {
    const XrActiveActionSet active{actions, XR_NULL_PATH};
    XrActionsSyncInfo sync{XR_TYPE_ACTIONS_SYNC_INFO};
    sync.countActiveActionSets = 1;
    sync.activeActionSets = &active;
    PanelInput read_now;
    if (xrSyncActions(session, &sync) != XR_SUCCESS) { // not in focus: a dashboard is open
        held = {};
        std::lock_guard lock(panel.mutex);
        panel.input.over = panel.input.down = false;
        return;
    }
    // Once per press, whatever the runtime says about changes.
    const auto pressed = [&](XrAction action, bool& was) {
        XrActionStateGetInfo get{XR_TYPE_ACTION_STATE_GET_INFO, nullptr, action, XR_NULL_PATH};
        XrActionStateBoolean value{XR_TYPE_ACTION_STATE_BOOLEAN};
        const bool is = XR_SUCCEEDED(xrGetActionStateBoolean(session, &get, &value)) &&
                        value.isActive && value.currentState;
        const bool before = std::exchange(was, is);
        return is && !before;
    };
    std::array<Hit, 2> hits;
    for (const Hand hand : {Left, Right}) {
        XrActionStateGetInfo get{XR_TYPE_ACTION_STATE_GET_INFO, nullptr, trigger[hand], XR_NULL_PATH};
        XrActionStateFloat pull{XR_TYPE_ACTION_STATE_FLOAT};
        const bool was = held[hand];
        const bool read = XR_SUCCEEDED(xrGetActionStateFloat(session, &get, &pull)) && pull.isActive;
        held[hand] = read && pull.currentState > (was ? TriggerRelease : TriggerPress);
        if (held[hand] && !was && !held[hand == Left ? Right : Left]) pointing = hand;
        XrSpaceLocation at{XR_TYPE_SPACE_LOCATION};
        if (XR_SUCCEEDED(xrLocateSpace(aim_space[hand], room, time, &at)) &&
            (at.locationFlags & Located) == Located)
            hits[hand] = PointAt(pose, size, at.pose);
        if (pressed(recenter[hand], recenter_held[hand])) placed = false;
    }
    // The other hand takes over when it alone points at the panel.
    const Hand other = pointing == Left ? Right : Left;
    if (!held[pointing] && !hits[pointing].over && hits[other].over) pointing = other;
    read_now.over = hits[pointing].over;
    read_now.u = hits[pointing].u;
    read_now.v = hits[pointing].v;
    read_now.down = held[pointing];
    XrActionStateGetInfo get{XR_TYPE_ACTION_STATE_GET_INFO, nullptr, stick[pointing], XR_NULL_PATH};
    XrActionStateVector2f tilt{XR_TYPE_ACTION_STATE_VECTOR2F};
    if (XR_SUCCEEDED(xrGetActionStateVector2f(session, &get, &tilt)) && tilt.isActive &&
        std::abs(tilt.currentState.y) > StickDeadZone)
        read_now.scroll = tilt.currentState.y * .2f;
    read_now.back = pressed(back, back_held);
    std::lock_guard lock(panel.mutex);
    read_now.scroll += panel.input.scroll;
    read_now.back |= panel.input.back;
    panel.input = read_now;
}

void HeadsetPanel::Session::Events() {
    for (;;) {
        XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
        const XrResult result = xrPollEvent(instance, &event);
        Need(result, "The VR software closed.");
        if (result == XR_EVENT_UNAVAILABLE) return;
        if (event.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING)
            throw Problem("The VR software closed.");
        // The old space holds until changeTime.
        if (event.type == XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING)
            place_again = std::max<XrTime>(
                reinterpret_cast<const XrEventDataReferenceSpaceChangePending&>(event).changeTime, 1);
        // Put on, or shown for the first time: the panel may stand where the headset was lying.
        // A second, for it to be on the head. (A dashboard opened over it does not come here.)
        constexpr XrDuration settle = 1'000'000'000;
        if (event.type == XR_TYPE_EVENT_DATA_USER_PRESENCE_CHANGED_EXT &&
            reinterpret_cast<const XrEventDataUserPresenceChangedEXT&>(event).isUserPresent)
            place_again = now + settle;
        if (event.type != XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) continue;
        const XrSessionState before = state;
        state = reinterpret_cast<const XrEventDataSessionStateChanged&>(event).state;
        if (state == XR_SESSION_STATE_VISIBLE && before == XR_SESSION_STATE_SYNCHRONIZED)
            place_again = now + settle;
        if (state == XR_SESSION_STATE_READY) {
            XrSessionBeginInfo begin{XR_TYPE_SESSION_BEGIN_INFO};
            begin.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
            Need(xrBeginSession(session, &begin), "The headset did not start.");
            running = true;
        } else if (state == XR_SESSION_STATE_STOPPING) {
            xrEndSession(session);
            running = false;
            panel.showing = false;
        } else if (state == XR_SESSION_STATE_EXITING || state == XR_SESSION_STATE_LOSS_PENDING) {
            ended = true;
        }
    }
}

void HeadsetPanel::Session::Frame() {
    constexpr const char* lost = "The headset stopped taking pictures.";
    XrFrameState frame{XR_TYPE_FRAME_STATE};
    Need(xrWaitFrame(session, nullptr, &frame), lost);
    Need(xrBeginFrame(session, nullptr), lost);
    now = frame.predictedDisplayTime;
    if (place_again != 0 && now >= place_again) {
        place_again = 0;
        placed = false;
    }
    if (!placed) Place(now);
    ReadControllers(frame.predictedDisplayTime);
    if (frame.shouldRender) Upload();

    XrCompositionLayerQuad quad{XR_TYPE_COMPOSITION_LAYER_QUAD};
    quad.space = room;
    quad.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
    quad.subImage.swapchain = swapchain;
    quad.subImage.imageRect.extent = {width, height};
    quad.pose = pose;
    quad.size = size;
    const auto* layer = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&quad);
    const bool visible = frame.shouldRender && placed && shown != 0;
    XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO};
    end.displayTime = frame.predictedDisplayTime;
    end.environmentBlendMode = blend;
    end.layerCount = visible ? 1 : 0;
    end.layers = &layer;
    Need(xrEndFrame(session, &end), lost);
    if (visible && !panel.showing.exchange(true)) panel.SetStatus("Shown in the headset.");
}

void HeadsetPanel::Session::Loop() {
    auto leave_by = std::chrono::steady_clock::time_point::max();
    while (!ended) {
        Events();
        if (panel.stopping && leave_by == std::chrono::steady_clock::time_point::max()) {
            if (!running) return;
            xrRequestExitSession(session); // the runtime then winds the session down
            leave_by = std::chrono::steady_clock::now() + 2s;
        }
        if (std::chrono::steady_clock::now() > leave_by) return;
        if (running)
            Frame();
        else
            std::this_thread::sleep_for(10ms);
    }
    if (!panel.stopping) throw Problem("The VR software closed the launcher's panel.");
}

HeadsetPanel::~HeadsetPanel() {
    RequestStop();
    if (worker.joinable()) worker.join();
}

bool HeadsetPanel::Start() {
    if (!Idle()) return false;
    if (worker.joinable()) worker.join(); // it has ended
    stopping = false;
    idle = false;
    {
        std::lock_guard lock(mutex);
        input = {};
        status = "Starting in the headset...";
    }
    worker = std::thread([this] { Run(); });
    return true;
}

void HeadsetPanel::RequestStop() { stopping = true; }

void HeadsetPanel::Run() {
    std::string ending;
    try {
        Session session(*this);
        session.Open();
        if (!stopping) {
            SetStatus("Waiting for the headset...");
            session.Loop();
        }
    } catch (const std::exception& problem) {
        ending = problem.what();
    }
    showing = false;
    {
        std::lock_guard lock(mutex);
        input = {};
        status = std::move(ending);
    }
    idle.store(true, std::memory_order_release);
}

void HeadsetPanel::Show(const uint8_t* rgba, int width, int height) {
    if (Idle() || width <= 0 || height <= 0) return;
    const size_t bytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
    std::lock_guard lock(mutex);
    if (picture.width == width && picture.height == height &&
        std::memcmp(picture.pixels.data(), rgba, bytes) == 0)
        return;
    picture.pixels.assign(rgba, rgba + bytes);
    picture.width = width;
    picture.height = height;
    ++picture.serial;
}

PanelInput HeadsetPanel::Take() {
    std::lock_guard lock(mutex);
    const PanelInput result = input;
    input.scroll = 0;
    input.back = false;
    return result;
}

std::string HeadsetPanel::Status() const {
    std::lock_guard lock(mutex);
    return status;
}

void HeadsetPanel::SetStatus(std::string text) {
    std::lock_guard lock(mutex);
    status = std::move(text);
}

} // namespace Launcher
