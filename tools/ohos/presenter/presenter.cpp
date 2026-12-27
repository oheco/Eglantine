// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <optional>
#include <string_view>
#include <vector>

#include "video_core/vulkan_common/vulkan_instance.h"
#include "video_core/vulkan_common/vulkan_library.h"
#include "video_core/vulkan_common/vulkan_surface.h"
#include "gradient.h"

namespace {

namespace vk = Vulkan::vk;
using Core::Frontend::WindowSystemType;

enum Result : int {
    Success = 0,
    InvalidWindow = -1,
    InstanceFailed = -2,
    SurfaceFailed = -3,
    Unsupported = -4,
    SwapchainFailed = -5,
    RenderFailed = -6,
    TimedOut = -7,
    PresentFailed = -8,
    InternalError = -9,
    GuestFailed = -10,
};

constexpr uint64_t TimeoutNs = 1'000'000'000;

struct Observer {
    void (*on_present)(void*);
    void* context;
};

struct Target {
    vk::PhysicalDevice gpu;
    uint32_t family;
    VkSurfaceCapabilitiesKHR caps;
    VkSurfaceFormatKHR format;
};

std::optional<Target> FindTarget(const vk::Instance& instance, VkSurfaceKHR surface) {
    for (const auto handle : instance.EnumeratePhysicalDevices()) {
        const vk::PhysicalDevice gpu(handle, instance.Dispatch());
        const auto extensions = gpu.EnumerateDeviceExtensionProperties();
        if (std::none_of(extensions.begin(), extensions.end(), [](const auto& extension) {
                return std::string_view(extension.extensionName) == VK_KHR_SWAPCHAIN_EXTENSION_NAME;
            })) {
            continue;
        }
        const auto queues = gpu.GetQueueFamilyProperties();
        for (uint32_t family = 0; family < queues.size(); ++family) {
            if (!(queues[family].queueFlags & VK_QUEUE_GRAPHICS_BIT) ||
                !gpu.GetSurfaceSupportKHR(family, surface)) {
                continue;
            }
            VkSurfaceCapabilitiesKHR caps{};
            vk::Check(gpu.GetSurfaceCapabilitiesKHR(surface, caps));
            if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) ||
                !caps.supportedCompositeAlpha) {
                break;
            }
            std::vector<VkSurfaceFormatKHR> formats;
            vk::Check(gpu.GetSurfaceFormatsKHR(surface, formats));
            for (const auto preferred : {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_B8G8R8A8_UNORM,
                                         VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_B8G8R8A8_SRGB}) {
                for (const auto& format : formats) {
                    if (format.format == preferred || format.format == VK_FORMAT_UNDEFINED) {
                        return Target{gpu, family, caps, {preferred, format.colorSpace}};
                    }
                }
            }
        }
    }
    return std::nullopt;
}

VkExtent2D SurfaceExtent(const VkSurfaceCapabilitiesKHR& caps, VkExtent2D requested) {
    if (caps.currentExtent.width != std::numeric_limits<uint32_t>::max()) {
        return caps.currentExtent;
    }
    return {std::clamp(requested.width, caps.minImageExtent.width, caps.maxImageExtent.width),
            std::clamp(requested.height, caps.minImageExtent.height, caps.maxImageExtent.height)};
}

vk::SwapchainKHR MakeSwapchain(const vk::Device& device, VkSurfaceKHR surface, const Target& target,
                               VkExtent2D extent) {
    const auto& caps = target.caps;
    const auto alpha = caps.supportedCompositeAlpha & -caps.supportedCompositeAlpha;
    const VkSwapchainCreateInfoKHR ci{
        .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
        .surface = surface,
        .minImageCount = caps.minImageCount,
        .imageFormat = target.format.format,
        .imageColorSpace = target.format.colorSpace,
        .imageExtent = extent,
        .imageArrayLayers = 1,
        .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
        .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .preTransform = caps.currentTransform,
        .compositeAlpha = static_cast<VkCompositeAlphaFlagBitsKHR>(alpha),
        .presentMode = VK_PRESENT_MODE_FIFO_KHR,
        .clipped = VK_TRUE,
    };
    vk::SwapchainKHR swapchain;
    vk::Check(device.CreateSwapchainKHR(ci, swapchain));
    return swapchain;
}

vk::RenderPass MakePass(const vk::Device& device, VkFormat format) {
    const VkAttachmentDescription color{
        .format = format,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
        .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
    };
    constexpr VkAttachmentReference reference{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    const VkSubpassDescription subpass{
        .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
        .colorAttachmentCount = 1,
        .pColorAttachments = &reference,
    };
    constexpr VkSubpassDependency acquire{
        .srcSubpass = VK_SUBPASS_EXTERNAL,
        .dstSubpass = 0,
        .srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
    };
    return device.CreateRenderPass({.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
                                    .attachmentCount = 1,
                                    .pAttachments = &color,
                                    .subpassCount = 1,
                                    .pSubpasses = &subpass,
                                    .dependencyCount = 1,
                                    .pDependencies = &acquire});
}

constexpr VkClearValue Color(uint32_t rgb) {
    return {.color = {{((rgb >> 16) & 255) / 255.0f, ((rgb >> 8) & 255) / 255.0f,
                       (rgb & 255) / 255.0f, 1.0f}}};
}

void RecordPattern(const vk::CommandBuffer& commands, VkRenderPass pass, VkFramebuffer framebuffer,
                   VkExtent2D extent, const Eglantine::Gradient& gray) {
    constexpr auto background = Color(0x141316);
    commands.Begin({.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                    .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT});
    commands.BeginRenderPass({.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
                              .renderPass = pass,
                              .framebuffer = framebuffer,
                              .renderArea = {{0, 0}, extent},
                              .clearValueCount = 1,
                              .pClearValues = &background},
                             VK_SUBPASS_CONTENTS_INLINE);
    const uint32_t margin = std::min(extent.width, extent.height) / 12;
    const uint32_t width = extent.width - 2 * margin;
    const uint32_t bottom = extent.height - margin;
    const uint32_t gray_top = bottom - extent.height / 7;
    const auto swatch = [&](uint32_t index, uint32_t count, uint32_t y, uint32_t end,
                            uint32_t rgb) {
        const uint32_t x = margin + width * index / count;
        const uint32_t right = margin + width * (index + 1) / count;
        if (x < right && y < end) {
            const VkClearAttachment color{VK_IMAGE_ASPECT_COLOR_BIT, 0, Color(rgb)};
            const VkClearRect rect{
                {{static_cast<int32_t>(x), static_cast<int32_t>(y)}, {right - x, end - y}}, 0, 1};
            commands.ClearAttachments(color, rect);
        }
    };
    constexpr std::array colors{0xF35B79u, 0xFF946Eu, 0xFFD58Bu, 0x70D8BCu, 0x62B6F3u, 0xA58BF5u};
    for (uint32_t index = 0; index < colors.size(); ++index) {
        swatch(index, colors.size(), margin, gray_top - margin / 4, colors[index]);
    }
    for (uint32_t index = 0; index < gray.size(); ++index) {
        swatch(index, gray.size(), gray_top, bottom, gray[index]);
    }
    commands.EndRenderPass();
    commands.End();
}

bool FrameAccepted(VkResult result) {
    return result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR;
}

int DrawFrame(const vk::Device& device, const vk::DeviceDispatch& dispatch, const Target& target,
              const vk::SwapchainKHR& swapchain, VkExtent2D extent, Observer observer,
              const Eglantine::Gradient& gray) {
    std::vector<VkImage> images;
    vk::Check(swapchain.GetImages(images));
    if (images.empty()) {
        return SwapchainFailed;
    }
    const auto pass = MakePass(device, target.format.format);
    const auto pool = device.CreateCommandPool(
        {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = target.family});
    const auto buffers = pool.Allocate(1);
    if (buffers.IsOutOfPoolMemory()) {
        return RenderFailed;
    }
    const vk::CommandBuffer commands(buffers[0], dispatch);
    const auto queue = device.GetQueue(target.family);
    const auto ready = device.CreateSemaphore();
    const auto done = device.CreateSemaphore();
    const auto fence = device.CreateFence({.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO});
    uint32_t index{};
    const VkResult acquired =
        device.AcquireNextImageKHR(*swapchain, TimeoutNs, *ready, VK_NULL_HANDLE, &index);
    if (!FrameAccepted(acquired) || index >= images.size()) {
        return acquired == VK_TIMEOUT ? TimedOut : SwapchainFailed;
    }
    const auto view =
        device.CreateImageView({.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                .image = images[index],
                                .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                .format = target.format.format,
                                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}});
    const auto framebuffer =
        device.CreateFramebuffer({.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
                                  .renderPass = *pass,
                                  .attachmentCount = 1,
                                  .pAttachments = view.address(),
                                  .width = extent.width,
                                  .height = extent.height,
                                  .layers = 1});
    RecordPattern(commands, *pass, *framebuffer, extent, gray);
    constexpr VkPipelineStageFlags stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    const VkSubmitInfo submit{
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .waitSemaphoreCount = 1,
        .pWaitSemaphores = ready.address(),
        .pWaitDstStageMask = &stage,
        .commandBufferCount = 1,
        .pCommandBuffers = commands.address(),
        .signalSemaphoreCount = 1,
        .pSignalSemaphores = done.address(),
    };
    vk::Check(queue.Submit(submit, *fence));
    const VkResult rendered = fence.Wait(TimeoutNs);
    if (rendered != VK_SUCCESS) {
        device.WaitIdle();
        return rendered == VK_TIMEOUT ? TimedOut : RenderFailed;
    }
    const VkResult presented = queue.Present({.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
                                              .waitSemaphoreCount = 1,
                                              .pWaitSemaphores = done.address(),
                                              .swapchainCount = 1,
                                              .pSwapchains = swapchain.address(),
                                              .pImageIndices = &index});
    const VkResult idle = device.WaitIdle();
    if (!FrameAccepted(presented) || idle != VK_SUCCESS) {
        std::fprintf(stderr, "present=%d idle=%d\n", presented, idle);
        return PresentFailed;
    }
    if (observer.on_present) {
        observer.on_present(observer.context);
    }
    std::printf("ohos_surface=PASS size=%ux%u format=%d image=%u present=%d\n", extent.width,
                extent.height, target.format.format, index, presented);
    return Success;
}

int Run(WindowSystemType type, void* window, VkExtent2D requested, Observer observer = {}) {
    if (type == WindowSystemType::OHOS && (!window || !requested.width || !requested.height)) {
        return InvalidWindow;
    }
    auto failure = InstanceFailed;
    try {
        const auto library = Vulkan::OpenLibrary();
        vk::DeviceDispatch dispatch{};
        const auto instance = Vulkan::CreateInstance(*library, dispatch, VK_API_VERSION_1_1, type);
        if (type == WindowSystemType::Headless) {
            const auto devices = instance.EnumeratePhysicalDevices();
            if (devices.empty()) {
                return Unsupported;
            }
            const auto properties = vk::PhysicalDevice(devices.front(), dispatch).GetProperties();
            std::printf("eglantine_headless=PASS devices=%zu gpu=%s api=%u.%u.%u\n", devices.size(),
                        properties.deviceName, VK_API_VERSION_MAJOR(properties.apiVersion),
                        VK_API_VERSION_MINOR(properties.apiVersion),
                        VK_API_VERSION_PATCH(properties.apiVersion));
            return Success;
        }
        Eglantine::Gradient gray{};
        try {
            if (!Eglantine::ComputeGuestGradient(gray)) {
                return GuestFailed;
            }
        } catch (const std::exception& error) {
            std::fprintf(stderr, "A64 guest: %s\n", error.what());
            return GuestFailed;
        }
        failure = SurfaceFailed;
        const auto surface =
            Vulkan::CreateSurface(instance, {.type = type, .render_surface = window});
        if (!dispatch.vkGetPhysicalDeviceSurfaceSupportKHR ||
            !dispatch.vkGetPhysicalDeviceSurfaceFormatsKHR ||
            !dispatch.vkGetPhysicalDeviceSurfaceCapabilitiesKHR) {
            return Unsupported;
        }
        failure = Unsupported;
        const auto target = FindTarget(instance, *surface);
        if (!target) {
            return Unsupported;
        }
        const auto extent = SurfaceExtent(target->caps, requested);
        if (!extent.width || !extent.height) {
            return InvalidWindow;
        }
        failure = SwapchainFailed;
        constexpr float priority = 1.0f;
        const VkDeviceQueueCreateInfo queue_info{
            .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
            .queueFamilyIndex = target->family,
            .queueCount = 1,
            .pQueuePriorities = &priority,
        };
        constexpr std::array extensions{VK_KHR_SWAPCHAIN_EXTENSION_NAME};
        const auto device =
            vk::Device::Create(target->gpu, queue_info, extensions, nullptr, dispatch);
        if (!dispatch.vkCreateSwapchainKHR || !dispatch.vkDestroySwapchainKHR ||
            !dispatch.vkGetSwapchainImagesKHR || !dispatch.vkAcquireNextImageKHR ||
            !dispatch.vkQueuePresentKHR) {
            return Unsupported;
        }
        const auto swapchain = MakeSwapchain(device, *surface, *target, extent);
        failure = RenderFailed;
        return DrawFrame(device, dispatch, *target, swapchain, extent, observer, gray);
    } catch (const vk::Exception& error) {
        std::fprintf(stderr, "Vulkan stage=%d result=%s\n", failure, error.what());
        return failure;
    } catch (...) {
        return InternalError;
    }
}

}

extern "C" __attribute__((visibility("default"))) int eglantine_present(void* native_window,
                                                                        uint32_t width,
                                                                        uint32_t height) {
    return Run(WindowSystemType::OHOS, native_window, {width, height});
}

extern "C" __attribute__((visibility("default"))) int eglantine_present_observed(
    void* native_window, uint32_t width, uint32_t height, void (*on_present)(void*),
    void* context) {
    return Run(WindowSystemType::OHOS, native_window, {width, height}, {on_present, context});
}

extern "C" __attribute__((visibility("default"))) int eglantine_headless() {
    return Run(WindowSystemType::Headless, nullptr, {});
}
