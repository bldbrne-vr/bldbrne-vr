// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
// Both eyes in one draw with the driver's Vulkan multiview, as native stereo does it (view mask 3,
// dynamic rendering, a colour and a depth image of two layers): through the vertex, geometry and
// tessellation stages. Neither a headset nor the game is needed.
#include <array>
#include <cstring>
#include <span>
#include <string>
#include <vector>
#include <vulkan/vulkan.h>
#include "check.h"
#include "eye_frag.h"
#include "pass_geom.h"
#include "scene_vert.h"
#include "split_tesc.h"
#include "split_tese.h"
namespace {
constexpr uint32_t Size = 256;
int g_messages = 0;
VKAPI_ATTR VkBool32 VKAPI_CALL OnMessage(VkDebugUtilsMessageSeverityFlagBitsEXT,
                                         VkDebugUtilsMessageTypeFlagsEXT,
                                         const VkDebugUtilsMessengerCallbackDataEXT* data, void*) {
    std::printf("validation: %s\n", data->pMessage);
    ++g_messages;
    return VK_FALSE;
}
#define VK(call)                                                                                   \
    if (const VkResult r = (call); r != VK_SUCCESS) {                                              \
        std::printf("FAILED %s: VkResult %d\n", #call, static_cast<int>(r));                       \
        return 1;                                                                                  \
    }
uint32_t MemoryType(VkPhysicalDevice gpu, uint32_t bits, VkMemoryPropertyFlags want) {
    VkPhysicalDeviceMemoryProperties p;
    vkGetPhysicalDeviceMemoryProperties(gpu, &p);
    for (uint32_t i = 0; i < p.memoryTypeCount; ++i)
        if ((bits >> i & 1) && (p.memoryTypes[i].propertyFlags & want) == want) return i;
    return 0;
}
VkShaderModule Module(VkDevice device, std::span<const uint32_t> code) {
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    info.codeSize = code.size_bytes();
    info.pCode = code.data();
    VkShaderModule module{};
    vkCreateShaderModule(device, &info, nullptr, &module);
    return module;
}
} // namespace
int main() {
    uint32_t count = 0;
    vkEnumerateInstanceLayerProperties(&count, nullptr);
    std::vector<VkLayerProperties> layers(count);
    vkEnumerateInstanceLayerProperties(&count, layers.data());
    const char* validation = "VK_LAYER_KHRONOS_validation";
    bool validate = false;
    for (const auto& l : layers) validate |= std::strcmp(l.layerName, validation) == 0;
    std::printf("validation: %s\n", validate ? "on" : "not installed");
    const char* debug = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
    VkDebugUtilsMessengerCreateInfoEXT messenger{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
    messenger.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                                VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    messenger.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
    messenger.pfnUserCallback = OnMessage;
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo create{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    create.pApplicationInfo = &app;
    if (validate) {
        create.pNext = &messenger;
        create.enabledLayerCount = create.enabledExtensionCount = 1;
        create.ppEnabledLayerNames = &validation;
        create.ppEnabledExtensionNames = &debug;
    }
    VkInstance instance{};
    VK(vkCreateInstance(&create, nullptr, &instance));
    if (validate) {
        VkDebugUtilsMessengerEXT handle{};
        reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT"))(instance, &messenger,
                                                                               nullptr, &handle);
    }
    vkEnumeratePhysicalDevices(instance, &count, nullptr);
    std::vector<VkPhysicalDevice> gpus(count);
    vkEnumeratePhysicalDevices(instance, &count, gpus.data());
    VkPhysicalDevice gpu{};
    VkPhysicalDeviceProperties properties{};
    for (const auto candidate : gpus) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(candidate, &p);
        if (!gpu || (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU &&
                     properties.deviceType != VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU)) {
            gpu = candidate;
            properties = p;
        }
    }
    if (!gpu) {
        std::puts("FAILED: no Vulkan graphics card");
        return 1;
    }
    VkPhysicalDeviceDriverProperties driver{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
    VkPhysicalDeviceProperties2 properties2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &driver};
    vkGetPhysicalDeviceProperties2(gpu, &properties2);
    std::printf("%s, %s %s\n", properties.deviceName, driver.driverName, driver.driverInfo);

    VkPhysicalDeviceVulkan11Features have{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &have};
    vkGetPhysicalDeviceFeatures2(gpu, &features);
    std::printf("multiview=%u geometry=%u tessellation=%u\n", have.multiview,
                have.multiviewGeometryShader, have.multiviewTessellationShader);
    if (!have.multiview) {
        std::puts("FAILED: this driver has no multiview");
        return 1;
    }
    VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    f13.dynamicRendering = f13.synchronization2 = VK_TRUE;
    VkPhysicalDeviceVulkan11Features f11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &f13};
    f11.multiview = VK_TRUE;
    f11.multiviewGeometryShader = have.multiviewGeometryShader;
    f11.multiviewTessellationShader = have.multiviewTessellationShader;
    VkPhysicalDeviceFeatures2 enable{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f11};
    enable.features.geometryShader = features.features.geometryShader;
    enable.features.tessellationShader = features.features.tessellationShader;
    vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, nullptr);
    std::vector<VkQueueFamilyProperties> families(count);
    vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, families.data());
    uint32_t family = 0;
    while (!(families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) ++family;
    const float priority = 1;
    VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue_info.queueFamilyIndex = family;
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    VkDeviceCreateInfo device_info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &enable};
    device_info.queueCreateInfoCount = 1;
    device_info.pQueueCreateInfos = &queue_info;
    VkDevice device{};
    VK(vkCreateDevice(gpu, &device_info, nullptr, &device));
    VkQueue queue{};
    vkGetDeviceQueue(device, family, 0, &queue);

    const std::array formats{VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_D32_SFLOAT};
    const std::array<VkImageAspectFlags, 2> aspects{VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_ASPECT_DEPTH_BIT};
    std::array<VkImage, 2> images{};
    std::array<VkImageView, 2> views{};
    for (int i = 0; i < 2; ++i) {
        VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        info.imageType = VK_IMAGE_TYPE_2D;
        info.format = formats[i];
        info.extent = {Size, Size, 1};
        info.mipLevels = 1;
        info.arrayLayers = 2;
        info.samples = VK_SAMPLE_COUNT_1_BIT;
        info.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                     (i ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
        VK(vkCreateImage(device, &info, nullptr, &images[i]));
        VkMemoryRequirements need;
        vkGetImageMemoryRequirements(device, images[i], &need);
        VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocate.allocationSize = need.size;
        allocate.memoryTypeIndex = MemoryType(gpu, need.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        VkDeviceMemory memory{};
        VK(vkAllocateMemory(device, &allocate, nullptr, &memory));
        VK(vkBindImageMemory(device, images[i], memory, 0));
        VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view.image = images[i];
        view.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        view.format = formats[i];
        view.subresourceRange = {aspects[i], 0, 1, 0, 2};
        VK(vkCreateImageView(device, &view, nullptr, &views[i]));
    }
    constexpr VkDeviceSize Layer = Size * Size * 4;
    VkBufferCreateInfo buffer_info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    buffer_info.size = 4 * Layer;
    buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkBuffer buffer{};
    VK(vkCreateBuffer(device, &buffer_info, nullptr, &buffer));
    VkMemoryRequirements need;
    vkGetBufferMemoryRequirements(device, buffer, &need);
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.allocationSize = need.size;
    allocate.memoryTypeIndex = MemoryType(gpu, need.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                                        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkDeviceMemory memory{};
    VK(vkAllocateMemory(device, &allocate, nullptr, &memory));
    VK(vkBindBufferMemory(device, buffer, memory, 0));
    void* mapped{};
    VK(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &mapped));

    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool_info.queueFamilyIndex = family;
    VkCommandPool pool{};
    VK(vkCreateCommandPool(device, &pool_info, nullptr, &pool));
    const VkPushConstantRange range{VK_SHADER_STAGE_VERTEX_BIT, 0, 4};
    VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout_info.pushConstantRangeCount = 1;
    layout_info.pPushConstantRanges = &range;
    VkPipelineLayout layout{};
    VK(vkCreatePipelineLayout(device, &layout_info, nullptr, &layout));
    const VkShaderModule vertex = Module(device, scene_vert), geometry = Module(device, pass_geom),
                         control = Module(device, split_tesc), evaluation = Module(device, split_tese),
                         fragment = Module(device, eye_frag);

    const auto run = [&](const char* name, std::vector<std::pair<VkShaderStageFlagBits, VkShaderModule>> extra) {
        const int failed_before = g_failed;
        std::vector<VkPipelineShaderStageCreateInfo> stages;
        extra.insert(extra.begin(), {VK_SHADER_STAGE_VERTEX_BIT, vertex});
        extra.push_back({VK_SHADER_STAGE_FRAGMENT_BIT, fragment});
        for (const auto& [stage, module] : extra) {
            VkPipelineShaderStageCreateInfo s{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
            s.stage = stage;
            s.module = module;
            s.pName = "main";
            stages.push_back(s);
        }
        const bool patches = extra.size() == 4;
        VkPipelineVertexInputStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        assembly.topology = patches ? VK_PRIMITIVE_TOPOLOGY_PATCH_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineTessellationStateCreateInfo tessellation{VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO};
        tessellation.patchControlPoints = 3;
        const VkViewport viewport{0, 0, Size, Size, 0, 1};
        const VkRect2D scissor{{0, 0}, {Size, Size}};
        VkPipelineViewportStateCreateInfo viewports{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        viewports.viewportCount = viewports.scissorCount = 1;
        viewports.pViewports = &viewport;
        viewports.pScissors = &scissor;
        VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        raster.lineWidth = 1;
        VkPipelineMultisampleStateCreateInfo samples{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        samples.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        depth.depthTestEnable = depth.depthWriteEnable = VK_TRUE;
        depth.depthCompareOp = VK_COMPARE_OP_LESS;
        VkPipelineColorBlendAttachmentState write{};
        write.colorWriteMask = 0xf;
        VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        blend.attachmentCount = 1;
        blend.pAttachments = &write;
        VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
        rendering.viewMask = 3;
        rendering.colorAttachmentCount = 1;
        rendering.pColorAttachmentFormats = &formats[0];
        rendering.depthAttachmentFormat = formats[1];
        VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &rendering};
        info.stageCount = static_cast<uint32_t>(stages.size());
        info.pStages = stages.data();
        info.pVertexInputState = &input;
        info.pInputAssemblyState = &assembly;
        info.pTessellationState = patches ? &tessellation : nullptr;
        info.pViewportState = &viewports;
        info.pRasterizationState = &raster;
        info.pMultisampleState = &samples;
        info.pDepthStencilState = &depth;
        info.pColorBlendState = &blend;
        info.layout = layout;
        VkPipeline pipeline{};
        VK(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline));

        VkCommandBufferAllocateInfo commands{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        commands.commandPool = pool;
        commands.commandBufferCount = 1;
        VkCommandBuffer cmd{};
        VK(vkAllocateCommandBuffers(device, &commands, &cmd));
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        VK(vkBeginCommandBuffer(cmd, &begin));
        const auto barrier = [&](bool before) {
            std::array<VkImageMemoryBarrier2, 2> b{};
            for (int i = 0; i < 2; ++i) {
                b[i].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
                b[i].srcStageMask = b[i].dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
                b[i].srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
                b[i].dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
                b[i].oldLayout = before ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL;
                b[i].newLayout = before ? VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL
                                        : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
                b[i].image = images[i];
                b[i].subresourceRange = {aspects[i], 0, 1, 0, 2};
            }
            VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            dependency.imageMemoryBarrierCount = 2;
            dependency.pImageMemoryBarriers = b.data();
            vkCmdPipelineBarrier2(cmd, &dependency);
        };
        barrier(true);
        std::array<VkRenderingAttachmentInfo, 2> attachments{};
        for (int i = 0; i < 2; ++i) {
            attachments[i].sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
            attachments[i].imageView = views[i];
            attachments[i].imageLayout = VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL;
            attachments[i].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            attachments[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        }
        attachments[0].clearValue.color = {{0, 0, 1, 1}};
        attachments[1].clearValue.depthStencil = {1, 0};
        VkRenderingInfo pass{VK_STRUCTURE_TYPE_RENDERING_INFO};
        pass.renderArea = scissor;
        pass.layerCount = 1;
        pass.viewMask = 3;
        pass.colorAttachmentCount = 1;
        pass.pColorAttachments = &attachments[0];
        pass.pDepthAttachment = &attachments[1];
        vkCmdBeginRendering(cmd, &pass);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        const int32_t last_stage = extra.size() > 2;
        vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT, 0, 4, &last_stage);
        vkCmdDraw(cmd, 6, 1, 0, 0);
        vkCmdEndRendering(cmd);
        barrier(false);
        for (uint32_t i = 0; i < 2; ++i) {
            VkBufferImageCopy copy{};
            copy.bufferOffset = i * 2 * Layer;
            copy.imageSubresource = {aspects[i], 0, 0, 2};
            copy.imageExtent = {Size, Size, 1};
            vkCmdCopyImageToBuffer(cmd, images[i], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &copy);
        }
        VkMemoryBarrier2 host{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        host.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
        host.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        host.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
        host.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
        VkDependencyInfo to_host{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        to_host.memoryBarrierCount = 1;
        to_host.pMemoryBarriers = &host;
        vkCmdPipelineBarrier2(cmd, &to_host);
        VK(vkEndCommandBuffer(cmd));
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &cmd;
        std::memset(mapped, 0x5a, 4 * Layer);
        VK(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
        VK(vkQueueWaitIdle(queue));

        const auto* pixels = static_cast<const uint32_t*>(mapped);
        const auto* depths = reinterpret_cast<const float*>(pixels + 2 * Size * Size);
        constexpr uint32_t Row = Size / 2;
        std::array<uint32_t, 2> left{Size, Size};
        for (uint32_t eye = 0; eye < 2; ++eye) {
            const uint32_t want = eye ? 0xff00ff00u : 0xff0000ffu; // green, red
            uint32_t drawn = 0, clear = 0, other = 0, deep = 0;
            for (uint32_t y = 0; y < Size; ++y)
                for (uint32_t x = 0; x < Size; ++x) {
                    const uint32_t at = eye * Size * Size + y * Size + x;
                    const bool hit = pixels[at] == want;
                    drawn += hit;
                    clear += pixels[at] == 0xffff0000u;
                    other += !hit && pixels[at] != 0xffff0000u;
                    deep += hit == (depths[at] == .25f);
                    if (hit && y == Row && left[eye] == Size) left[eye] = x;
                }
            CHECK(drawn == Size * Size / 4);
            CHECK(clear == Size * Size * 3 / 4);
            CHECK(other == 0);
            CHECK(deep == Size * Size);
        }
        CHECK(left[0] == Size / 4);
        CHECK(left[1] - left[0] == Size / 8);
        vkDestroyPipeline(device, pipeline, nullptr);
        std::printf("%s %s\n", name, g_failed == failed_before ? "ok" : "FAILED");
        return 0;
    };
    if (run("vertex", {})) return 1;
    if (have.multiviewGeometryShader && features.features.geometryShader) {
        if (run("geometry", {{VK_SHADER_STAGE_GEOMETRY_BIT, geometry}})) return 1;
    } else std::puts("geometry: not offered by this driver");
    if (have.multiviewTessellationShader && features.features.tessellationShader) {
        if (run("tessellation", {{VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, control},
                                 {VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT, evaluation}})) return 1;
    } else std::puts("tessellation: not offered by this driver");
    CHECK(g_messages == 0);
    return Finish("multiview");
}
