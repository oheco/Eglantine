// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstdio>
#include <cstring>
#include <span>
#include <stdexcept>
#include <vulkan/vulkan.h>
#include "video_core/host_shaders/nvn_counter_comp_spv.h"
#include "video_core/host_shaders/nvn_quad_indirect_comp_spv.h"
#include "video_core/host_shaders/nvn_wb_merge_comp_spv.h"

namespace Eglantine {

using Region = std::array<uint32_t, 1024>;
using Storage = std::array<Region, 4>;
using CheckResult = void (*)(VkResult, const char*);

struct ComputeDispatch {
    VkDevice device;
    VkShaderModule module{};
    VkDescriptorSetLayout bindings{};
    VkDescriptorPool pool{};
    VkPipelineLayout layout{};
    VkPipeline pipeline{};

    ~ComputeDispatch() {
        vkDestroyPipeline(device, pipeline, nullptr);
        vkDestroyPipelineLayout(device, layout, nullptr);
        vkDestroyDescriptorPool(device, pool, nullptr);
        vkDestroyDescriptorSetLayout(device, bindings, nullptr);
        vkDestroyShaderModule(device, module, nullptr);
    }

    void Run(auto& probe, CheckResult check, std::span<const uint32_t> shader,
             std::span<const uint32_t> push, uint32_t groups) {
        const VkShaderModuleCreateInfo code{.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                            .codeSize = shader.size_bytes(),
                                            .pCode = shader.data()};
        check(vkCreateShaderModule(device, &code, nullptr, &module), "vkCreateShaderModule");
        constexpr auto storage = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        constexpr auto compute = VK_SHADER_STAGE_COMPUTE_BIT;
        std::array<VkDescriptorSetLayoutBinding, 4> entries{};
        for (uint32_t i = 0; i < entries.size(); ++i) {
            entries[i] = {i, storage, 1, compute, nullptr};
        }
        const VkDescriptorSetLayoutCreateInfo set_info{
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .bindingCount = entries.size(), .pBindings = entries.data()};
        check(vkCreateDescriptorSetLayout(device, &set_info, nullptr, &bindings), "set layout");
        const VkDescriptorPoolSize size{storage, entries.size()};
        const VkDescriptorPoolCreateInfo pool_info{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                                   .maxSets = 1, .poolSizeCount = 1,
                                                   .pPoolSizes = &size};
        check(vkCreateDescriptorPool(device, &pool_info, nullptr, &pool), "descriptor pool");
        const VkDescriptorSetAllocateInfo alloc{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                                 .descriptorPool = pool, .descriptorSetCount = 1,
                                                 .pSetLayouts = &bindings};
        VkDescriptorSet set{};
        check(vkAllocateDescriptorSets(device, &alloc, &set), "descriptor set");
        for (uint32_t i = 0; i < entries.size(); ++i) {
            const VkDescriptorBufferInfo info{probe.readback, i * sizeof(Region), sizeof(Region)};
            const VkWriteDescriptorSet write{.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                             .dstSet = set, .dstBinding = i, .descriptorCount = 1,
                                             .descriptorType = storage, .pBufferInfo = &info};
            vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
        }
        const VkPushConstantRange range{compute, 0, static_cast<uint32_t>(push.size_bytes())};
        const VkPipelineLayoutCreateInfo layout_info{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
            .setLayoutCount = 1, .pSetLayouts = &bindings,
            .pushConstantRangeCount = 1, .pPushConstantRanges = &range};
        check(vkCreatePipelineLayout(device, &layout_info, nullptr, &layout), "pipeline layout");
        const VkComputePipelineCreateInfo pipeline_info{
            .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
            .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                      .stage = compute, .module = module, .pName = "main"},
            .layout = layout};
        check(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipeline_info, nullptr, &pipeline),
              "vkCreateComputePipelines");
        const auto cmd = probe.Begin();
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, nullptr);
        vkCmdPushConstants(cmd, layout, compute, 0, range.size, push.data());
        vkCmdDispatch(cmd, groups, 1, 1);
        probe.Submit(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);
    }
};

void CheckCompute(auto& probe, CheckResult check) {
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(probe.gpu, &properties);
    const auto& limits = properties.limits;
    if (limits.maxComputeWorkGroupInvocations < 256 || limits.maxComputeWorkGroupSize[0] < 256 ||
        sizeof(Region) % limits.minStorageBufferOffsetAlignment != 0) {
        throw std::runtime_error("unsupported NVN compute limits");
    }
    const auto test = [&](const char* name, const auto& shader, const auto& push, uint32_t groups,
                          const Storage& input, const Storage& expected) {
        void* mapped{};
        check(vkMapMemory(probe.device, probe.host_memory, 0, VK_WHOLE_SIZE, 0, &mapped), "map");
        const VkMappedMemoryRange range{.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE,
                                        .memory = probe.host_memory, .size = VK_WHOLE_SIZE};
        std::memcpy(mapped, &input, sizeof(input));
        check(vkFlushMappedMemoryRanges(probe.device, 1, &range), "flush");
        ComputeDispatch{probe.device}.Run(probe, check, shader, push, groups);
        check(vkInvalidateMappedMemoryRanges(probe.device, 1, &range), "invalidate");
        Storage result{};
        std::memcpy(&result, mapped, sizeof(result));
        vkUnmapMemory(probe.device, probe.host_memory);
        for (size_t b = 0; b < result.size(); ++b) {
            for (size_t i = 0; i < result[b].size(); ++i) {
                if (result[b][i] != expected[b][i]) {
                    std::fprintf(stderr, "%s binding=%zu index=%zu got=%#x expected=%#x\n", name,
                                 b, i, result[b][i], expected[b][i]);
                    throw std::runtime_error("incorrect GPU result");
                }
            }
        }
        std::printf("%s=PASS groups=%u checked_words=%zu\n", name, groups,
                    sizeof(Storage) / sizeof(uint32_t));
    };
    Storage guard{};
    for (auto& region : guard) {
        region.fill(0xa5a5a5a5u);
    }
    {
        auto input = guard;
        constexpr uint32_t draws = 67;
        for (uint32_t i = 0; i < draws; ++i) {
            const auto base = 1 + 6 * i;
            input[0][base] = 3 + 4 * i;
            input[0][base + 1] = i % 4;
            input[0][base + 2] = 800 + i;
            input[0][base + 3] = 17 + 3 * i;
        }
        auto expected = input;
        for (uint32_t i = 0; i < draws; ++i) {
            expected[1][5 * i] = 6 * std::min(i, 60u);
            expected[1][5 * i + 1] = i % 4;
            expected[1][5 * i + 2] = 0;
            expected[1][5 * i + 3] = 800 + i;
            expected[1][5 * i + 4] = 17 + 3 * i;
        }
        test("nvn_quad_indirect", NVN_QUAD_INDIRECT_COMP_SPV, std::array{1u, 6u, draws, 60u},
             2, input, expected);
    }
    {
        auto input = guard;
        input[0][0] = 0xfffffffeu;
        input[0][1] = 17;
        input[0][10] = 5;
        input[0][11] = 7;
        auto expected = input;
        expected[0][0] = 3;
        expected[0][1] = 25;
        test("nvn_counter", NVN_COUNTER_COMP_SPV, std::array<uint32_t, 21>{0, 2}, 1, input, expected);
    }
    {
        auto input = guard;
        input[0][0] = 0x11223344u;
        input[0][17] = 0x01234567u;
        input[0][258] = 0x87654321u;
        input[3][0] = input[3][1] = 0;
        auto expected = input;
        expected[2][0] = 0x1122a5a5u;
        expected[2][17] = 0x01234567u;
        expected[2][258] = 0xa5a5a521u;
        expected[3][0] = expected[3][1] = 3;
        test("nvn_wb_merge", NVN_WB_MERGE_COMP_SPV,
             std::array{0u, 0u, 0u, 259u, 0xffff0000u, 0xffu, 0u, 0u, 0u}, 2, input, expected);
    }
}

}
