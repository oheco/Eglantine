// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#ifndef VK_USE_PLATFORM_OHOS
#define VK_USE_PLATFORM_OHOS
#endif
#include <vulkan/vulkan.h>

#ifdef EGLANTINE_NV_PROBE
#include "../shaders/compute.h"
#endif

namespace {

using Pixel = std::array<uint8_t, 4>;
constexpr std::array colors{Pixel{17, 91, 197, 255}, Pixel{223, 53, 7, 129}};
constexpr VkExtent3D extent{65, 37, 1};
constexpr uint32_t layer_pixels = extent.width * extent.height;
constexpr VkDeviceSize readback_bytes = layer_pixels * colors.size() * sizeof(Pixel);

void Check(VkResult result, const char* operation) {
    if (result != VK_SUCCESS) {
        throw std::runtime_error(std::string(operation) + " VkResult=" + std::to_string(result));
    }
}

bool Has(const std::vector<VkExtensionProperties>& extensions, std::string_view name) {
    return std::any_of(extensions.begin(), extensions.end(),
                       [name](const auto& entry) { return entry.extensionName == name; });
}

bool CheckRequirements(VkPhysicalDevice gpu, const VkPhysicalDeviceProperties& properties,
                       uint32_t api) {
    uint32_t count{};
    Check(vkEnumerateDeviceExtensionProperties(gpu, nullptr, &count, nullptr),
          "count device extensions");
    std::vector<VkExtensionProperties> extensions(count);
    Check(vkEnumerateDeviceExtensionProperties(gpu, nullptr, &count, extensions.data()),
          "enumerate device extensions");
    extensions.resize(count);

    unsigned missing_extensions{};
    const auto require_extension = [&](const char* name) {
        if (!Has(extensions, name)) {
            std::printf("missing_extension=%s\n", name);
            ++missing_extensions;
        }
    };
    require_extension(VK_EXT_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME);
    require_extension(VK_KHR_DRIVER_PROPERTIES_EXTENSION_NAME);
    require_extension(VK_KHR_SAMPLER_MIRROR_CLAMP_TO_EDGE_EXTENSION_NAME);
    require_extension(VK_KHR_SHADER_FLOAT_CONTROLS_EXTENSION_NAME);
    if (api < VK_API_VERSION_1_2) {
        require_extension(VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME);
    }

    VkPhysicalDeviceShaderDemoteToHelperInvocationFeatures demote{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DEMOTE_TO_HELPER_INVOCATION_FEATURES};
    VkPhysicalDeviceHostQueryResetFeatures reset{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES};
    VkPhysicalDeviceVariablePointersFeatures pointers{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VARIABLE_POINTERS_FEATURES};
    VkPhysicalDeviceShaderDrawParametersFeatures draw{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES,
        .pNext = &pointers};
    VkPhysicalDeviceFeatures2 query{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
                                    .pNext = &draw};
    if (api >= VK_API_VERSION_1_2 || Has(extensions, VK_EXT_HOST_QUERY_RESET_EXTENSION_NAME)) {
        reset.pNext = query.pNext;
        query.pNext = &reset;
    }
    if (api >= VK_API_VERSION_1_3 ||
        Has(extensions, VK_EXT_SHADER_DEMOTE_TO_HELPER_INVOCATION_EXTENSION_NAME)) {
        demote.pNext = query.pNext;
        query.pNext = &demote;
    }
    vkGetPhysicalDeviceFeatures2(gpu, &query);
    const auto& core = query.features;
    unsigned missing_features{};
    const auto require_feature = [&](const char* name, VkBool32 supported) {
        if (!supported) {
            std::printf("missing_feature=%s\n", name);
            ++missing_features;
        }
    };
#define REQUIRE_FEATURE(group, name) require_feature(#name, group.name)
    REQUIRE_FEATURE(core, depthBiasClamp);
    REQUIRE_FEATURE(core, depthClamp);
    REQUIRE_FEATURE(core, drawIndirectFirstInstance);
    REQUIRE_FEATURE(core, dualSrcBlend);
    REQUIRE_FEATURE(core, fillModeNonSolid);
    REQUIRE_FEATURE(core, fragmentStoresAndAtomics);
    REQUIRE_FEATURE(core, geometryShader);
    REQUIRE_FEATURE(core, imageCubeArray);
    REQUIRE_FEATURE(core, independentBlend);
    REQUIRE_FEATURE(core, largePoints);
    REQUIRE_FEATURE(core, logicOp);
    REQUIRE_FEATURE(core, multiDrawIndirect);
    REQUIRE_FEATURE(core, multiViewport);
    REQUIRE_FEATURE(core, occlusionQueryPrecise);
    REQUIRE_FEATURE(core, robustBufferAccess);
    REQUIRE_FEATURE(core, samplerAnisotropy);
    REQUIRE_FEATURE(core, sampleRateShading);
    REQUIRE_FEATURE(core, shaderClipDistance);
    REQUIRE_FEATURE(core, shaderCullDistance);
    REQUIRE_FEATURE(core, shaderImageGatherExtended);
    REQUIRE_FEATURE(core, shaderStorageImageWriteWithoutFormat);
    REQUIRE_FEATURE(core, tessellationShader);
    REQUIRE_FEATURE(core, vertexPipelineStoresAndAtomics);
    REQUIRE_FEATURE(core, wideLines);
    REQUIRE_FEATURE(reset, hostQueryReset);
    REQUIRE_FEATURE(demote, shaderDemoteToHelperInvocation);
    REQUIRE_FEATURE(draw, shaderDrawParameters);
    REQUIRE_FEATURE(pointers, variablePointers);
    REQUIRE_FEATURE(pointers, variablePointersStorageBuffer);
#undef REQUIRE_FEATURE

    unsigned missing_limits{};
    const auto require_limit = [&](const char* name, uint32_t value, uint32_t minimum) {
        std::printf("%s=%s value=%u minimum=%u\n", value < minimum ? "missing_limit" : "limit",
                    name, value, minimum);
        missing_limits += value < minimum;
    };
    const auto& limits = properties.limits;
    std::printf("alignment uniform=%llu storage=%llu atom=%llu max_storage=%u\n",
                static_cast<unsigned long long>(limits.minUniformBufferOffsetAlignment),
                static_cast<unsigned long long>(limits.minStorageBufferOffsetAlignment),
                static_cast<unsigned long long>(limits.nonCoherentAtomSize), limits.maxStorageBufferRange);
    std::printf("features int64=%u float64=%u sparse_binding=%u sparse_2d=%u sparse_alias=%u "
                "vertex_stores=%u fragment_stores=%u precise_occlusion=%u\n",
                core.shaderInt64, core.shaderFloat64, core.sparseBinding, core.sparseResidencyImage2D,
                core.sparseResidencyAliased, core.vertexPipelineStoresAndAtomics,
                core.fragmentStoresAndAtomics, core.occlusionQueryPrecise);
    const auto sparse_r8 = [&](VkSparseImageFormatProperties* out) {
        vkGetPhysicalDeviceSparseImageFormatProperties(
            gpu, VK_FORMAT_R8_UNORM, VK_IMAGE_TYPE_2D, VK_SAMPLE_COUNT_1_BIT,
            VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                VK_IMAGE_USAGE_SAMPLED_BIT,
            VK_IMAGE_TILING_OPTIMAL, &count, out);
    };
    sparse_r8(nullptr);
    std::vector<VkSparseImageFormatProperties> blocks(count);
    sparse_r8(blocks.data());
    std::printf("sparse_r8 count=%u strict=%u\n", count,
                properties.sparseProperties.residencyNonResidentStrict);
    for (const auto& block : blocks) {
        const auto shape = block.imageGranularity;
        std::printf("sparse_r8 aspect=%u width=%u height=%u depth=%u flags=%u\n",
                    block.aspectMask, shape.width, shape.height, shape.depth, block.flags);
    }
    require_limit("maxUniformBufferRange", limits.maxUniformBufferRange, 65536);
    require_limit("maxViewports", limits.maxViewports, 16);
    require_limit("maxColorAttachments", limits.maxColorAttachments, 8);
    require_limit("maxClipDistances", limits.maxClipDistances, 8);

    const bool complete = !missing_extensions && !missing_features && !missing_limits;
    std::printf("eglantine_v1.1.0_headless=%s missing_extensions=%u missing_features=%u "
                "missing_limits=%u\n",
                complete ? "PASS" : "MISSING", missing_extensions, missing_features,
                missing_limits);
    std::printf("VK_KHR_swapchain=%u presentation=NOT_TESTED\n",
                unsigned(Has(extensions, VK_KHR_SWAPCHAIN_EXTENSION_NAME)));
    return complete;
}

struct Probe {
    VkInstance instance{};
    VkPhysicalDevice gpu{};
    VkDevice device{};
    VkQueue queue{};
    VkCommandPool pool{};
    VkFence fence{};
    VkImage image{};
    VkDeviceMemory image_memory{};
    VkBuffer readback{};
    VkDeviceMemory host_memory{};

    ~Probe() {
        if (device) {
            vkDestroyFence(device, fence, nullptr);
            vkDestroyCommandPool(device, pool, nullptr);
            vkDestroyBuffer(device, readback, nullptr);
            vkFreeMemory(device, host_memory, nullptr);
            vkDestroyImage(device, image, nullptr);
            vkFreeMemory(device, image_memory, nullptr);
            vkDestroyDevice(device, nullptr);
        }
        if (instance) {
            vkDestroyInstance(instance, nullptr);
        }
    }

    bool SelectDevice() {
        uint32_t version{};
        Check(vkEnumerateInstanceVersion(&version), "vkEnumerateInstanceVersion");
        if (version < VK_API_VERSION_1_1) {
            throw std::runtime_error("Vulkan 1.1 loader required");
        }
        uint32_t count{};
        Check(vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr),
              "count instance extensions");
        std::vector<VkExtensionProperties> extensions(count);
        Check(vkEnumerateInstanceExtensionProperties(nullptr, &count, extensions.data()),
              "enumerate instance extensions");
        extensions.resize(count);
        std::printf("VK_KHR_surface=%u VK_OHOS_surface=%u\n",
                    unsigned(Has(extensions, VK_KHR_SURFACE_EXTENSION_NAME)),
                    unsigned(Has(extensions, VK_OHOS_SURFACE_EXTENSION_NAME)));
        const VkApplicationInfo app{.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                                    .pApplicationName = "Eglantine OHOS GPU probe",
                                    .apiVersion = std::min(version, VK_API_VERSION_1_3)};
        const VkInstanceCreateInfo info{.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                        .pApplicationInfo = &app};
        Check(vkCreateInstance(&info, nullptr, &instance), "vkCreateInstance");
        Check(vkEnumeratePhysicalDevices(instance, &count, nullptr), "count physical devices");
        std::vector<VkPhysicalDevice> devices(count);
        Check(vkEnumeratePhysicalDevices(instance, &count, devices.data()),
              "enumerate physical devices");
        devices.resize(count);
        for (auto candidate : devices) {
            VkPhysicalDeviceProperties properties{};
            vkGetPhysicalDeviceProperties(candidate, &properties);
            if (properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) {
                continue;
            }
            gpu = candidate;
            const uint32_t api = properties.apiVersion;
            std::printf("device=%s api=%u.%u.%u driver=0x%x\n", properties.deviceName,
                        VK_API_VERSION_MAJOR(api), VK_API_VERSION_MINOR(api),
                        VK_API_VERSION_PATCH(api), properties.driverVersion);
            if (api < VK_API_VERSION_1_1) {
                throw std::runtime_error("Vulkan 1.1 device required");
            }
            return CheckRequirements(gpu, properties, std::min(app.apiVersion, api));
        }
        throw std::runtime_error("no non-CPU Vulkan device");
    }

    void CreateQueue(VkQueueFlags required) {
        uint32_t count{};
        vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, nullptr);
        std::vector<VkQueueFamilyProperties> families(count);
        vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, families.data());
        uint32_t index{};
        while (index < count && (families[index].queueFlags & required) != required) {
            ++index;
        }
        if (index == count) {
            throw std::runtime_error("no matching queue");
        }
        constexpr float priority = 1.0f;
        const VkDeviceQueueCreateInfo family{.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                             .queueFamilyIndex = index,
                                             .queueCount = 1,
                                             .pQueuePriorities = &priority};
        VkPhysicalDeviceFeatures available{};
        vkGetPhysicalDeviceFeatures(gpu, &available);
        VkPhysicalDeviceFeatures enabled{};
        if (available.sparseBinding && available.sparseResidencyImage2D &&
            (families[index].queueFlags & VK_QUEUE_SPARSE_BINDING_BIT)) {
            enabled.sparseBinding = VK_TRUE;
            enabled.sparseResidencyImage2D = VK_TRUE;
        }
        const VkDeviceCreateInfo info{.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                      .queueCreateInfoCount = 1,
                                      .pQueueCreateInfos = &family,
                                      .pEnabledFeatures = &enabled};
        Check(vkCreateDevice(gpu, &info, nullptr, &device), "vkCreateDevice");
        if (enabled.sparseBinding) {
            InspectSparseImage();
        }
        vkGetDeviceQueue(device, index, 0, &queue);
        const VkCommandPoolCreateInfo pool_info{.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                                .queueFamilyIndex = index};
        Check(vkCreateCommandPool(device, &pool_info, nullptr, &pool), "vkCreateCommandPool");
    }

    void InspectSparseImage() const {
        const VkImageCreateInfo target{
            .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
            .flags = VK_IMAGE_CREATE_SPARSE_BINDING_BIT | VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT,
            .imageType = VK_IMAGE_TYPE_2D,
            .format = VK_FORMAT_R8_UNORM,
            .extent = {4096, 2048, 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = VK_SAMPLE_COUNT_1_BIT,
            .tiling = VK_IMAGE_TILING_OPTIMAL,
            .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                     VK_IMAGE_USAGE_SAMPLED_BIT};
        VkImage sparse{};
        const auto created = vkCreateImage(device, &target, nullptr, &sparse);
        if (created != VK_SUCCESS) {
            std::printf("sparse_create=%d\n", static_cast<int>(created));
            return;
        }
        VkMemoryRequirements memory{};
        vkGetImageMemoryRequirements(device, sparse, &memory);
        uint32_t count{};
        vkGetImageSparseMemoryRequirements(device, sparse, &count, nullptr);
        std::vector<VkSparseImageMemoryRequirements> entries(count);
        vkGetImageSparseMemoryRequirements(device, sparse, &count, entries.data());
        std::printf("sparse_image alignment=%llu requirements=%u\n",
                    static_cast<unsigned long long>(memory.alignment), count);
        for (const auto& entry : entries) {
            const auto& props = entry.formatProperties;
            std::printf("sparse_block aspect=%u width=%u height=%u flags=%u tail_lod=%u tail_size=%llu\n",
                        props.aspectMask, props.imageGranularity.width, props.imageGranularity.height,
                        props.flags, entry.imageMipTailFirstLod,
                        static_cast<unsigned long long>(entry.imageMipTailSize));
        }
        vkDestroyImage(device, sparse, nullptr);
    }

    void Allocate(const VkMemoryRequirements& requirements, VkMemoryPropertyFlags flags,
                  VkDeviceMemory& memory) {
        VkPhysicalDeviceMemoryProperties types{};
        vkGetPhysicalDeviceMemoryProperties(gpu, &types);
        for (uint32_t i = 0; i < types.memoryTypeCount; ++i) {
            if ((requirements.memoryTypeBits & (1u << i)) &&
                (types.memoryTypes[i].propertyFlags & flags) == flags) {
                const VkMemoryAllocateInfo info{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                                .allocationSize = requirements.size,
                                                .memoryTypeIndex = i};
                Check(vkAllocateMemory(device, &info, nullptr, &memory), "vkAllocateMemory");
                return;
            }
        }
        throw std::runtime_error("no suitable memory type");
    }

    void CreateResources(VkBufferUsageFlags usage) {
        const VkImageCreateInfo target{
            .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
            .imageType = VK_IMAGE_TYPE_2D,
            .format = VK_FORMAT_R8G8B8A8_UNORM,
            .extent = extent,
            .mipLevels = 1,
            .arrayLayers = colors.size(),
            .samples = VK_SAMPLE_COUNT_1_BIT,
            .tiling = VK_IMAGE_TILING_OPTIMAL,
            .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
        Check(vkCreateImage(device, &target, nullptr, &image), "vkCreateImage");
        VkMemoryRequirements requirements{};
        vkGetImageMemoryRequirements(device, image, &requirements);
        Allocate(requirements, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, image_memory);
        Check(vkBindImageMemory(device, image, image_memory, 0), "vkBindImageMemory");
        const VkBufferCreateInfo buffer{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                        .size = readback_bytes,
                                        .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | usage};
        Check(vkCreateBuffer(device, &buffer, nullptr, &readback), "vkCreateBuffer");
        vkGetBufferMemoryRequirements(device, readback, &requirements);
        Allocate(requirements, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, host_memory);
        Check(vkBindBufferMemory(device, readback, host_memory, 0), "vkBindBufferMemory");
    }

    void ClearAndCopy() {
        const auto cmd = Begin();
        VkImageMemoryBarrier barrier{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                     .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                                     .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                     .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                     .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                     .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                     .image = image,
                                     .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0,
                                                          colors.size()}};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &barrier);
        for (uint32_t i = 0; i < colors.size(); ++i) {
            const VkImageSubresourceRange layer{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, i, 1};
            VkClearColorValue clear{};
            for (size_t channel = 0; channel < colors[i].size(); ++channel) {
                clear.float32[channel] = colors[i][channel] / 255.0f;
            }
            vkCmdClearColorImage(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &clear, 1,
                                 &layer);
        }
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                             0, nullptr, 0, nullptr, 1, &barrier);
        const VkBufferImageCopy copy{
            .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, colors.size()},
            .imageExtent = extent};
        vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback, 1, &copy);
        Submit(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    }

    VkCommandBuffer Begin() {
        VkCommandBuffer cmd{};
        const VkCommandBufferAllocateInfo allocation{
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
            .commandPool = pool,
            .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
            .commandBufferCount = 1};
        Check(vkAllocateCommandBuffers(device, &allocation, &cmd), "vkAllocateCommandBuffers");
        const VkCommandBufferBeginInfo begin{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                             .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        Check(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer");
        return cmd;
    }

    void Submit(VkCommandBuffer cmd, VkPipelineStageFlags stage, VkAccessFlags access) {
        const VkMemoryBarrier host{.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                                   .srcAccessMask = access,
                                   .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
        vkCmdPipelineBarrier(cmd, stage, VK_PIPELINE_STAGE_HOST_BIT, 0,
                             1, &host, 0, nullptr, 0, nullptr);
        Check(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");
        if (fence) {
            Check(vkResetFences(device, 1, &fence), "vkResetFences");
        } else {
            const VkFenceCreateInfo fence_info{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            Check(vkCreateFence(device, &fence_info, nullptr, &fence), "vkCreateFence");
        }
        const VkSubmitInfo submit{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                                  .commandBufferCount = 1,
                                  .pCommandBuffers = &cmd};
        Check(vkQueueSubmit(queue, 1, &submit, fence), "vkQueueSubmit");
        const auto result = vkWaitForFences(device, 1, &fence, VK_TRUE, 10'000'000'000ULL);
        if (result != VK_SUCCESS) {
            std::fprintf(stderr, "workload=FAIL vkWaitForFences VkResult=%d\n", result);
            std::fflush(nullptr);
            std::_Exit(1);
        }
    }

    void CheckTimestamps() {
        constexpr uint32_t capacity = 512;
        constexpr uint32_t total = 20000;
        const VkQueryPoolCreateInfo info{.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                                         .queryType = VK_QUERY_TYPE_TIMESTAMP,
                                         .queryCount = capacity};
        VkQueryPool queries{};
        Check(vkCreateQueryPool(device, &info, nullptr, &queries), "vkCreateQueryPool");
        std::array<uint64_t, capacity> results{};
        try {
            for (uint32_t first = 0; first < total; first += capacity) {
                const uint32_t count = std::min(capacity, total - first);
                auto cmd = Begin();
                vkCmdResetQueryPool(cmd, queries, 0, count);
                for (uint32_t i = 0; i < count; ++i) {
                    vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries, i);
                }
                Submit(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT);
                Check(vkGetQueryPoolResults(device, queries, 0, count, sizeof(results), results.data(),
                                            sizeof(uint64_t), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT),
                      "vkGetQueryPoolResults");
                vkFreeCommandBuffers(device, pool, 1, &cmd);
                if (!std::is_sorted(results.begin(), results.begin() + count) || !results[count - 1]) {
                    throw std::runtime_error("invalid timestamp sequence");
                }
                std::printf("timestamp_checked=%u\n", first + count);
                std::fflush(stdout);
            }
        } catch (...) {
            vkDestroyQueryPool(device, queries, nullptr);
            throw;
        }
        vkDestroyQueryPool(device, queries, nullptr);
    }

    void Verify() {
        void* mapped{};
        Check(vkMapMemory(device, host_memory, 0, VK_WHOLE_SIZE, 0, &mapped), "vkMapMemory");
        const VkMappedMemoryRange range{.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE,
                                        .memory = host_memory,
                                        .size = VK_WHOLE_SIZE};
        Check(vkInvalidateMappedMemoryRanges(device, 1, &range), "vkInvalidateMappedMemoryRanges");
        const auto* data = static_cast<const uint8_t*>(mapped);
        unsigned mismatches{};
        for (uint32_t i = 0; i < layer_pixels * colors.size(); ++i) {
            const auto& expected = colors[i / layer_pixels];
            const auto* pixel = data + i * expected.size();
            if (std::memcmp(pixel, expected.data(), expected.size()) == 0) {
                continue;
            }
            ++mismatches;
            if (mismatches == 1) {
                std::fprintf(stderr, "first_mismatch=%u rgba=%u,%u,%u,%u expected=%u,%u,%u,%u\n",
                             i, pixel[0], pixel[1], pixel[2], pixel[3], expected[0], expected[1],
                             expected[2], expected[3]);
            }
        }
        vkUnmapMemory(device, host_memory);
        std::printf("rgba8_clear_copy=%ux%ux%zu checked_pixels=%zu mismatches=%u\n", extent.width,
                    extent.height, colors.size(), layer_pixels * colors.size(), mismatches);
        if (mismatches) {
            throw std::runtime_error("pixel verification failed");
        }
    }
};

}

int main(int argc, char** argv) {
    const bool strict = argc == 2 && std::string_view(argv[1]) == "--require-all";
    const bool timestamps = argc == 2 && std::string_view(argv[1]) == "--timestamps";
    if (argc != 1 && !strict && !timestamps) {
        std::fprintf(stderr, "usage: %s [--require-all|--timestamps]\n", argv[0]);
        return 1;
    }
    try {
        Probe probe;
        const bool complete = probe.SelectDevice();
#ifdef EGLANTINE_NV_PROBE
        probe.CreateQueue(VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT);
        probe.CreateResources(VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
#else
        probe.CreateQueue(VK_QUEUE_GRAPHICS_BIT);
        probe.CreateResources(0);
#endif
        probe.ClearAndCopy();
        probe.Verify();
        if (timestamps) {
            probe.CheckTimestamps();
        }
#ifdef EGLANTINE_NV_PROBE
        static_assert(readback_bytes >= sizeof(Eglantine::Storage));
        Eglantine::CheckCompute(probe, Check);
#endif
        std::puts("workload=PASS");
        return strict && !complete ? 2 : 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "workload=FAIL %s\n", error.what());
        return 1;
    }
}
