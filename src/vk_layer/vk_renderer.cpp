// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 gfgerard and the Gyro4All contributors
// Additional permissions under GNU GPL version 3 section 7: see COPYING.md

#include "vk_renderer.hpp"

#include "imgui_vk_shaders.h"
#include "panel_vk_shaders.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>

namespace g4a_vk {
namespace {

constexpr float kWhiteNits = 203.0f;
constexpr VkDeviceSize kMinDynamicBytes = 64u * 1024u;
constexpr uint64_t kFenceWaitNs = 100'000'000ull;
constexpr uint64_t kDestroyWaitNs = 1'000'000'000ull;

VkDeviceSize align_up(VkDeviceSize v, VkDeviceSize align) {
    return (v + align - 1u) & ~(align - 1u);
}

struct ImGuiPushConstants {
    float scale[2];
    float translate[2];
};

}  // namespace

VkRenderer::~VkRenderer() {
    std::lock_guard<std::mutex> lock(mutex_);
    shutdown(false);
}

bool VkRenderer::load_functions(const PresentParams& p) {
    f_ = {};
    f_.get_instance_proc = p.get_instance_proc_addr;
    f_.get_device_proc = p.get_device_proc_addr;
    if (!f_.get_instance_proc || !f_.get_device_proc) return false;

    auto load_inst = [&](auto& out, const char* name) {
        out = reinterpret_cast<std::remove_reference_t<decltype(out)>>(f_.get_instance_proc(instance_, name));
        return out != nullptr;
    };
    auto load_dev = [&](auto& out, const char* name) {
        out = reinterpret_cast<std::remove_reference_t<decltype(out)>>(f_.get_device_proc(device_, name));
        return out != nullptr;
    };

    const bool ok = load_inst(f_.queue_family_properties, "vkGetPhysicalDeviceQueueFamilyProperties") &&
                    load_inst(f_.memory_properties, "vkGetPhysicalDeviceMemoryProperties") &&
                    load_dev(f_.create_render_pass, "vkCreateRenderPass") &&
                    load_dev(f_.destroy_render_pass, "vkDestroyRenderPass") &&
                    load_dev(f_.create_image_view, "vkCreateImageView") &&
                    load_dev(f_.destroy_image_view, "vkDestroyImageView") &&
                    load_dev(f_.create_framebuffer, "vkCreateFramebuffer") &&
                    load_dev(f_.destroy_framebuffer, "vkDestroyFramebuffer") &&
                    load_dev(f_.create_command_pool, "vkCreateCommandPool") &&
                    load_dev(f_.destroy_command_pool, "vkDestroyCommandPool") &&
                    load_dev(f_.reset_command_pool, "vkResetCommandPool") &&
                    load_dev(f_.allocate_command_buffers, "vkAllocateCommandBuffers") &&
                    load_dev(f_.begin_command_buffer, "vkBeginCommandBuffer") &&
                    load_dev(f_.end_command_buffer, "vkEndCommandBuffer") &&
                    load_dev(f_.cmd_begin_render_pass, "vkCmdBeginRenderPass") &&
                    load_dev(f_.cmd_end_render_pass, "vkCmdEndRenderPass") &&
                    load_dev(f_.cmd_next_subpass, "vkCmdNextSubpass") &&
                    load_dev(f_.create_fence, "vkCreateFence") &&
                    load_dev(f_.destroy_fence, "vkDestroyFence") &&
                    load_dev(f_.wait_for_fences, "vkWaitForFences") &&
                    load_dev(f_.reset_fences, "vkResetFences") &&
                    load_dev(f_.create_semaphore, "vkCreateSemaphore") &&
                    load_dev(f_.destroy_semaphore, "vkDestroySemaphore") &&
                    load_dev(f_.queue_submit, "vkQueueSubmit") &&
                    load_dev(f_.device_wait_idle, "vkDeviceWaitIdle") &&
                    load_dev(f_.create_image, "vkCreateImage") &&
                    load_dev(f_.destroy_image, "vkDestroyImage") &&
                    load_dev(f_.image_requirements, "vkGetImageMemoryRequirements") &&
                    load_dev(f_.bind_image_memory, "vkBindImageMemory") &&
                    load_dev(f_.create_sampler, "vkCreateSampler") &&
                    load_dev(f_.destroy_sampler, "vkDestroySampler") &&
                    load_dev(f_.create_buffer, "vkCreateBuffer") &&
                    load_dev(f_.destroy_buffer, "vkDestroyBuffer") &&
                    load_dev(f_.buffer_requirements, "vkGetBufferMemoryRequirements") &&
                    load_dev(f_.bind_buffer_memory, "vkBindBufferMemory") &&
                    load_dev(f_.allocate_memory, "vkAllocateMemory") &&
                    load_dev(f_.free_memory, "vkFreeMemory") &&
                    load_dev(f_.map_memory, "vkMapMemory") &&
                    load_dev(f_.unmap_memory, "vkUnmapMemory") &&
                    load_dev(f_.flush_memory_ranges, "vkFlushMappedMemoryRanges") &&
                    load_dev(f_.cmd_pipeline_barrier, "vkCmdPipelineBarrier") &&
                    load_dev(f_.cmd_copy_buffer_to_image, "vkCmdCopyBufferToImage") &&
                    load_dev(f_.create_shader_module, "vkCreateShaderModule") &&
                    load_dev(f_.destroy_shader_module, "vkDestroyShaderModule") &&
                    load_dev(f_.create_set_layout, "vkCreateDescriptorSetLayout") &&
                    load_dev(f_.destroy_set_layout, "vkDestroyDescriptorSetLayout") &&
                    load_dev(f_.create_descriptor_pool, "vkCreateDescriptorPool") &&
                    load_dev(f_.destroy_descriptor_pool, "vkDestroyDescriptorPool") &&
                    load_dev(f_.allocate_descriptor_sets, "vkAllocateDescriptorSets") &&
                    load_dev(f_.update_descriptor_sets, "vkUpdateDescriptorSets") &&
                    load_dev(f_.create_pipeline_layout, "vkCreatePipelineLayout") &&
                    load_dev(f_.destroy_pipeline_layout, "vkDestroyPipelineLayout") &&
                    load_dev(f_.create_graphics_pipelines, "vkCreateGraphicsPipelines") &&
                    load_dev(f_.destroy_pipeline, "vkDestroyPipeline") &&
                    load_dev(f_.cmd_bind_pipeline, "vkCmdBindPipeline") &&
                    load_dev(f_.cmd_bind_descriptor_sets, "vkCmdBindDescriptorSets") &&
                    load_dev(f_.cmd_bind_vertex_buffers, "vkCmdBindVertexBuffers") &&
                    load_dev(f_.cmd_bind_index_buffer, "vkCmdBindIndexBuffer") &&
                    load_dev(f_.cmd_push_constants, "vkCmdPushConstants") &&
                    load_dev(f_.cmd_set_viewport, "vkCmdSetViewport") &&
                    load_dev(f_.cmd_set_scissor, "vkCmdSetScissor") &&
                    load_dev(f_.cmd_draw, "vkCmdDraw") &&
                    load_dev(f_.cmd_draw_indexed, "vkCmdDrawIndexed");
    return ok;
}

int VkRenderer::memory_type(uint32_t bits, VkMemoryPropertyFlags flags) const {
    for (uint32_t i = 0; i < memory_.memoryTypeCount; ++i) {
        if ((bits & (1u << i)) && (memory_.memoryTypes[i].propertyFlags & flags) == flags) return int(i);
    }
    return -1;
}

bool VkRenderer::can_draw(uint32_t family) const {
    return family < family_flags_.size() && (family_flags_[family] & VK_QUEUE_GRAPHICS_BIT) != 0;
}

bool VkRenderer::pick_queue(const PresentParams& p, VkQueue& queue, uint32_t& family) const {
    if (can_draw(p.present_queue_family)) {
        queue = p.present_queue;
        family = p.present_queue_family;
        return true;
    }
    if (!p.has_graphics_queue || !p.graphics_queue || !p.lock_queue || !can_draw(p.graphics_queue_family)) {
        return false;
    }
    queue = p.graphics_queue;
    family = p.graphics_queue_family;
    return true;
}

VkRenderer::Mode VkRenderer::pick_mode(VkColorSpaceKHR color_space, bool input_attachment) {
    if (color_space == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT) return Mode::ScRgb;
    if (color_space == VK_COLOR_SPACE_HDR10_ST2084_EXT) return input_attachment ? Mode::Hdr10 : Mode::Hdr10Pq;
    return Mode::Sdr;
}

VkShaderModule VkRenderer::create_shader(const uint32_t* code, size_t bytes) const {
    VkShaderModuleCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    info.codeSize = bytes;
    info.pCode = code;
    VkShaderModule module = VK_NULL_HANDLE;
    return f_.create_shader_module(device_, &info, nullptr, &module) == VK_SUCCESS ? module : VK_NULL_HANDLE;
}

VkRenderPass VkRenderer::make_render_pass(Mode mode) const {
    VkAttachmentDescription attachments[2] = {};
    VkAttachmentDescription& color = attachments[0];
    color.format = format_;
    color.samples = VK_SAMPLE_COUNT_1_BIT;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    color.initialLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    color.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

    VkAttachmentDescription& panel = attachments[1];
    panel.format = VK_FORMAT_R8G8B8A8_UNORM;
    panel.samples = VK_SAMPLE_COUNT_1_BIT;
    panel.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    panel.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    panel.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    panel.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    panel.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    panel.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    const VkImageLayout image_layout =
        (mode == Mode::Hdr10) ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    const VkAttachmentReference image_ref{0, image_layout};
    const VkAttachmentReference panel_ref{1, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    const VkAttachmentReference inputs[2] = {
        {1, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        {0, VK_IMAGE_LAYOUT_GENERAL},
    };

    VkSubpassDescription subpasses[2] = {};
    subpasses[0].pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpasses[0].colorAttachmentCount = 1;
    subpasses[0].pColorAttachments = (mode == Mode::Sdr) ? &image_ref : &panel_ref;

    subpasses[1].pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpasses[1].colorAttachmentCount = 1;
    subpasses[1].pColorAttachments = &image_ref;
    subpasses[1].inputAttachmentCount = (mode == Mode::Hdr10) ? 2u : 1u;
    subpasses[1].pInputAttachments = inputs;

    VkSubpassDependency deps[3] = {};
    deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    deps[0].dstSubpass = (mode == Mode::Sdr) ? 0u : 1u;
    deps[0].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    deps[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    deps[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    if (mode == Mode::Hdr10) {
        deps[0].dstStageMask |= VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        deps[0].dstAccessMask |= VK_ACCESS_INPUT_ATTACHMENT_READ_BIT;
    }

    deps[1].srcSubpass = VK_SUBPASS_EXTERNAL;
    deps[1].dstSubpass = 0;
    deps[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    deps[1].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    deps[1].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

    deps[2].srcSubpass = 0;
    deps[2].dstSubpass = 1;
    deps[2].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    deps[2].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    deps[2].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    deps[2].dstAccessMask = VK_ACCESS_INPUT_ATTACHMENT_READ_BIT;
    deps[2].dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;

    VkRenderPassCreateInfo rp{};
    rp.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    rp.attachmentCount = (mode == Mode::Sdr) ? 1u : 2u;
    rp.pAttachments = attachments;
    rp.subpassCount = (mode == Mode::Sdr) ? 1u : 2u;
    rp.pSubpasses = subpasses;
    rp.dependencyCount = (mode == Mode::Sdr) ? 1u : 3u;
    rp.pDependencies = deps;

    VkRenderPass pass = VK_NULL_HANDLE;
    return f_.create_render_pass(device_, &rp, nullptr, &pass) == VK_SUCCESS ? pass : VK_NULL_HANDLE;
}

bool VkRenderer::make_imgui_pipeline() {
    if (!font_sampler_) {
        VkSamplerCreateInfo sampler{};
        sampler.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        sampler.magFilter = VK_FILTER_LINEAR;
        sampler.minFilter = VK_FILTER_LINEAR;
        sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        sampler.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sampler.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sampler.minLod = 0.0f;
        sampler.maxLod = 0.0f;
        sampler.maxAnisotropy = 1.0f;
        if (f_.create_sampler(device_, &sampler, nullptr, &font_sampler_) != VK_SUCCESS) return false;
    }

    if (!imgui_set_layout_) {
        VkDescriptorSetLayoutBinding binding{};
        binding.binding = 0;
        binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        binding.descriptorCount = 1;
        binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        VkDescriptorSetLayoutCreateInfo set{};
        set.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        set.bindingCount = 1;
        set.pBindings = &binding;
        if (f_.create_set_layout(device_, &set, nullptr, &imgui_set_layout_) != VK_SUCCESS) return false;
    }

    if (!imgui_desc_pool_) {
        VkDescriptorPoolSize pool_size{};
        pool_size.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        pool_size.descriptorCount = 1;
        VkDescriptorPoolCreateInfo pool{};
        pool.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        pool.maxSets = 1;
        pool.poolSizeCount = 1;
        pool.pPoolSizes = &pool_size;
        if (f_.create_descriptor_pool(device_, &pool, nullptr, &imgui_desc_pool_) != VK_SUCCESS) return false;
        VkDescriptorSetAllocateInfo alloc{};
        alloc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        alloc.descriptorPool = imgui_desc_pool_;
        alloc.descriptorSetCount = 1;
        alloc.pSetLayouts = &imgui_set_layout_;
        if (f_.allocate_descriptor_sets(device_, &alloc, &imgui_desc_set_) != VK_SUCCESS) return false;
    }

    if (!imgui_pipeline_layout_) {
        VkPushConstantRange push{};
        push.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
        push.offset = 0;
        push.size = sizeof(ImGuiPushConstants);
        VkPipelineLayoutCreateInfo layout{};
        layout.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        layout.setLayoutCount = 1;
        layout.pSetLayouts = &imgui_set_layout_;
        layout.pushConstantRangeCount = 1;
        layout.pPushConstantRanges = &push;
        if (f_.create_pipeline_layout(device_, &layout, nullptr, &imgui_pipeline_layout_) != VK_SUCCESS) return false;
    }

    const VkShaderModule vs = create_shader(kImguiVkVertSpv, sizeof(kImguiVkVertSpv));
    const VkShaderModule fs = create_shader(kImguiVkFragSpv, sizeof(kImguiVkFragSpv));
    if (!vs || !fs) {
        if (vs) f_.destroy_shader_module(device_, vs, nullptr);
        if (fs) f_.destroy_shader_module(device_, fs, nullptr);
        return false;
    }

    VkPipelineShaderStageCreateInfo stages[2] = {};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vs;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fs;
    stages[1].pName = "main";

    VkVertexInputBindingDescription binding_desc{};
    binding_desc.binding = 0;
    binding_desc.stride = sizeof(G4aShmDrawVert);
    binding_desc.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

    VkVertexInputAttributeDescription attrs[3] = {};
    attrs[0].location = 0;
    attrs[0].binding = 0;
    attrs[0].format = VK_FORMAT_R32G32_SFLOAT;
    attrs[0].offset = offsetof(G4aShmDrawVert, x);
    attrs[1].location = 1;
    attrs[1].binding = 0;
    attrs[1].format = VK_FORMAT_R32G32_SFLOAT;
    attrs[1].offset = offsetof(G4aShmDrawVert, u);
    attrs[2].location = 2;
    attrs[2].binding = 0;
    attrs[2].format = VK_FORMAT_R8G8B8A8_UNORM;
    attrs[2].offset = offsetof(G4aShmDrawVert, col);

    VkPipelineVertexInputStateCreateInfo vertex_input{};
    vertex_input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vertex_input.vertexBindingDescriptionCount = 1;
    vertex_input.pVertexBindingDescriptions = &binding_desc;
    vertex_input.vertexAttributeDescriptionCount = 3;
    vertex_input.pVertexAttributeDescriptions = attrs;

    VkPipelineInputAssemblyStateCreateInfo assembly{};
    assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    VkPipelineViewportStateCreateInfo viewport{};
    viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewport.viewportCount = 1;
    viewport.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo raster{};
    raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    raster.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms{};
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineColorBlendAttachmentState blend{};
    blend.blendEnable = VK_TRUE;
    blend.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    blend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    blend.colorBlendOp = VK_BLEND_OP_ADD;
    blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    blend.alphaBlendOp = VK_BLEND_OP_ADD;
    blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
                           VK_COLOR_COMPONENT_A_BIT;

    VkPipelineColorBlendStateCreateInfo color_blend{};
    color_blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    color_blend.attachmentCount = 1;
    color_blend.pAttachments = &blend;

    VkPipelineDepthStencilStateCreateInfo depth{};
    depth.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;

    const VkDynamicState dyn_states[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dyn{};
    dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dyn.dynamicStateCount = 2;
    dyn.pDynamicStates = dyn_states;

    VkGraphicsPipelineCreateInfo pipe{};
    pipe.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pipe.stageCount = 2;
    pipe.pStages = stages;
    pipe.pVertexInputState = &vertex_input;
    pipe.pInputAssemblyState = &assembly;
    pipe.pViewportState = &viewport;
    pipe.pRasterizationState = &raster;
    pipe.pMultisampleState = &ms;
    pipe.pDepthStencilState = &depth;
    pipe.pColorBlendState = &color_blend;
    pipe.pDynamicState = &dyn;
    pipe.layout = imgui_pipeline_layout_;
    pipe.renderPass = render_pass_;
    pipe.subpass = 0;

    const bool ok =
        f_.create_graphics_pipelines(device_, VK_NULL_HANDLE, 1, &pipe, nullptr, &imgui_pipeline_) == VK_SUCCESS;
    f_.destroy_shader_module(device_, vs, nullptr);
    f_.destroy_shader_module(device_, fs, nullptr);
    return ok;
}

bool VkRenderer::make_composite_pipeline(Mode mode) {
    VkDescriptorSetLayoutBinding bindings[2] = {};
    for (uint32_t i = 0; i < 2; ++i) {
        bindings[i].binding = i;
        bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    VkDescriptorSetLayoutCreateInfo set{};
    set.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    set.bindingCount = (mode == Mode::Hdr10) ? 2u : 1u;
    set.pBindings = bindings;
    if (f_.create_set_layout(device_, &set, nullptr, &composite_set_layout_) != VK_SUCCESS) return false;

    VkPushConstantRange push{};
    push.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    push.offset = 0;
    push.size = sizeof(float);
    VkPipelineLayoutCreateInfo layout{};
    layout.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layout.setLayoutCount = 1;
    layout.pSetLayouts = &composite_set_layout_;
    layout.pushConstantRangeCount = 1;
    layout.pPushConstantRanges = &push;
    if (f_.create_pipeline_layout(device_, &layout, nullptr, &composite_pipeline_layout_) != VK_SUCCESS) return false;

    const VkShaderModule vs = create_shader(kSpirv_vs, sizeof(kSpirv_vs));
    const VkShaderModule ps = (mode == Mode::ScRgb)   ? create_shader(kSpirv_ps_scrgb, sizeof(kSpirv_ps_scrgb))
                              : (mode == Mode::Hdr10) ? create_shader(kSpirv_ps_hdr10, sizeof(kSpirv_ps_hdr10))
                                                      : create_shader(kSpirv_ps_hdr10_pq, sizeof(kSpirv_ps_hdr10_pq));
    if (!vs || !ps) {
        if (vs) f_.destroy_shader_module(device_, vs, nullptr);
        if (ps) f_.destroy_shader_module(device_, ps, nullptr);
        return false;
    }

    VkPipelineShaderStageCreateInfo stages[2] = {};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vs;
    stages[0].pName = "vs";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = ps;
    stages[1].pName = (mode == Mode::ScRgb) ? "ps_scrgb" : (mode == Mode::Hdr10) ? "ps_hdr10" : "ps_hdr10_pq";

    VkPipelineVertexInputStateCreateInfo vertex{};
    vertex.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    VkPipelineInputAssemblyStateCreateInfo assembly{};
    assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport{};
    viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewport.viewportCount = 1;
    viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{};
    raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{};
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineColorBlendAttachmentState blend{};
    blend.blendEnable = (mode == Mode::Hdr10) ? VK_FALSE : VK_TRUE;
    blend.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
    blend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    blend.colorBlendOp = VK_BLEND_OP_ADD;
    blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
    blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    blend.alphaBlendOp = VK_BLEND_OP_ADD;
    blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT;

    VkPipelineColorBlendStateCreateInfo color_blend{};
    color_blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    color_blend.attachmentCount = 1;
    color_blend.pAttachments = &blend;

    const VkDynamicState dyn_states[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dyn{};
    dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dyn.dynamicStateCount = 2;
    dyn.pDynamicStates = dyn_states;

    VkGraphicsPipelineCreateInfo pipe{};
    pipe.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pipe.stageCount = 2;
    pipe.pStages = stages;
    pipe.pVertexInputState = &vertex;
    pipe.pInputAssemblyState = &assembly;
    pipe.pViewportState = &viewport;
    pipe.pRasterizationState = &raster;
    pipe.pMultisampleState = &ms;
    pipe.pColorBlendState = &color_blend;
    pipe.pDynamicState = &dyn;
    pipe.layout = composite_pipeline_layout_;
    pipe.renderPass = render_pass_;
    pipe.subpass = 1;

    const bool ok =
        f_.create_graphics_pipelines(device_, VK_NULL_HANDLE, 1, &pipe, nullptr, &composite_pipeline_) == VK_SUCCESS;
    f_.destroy_shader_module(device_, vs, nullptr);
    f_.destroy_shader_module(device_, ps, nullptr);
    return ok;
}

bool VkRenderer::init(const PresentParams& p) {
    instance_ = p.instance;
    physical_ = p.physical_device;
    device_ = p.device;
    format_ = p.format;
    color_space_ = p.color_space;
    input_attachment_ = p.input_attachment;

    if (!load_functions(p)) return false;
    f_.memory_properties(physical_, &memory_);

    uint32_t family_count = 0;
    f_.queue_family_properties(physical_, &family_count, nullptr);
    std::vector<VkQueueFamilyProperties> props(family_count);
    if (family_count > 0) f_.queue_family_properties(physical_, &family_count, props.data());
    family_flags_.clear();
    family_flags_.reserve(family_count);
    for (const VkQueueFamilyProperties& prop : props) family_flags_.push_back(prop.queueFlags);

    if (!pick_queue(p, queue_, family_)) return false;
    present_family_ = p.present_queue_family;

    mode_ = pick_mode(color_space_, input_attachment_);
    if (mode_ != Mode::Sdr) {
        render_pass_ = make_render_pass(mode_);
        if (!render_pass_ || !make_composite_pipeline(mode_) || !make_imgui_pipeline()) {
            destroy_imgui_pipeline();
            destroy_composite();
            if (render_pass_) f_.destroy_render_pass(device_, render_pass_, nullptr);
            render_pass_ = VK_NULL_HANDLE;
            mode_ = Mode::Sdr;
        }
    }
    if (mode_ == Mode::Sdr) {
        render_pass_ = make_render_pass(Mode::Sdr);
        if (!render_pass_ || !make_imgui_pipeline()) return false;
    }
    return true;
}

bool VkRenderer::make_panel_target(const PresentParams& p) {
    VkImageCreateInfo img{};
    img.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    img.imageType = VK_IMAGE_TYPE_2D;
    img.format = VK_FORMAT_R8G8B8A8_UNORM;
    img.extent = {p.width, p.height, 1};
    img.mipLevels = 1;
    img.arrayLayers = 1;
    img.samples = VK_SAMPLE_COUNT_1_BIT;
    img.tiling = VK_IMAGE_TILING_OPTIMAL;
    img.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT |
                VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT;
    img.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (f_.create_image(device_, &img, nullptr, &panel_image_) != VK_SUCCESS) return false;

    VkMemoryRequirements req{};
    f_.image_requirements(device_, panel_image_, &req);
    int type = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (type < 0) type = memory_type(req.memoryTypeBits, 0);
    if (type < 0) return false;

    VkMemoryAllocateInfo alloc{};
    alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = uint32_t(type);
    if (f_.allocate_memory(device_, &alloc, nullptr, &panel_memory_) != VK_SUCCESS ||
        f_.bind_image_memory(device_, panel_image_, panel_memory_, 0) != VK_SUCCESS) {
        return false;
    }

    VkImageViewCreateInfo view{};
    view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    view.image = panel_image_;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = VK_FORMAT_R8G8B8A8_UNORM;
    view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (f_.create_image_view(device_, &view, nullptr, &panel_view_) != VK_SUCCESS) return false;

    VkDescriptorPoolSize pool_size{};
    pool_size.type = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
    pool_size.descriptorCount = 2u * p.image_count;
    VkDescriptorPoolCreateInfo pool{};
    pool.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pool.maxSets = p.image_count;
    pool.poolSizeCount = 1;
    pool.pPoolSizes = &pool_size;
    return f_.create_descriptor_pool(device_, &pool, nullptr, &composite_desc_pool_) == VK_SUCCESS;
}

bool VkRenderer::make_frame_composite_set(Frame& fr) {
    VkDescriptorSetAllocateInfo alloc{};
    alloc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    alloc.descriptorPool = composite_desc_pool_;
    alloc.descriptorSetCount = 1;
    alloc.pSetLayouts = &composite_set_layout_;
    if (f_.allocate_descriptor_sets(device_, &alloc, &fr.composite_set) != VK_SUCCESS) return false;

    const VkDescriptorImageInfo infos[2] = {
        {VK_NULL_HANDLE, panel_view_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        {VK_NULL_HANDLE, fr.view, VK_IMAGE_LAYOUT_GENERAL},
    };
    VkWriteDescriptorSet writes[2] = {};
    for (uint32_t i = 0; i < 2; ++i) {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = fr.composite_set;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
        writes[i].pImageInfo = &infos[i];
    }
    f_.update_descriptor_sets(device_, (mode_ == Mode::Hdr10) ? 2u : 1u, writes, 0, nullptr);
    return true;
}

bool VkRenderer::make_frames(const PresentParams& p) {
    destroy_frames();
    if (mode_ != Mode::Sdr && !make_panel_target(p)) {
        destroy_frames();
        return false;
    }

    frames_.resize(p.image_count);
    for (uint32_t i = 0; i < p.image_count; ++i) {
        Frame& fr = frames_[i];
        VkImageViewCreateInfo view{};
        view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        view.image = p.images[i];
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = format_;
        view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

        VkCommandPoolCreateInfo pool{};
        pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        pool.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
        pool.queueFamilyIndex = family_;

        VkFenceCreateInfo fence{};
        fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        fence.flags = VK_FENCE_CREATE_SIGNALED_BIT;

        VkSemaphoreCreateInfo sem{};
        sem.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;

        if (f_.create_image_view(device_, &view, nullptr, &fr.view) != VK_SUCCESS ||
            f_.create_command_pool(device_, &pool, nullptr, &fr.pool) != VK_SUCCESS ||
            f_.create_fence(device_, &fence, nullptr, &fr.fence) != VK_SUCCESS ||
            f_.create_semaphore(device_, &sem, nullptr, &fr.done) != VK_SUCCESS) {
            destroy_frames();
            return false;
        }

        const VkImageView views[2] = {fr.view, panel_view_};
        VkFramebufferCreateInfo fb{};
        fb.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        fb.renderPass = render_pass_;
        fb.attachmentCount = (mode_ == Mode::Sdr) ? 1u : 2u;
        fb.pAttachments = views;
        fb.width = p.width;
        fb.height = p.height;
        fb.layers = 1;

        VkCommandBufferAllocateInfo cmd_alloc{};
        cmd_alloc.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        cmd_alloc.commandPool = fr.pool;
        cmd_alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cmd_alloc.commandBufferCount = 1;

        if (f_.create_framebuffer(device_, &fb, nullptr, &fr.framebuffer) != VK_SUCCESS ||
            f_.allocate_command_buffers(device_, &cmd_alloc, &fr.cmd) != VK_SUCCESS ||
            (mode_ != Mode::Sdr && !make_frame_composite_set(fr))) {
            destroy_frames();
            return false;
        }

        if (present_family_ == family_ || p.concurrent) continue;

        VkCommandPoolCreateInfo present_pool = pool;
        present_pool.queueFamilyIndex = present_family_;
        if (f_.create_command_pool(device_, &present_pool, nullptr, &fr.present_pool) != VK_SUCCESS) {
            destroy_frames();
            return false;
        }
        VkCommandBuffer cmds[2] = {};
        VkCommandBufferAllocateInfo present_alloc = cmd_alloc;
        present_alloc.commandPool = fr.present_pool;
        present_alloc.commandBufferCount = 2;
        if (f_.allocate_command_buffers(device_, &present_alloc, cmds) != VK_SUCCESS ||
            f_.create_semaphore(device_, &sem, nullptr, &fr.released) != VK_SUCCESS ||
            f_.create_semaphore(device_, &sem, nullptr, &fr.drawn) != VK_SUCCESS) {
            destroy_frames();
            return false;
        }
        fr.release = cmds[0];
        fr.acquire = cmds[1];
    }

    frames_present_family_ = present_family_;
    swapchain_ = p.swapchain;
    images_.assign(p.images, p.images + p.image_count);
    width_ = p.width;
    height_ = p.height;
    return true;
}

void VkRenderer::destroy_buffer(DynamicBuffer& buf) {
    if (device_ && buf.mapped && buf.memory) f_.unmap_memory(device_, buf.memory);
    if (device_ && buf.buffer) f_.destroy_buffer(device_, buf.buffer, nullptr);
    if (device_ && buf.memory) f_.free_memory(device_, buf.memory, nullptr);
    buf = {};
}

bool VkRenderer::ensure_buffer(DynamicBuffer& buf, VkBufferUsageFlags usage, VkDeviceSize needed) {
    if (needed == 0) return true;
    if (buf.buffer && buf.capacity >= needed && buf.mapped) return true;

    destroy_buffer(buf);
    const VkDeviceSize target = align_up(std::max(needed, std::max(kMinDynamicBytes, buf.capacity * 2u)), 4096u);

    VkBufferCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    info.size = target;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (f_.create_buffer(device_, &info, nullptr, &buf.buffer) != VK_SUCCESS) {
        buf = {};
        return false;
    }

    VkMemoryRequirements req{};
    f_.buffer_requirements(device_, buf.buffer, &req);
    bool coherent = true;
    int type = memory_type(req.memoryTypeBits,
                           VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (type < 0) {
        coherent = false;
        type = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    }
    if (type < 0) {
        destroy_buffer(buf);
        return false;
    }

    VkMemoryAllocateInfo alloc{};
    alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = uint32_t(type);
    if (f_.allocate_memory(device_, &alloc, nullptr, &buf.memory) != VK_SUCCESS ||
        f_.bind_buffer_memory(device_, buf.buffer, buf.memory, 0) != VK_SUCCESS ||
        f_.map_memory(device_, buf.memory, 0, target, 0, &buf.mapped) != VK_SUCCESS || !buf.mapped) {
        destroy_buffer(buf);
        return false;
    }

    buf.capacity = target;
    buf.coherent = coherent;
    return true;
}

bool VkRenderer::flush_buffer(const DynamicBuffer& buf, VkDeviceSize size) {
    if (buf.coherent || size == 0) return true;
    VkMappedMemoryRange range{};
    range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
    range.memory = buf.memory;
    range.offset = 0;
    range.size = VK_WHOLE_SIZE;
    return f_.flush_memory_ranges(device_, 1, &range) == VK_SUCCESS;
}

void VkRenderer::free_staging() {
    if (!device_) return;
    for (const Staging& st : staging_) {
        if (st.buffer) f_.destroy_buffer(device_, st.buffer, nullptr);
        if (st.memory) f_.free_memory(device_, st.memory, nullptr);
    }
    staging_.clear();
}

void VkRenderer::destroy_font() {
    if (device_) {
        if (font_view_) f_.destroy_image_view(device_, font_view_, nullptr);
        if (font_image_) f_.destroy_image(device_, font_image_, nullptr);
        if (font_memory_) f_.free_memory(device_, font_memory_, nullptr);
    }
    font_view_ = VK_NULL_HANDLE;
    font_image_ = VK_NULL_HANDLE;
    font_memory_ = VK_NULL_HANDLE;
    font_w_ = 0;
    font_h_ = 0;
    font_uploaded_ = false;
    has_tex_rev_ = false;
    uploaded_tex_rev_ = 0;
}

void VkRenderer::destroy_frames() {
    if (!device_) return;
    std::vector<VkFence> fences;
    fences.reserve(frames_.size());
    for (const Frame& fr : frames_) {
        if (fr.fence) fences.push_back(fr.fence);
    }
    if (!fences.empty()) {
        f_.wait_for_fences(device_, uint32_t(fences.size()), fences.data(), VK_TRUE, kDestroyWaitNs);
    }
    for (Frame& fr : frames_) {
        destroy_buffer(fr.vtx);
        destroy_buffer(fr.idx);
        if (fr.framebuffer) f_.destroy_framebuffer(device_, fr.framebuffer, nullptr);
        if (fr.view) f_.destroy_image_view(device_, fr.view, nullptr);
        if (fr.pool) f_.destroy_command_pool(device_, fr.pool, nullptr);
        if (fr.fence) f_.destroy_fence(device_, fr.fence, nullptr);
        if (fr.done) f_.destroy_semaphore(device_, fr.done, nullptr);
        if (fr.present_pool) f_.destroy_command_pool(device_, fr.present_pool, nullptr);
        if (fr.released) f_.destroy_semaphore(device_, fr.released, nullptr);
        if (fr.drawn) f_.destroy_semaphore(device_, fr.drawn, nullptr);
    }
    frames_.clear();
    images_.clear();
    swapchain_ = VK_NULL_HANDLE;
    frames_present_family_ = UINT32_MAX;

    if (composite_desc_pool_) f_.destroy_descriptor_pool(device_, composite_desc_pool_, nullptr);
    if (panel_view_) f_.destroy_image_view(device_, panel_view_, nullptr);
    if (panel_image_) f_.destroy_image(device_, panel_image_, nullptr);
    if (panel_memory_) f_.free_memory(device_, panel_memory_, nullptr);
    composite_desc_pool_ = VK_NULL_HANDLE;
    panel_view_ = VK_NULL_HANDLE;
    panel_image_ = VK_NULL_HANDLE;
    panel_memory_ = VK_NULL_HANDLE;
}

void VkRenderer::destroy_composite() {
    if (!device_) return;
    if (composite_pipeline_) f_.destroy_pipeline(device_, composite_pipeline_, nullptr);
    if (composite_pipeline_layout_) f_.destroy_pipeline_layout(device_, composite_pipeline_layout_, nullptr);
    if (composite_set_layout_) f_.destroy_set_layout(device_, composite_set_layout_, nullptr);
    composite_pipeline_ = VK_NULL_HANDLE;
    composite_pipeline_layout_ = VK_NULL_HANDLE;
    composite_set_layout_ = VK_NULL_HANDLE;
}

void VkRenderer::destroy_imgui_pipeline() {
    if (!device_) return;
    if (imgui_pipeline_) f_.destroy_pipeline(device_, imgui_pipeline_, nullptr);
    if (imgui_pipeline_layout_) f_.destroy_pipeline_layout(device_, imgui_pipeline_layout_, nullptr);
    if (imgui_desc_pool_) f_.destroy_descriptor_pool(device_, imgui_desc_pool_, nullptr);
    if (imgui_set_layout_) f_.destroy_set_layout(device_, imgui_set_layout_, nullptr);
    if (font_sampler_) f_.destroy_sampler(device_, font_sampler_, nullptr);
    imgui_pipeline_ = VK_NULL_HANDLE;
    imgui_pipeline_layout_ = VK_NULL_HANDLE;
    imgui_desc_pool_ = VK_NULL_HANDLE;
    imgui_desc_set_ = VK_NULL_HANDLE;
    imgui_set_layout_ = VK_NULL_HANDLE;
    font_sampler_ = VK_NULL_HANDLE;
}

void VkRenderer::shutdown(bool in_present) {
    if (device_) {
        destroy_frames();
        if (!in_present && f_.device_wait_idle) f_.device_wait_idle(device_);
        free_staging();
        destroy_font();
        destroy_imgui_pipeline();
        destroy_composite();
        if (render_pass_) f_.destroy_render_pass(device_, render_pass_, nullptr);
    }
    render_pass_ = VK_NULL_HANDLE;
    instance_ = VK_NULL_HANDLE;
    physical_ = VK_NULL_HANDLE;
    device_ = VK_NULL_HANDLE;
    queue_ = VK_NULL_HANDLE;
    family_ = 0;
    present_family_ = 0;
    family_flags_.clear();
    format_ = VK_FORMAT_UNDEFINED;
    color_space_ = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    input_attachment_ = false;
    mode_ = Mode::Sdr;
    width_ = 0;
    height_ = 0;
}

bool VkRenderer::snapshot_frame(const G4aShmRegion* shm) {
    const uint64_t latest_seq = g4a_shm::load_acquire(&shm->header.frame_seq);
    if (has_frame_ && latest_seq == last_frame_seq_) return !cmds_.empty();

    for (int attempt = 0; attempt < 3; ++attempt) {
        const uint64_t seq1 = g4a_shm::load_acquire(&shm->header.frame_seq);
        const uint32_t slot = g4a_shm::load_acquire(&shm->header.active_slot) & 1u;
        const G4aShmFrame& src = shm->frames[slot];

        const float dp0 = src.display_pos[0];
        const float dp1 = src.display_pos[1];
        const float ds0 = src.display_size[0];
        const float ds1 = src.display_size[1];
        const float fs0 = src.fb_scale[0];
        const float fs1 = src.fb_scale[1];

        const uint32_t cmd_count = std::min(src.cmd_count, G4A_SHM_MAX_CMDS);
        const uint32_t vtx_count = std::min(src.vtx_count, G4A_SHM_MAX_VERTS);
        const uint32_t idx_count = std::min(src.idx_count, G4A_SHM_MAX_INDICES);

        raw_cmds_.resize(cmd_count);
        verts_.resize(vtx_count);
        indices_.resize(idx_count);

        if (cmd_count > 0) std::memcpy(raw_cmds_.data(), src.cmds, size_t(cmd_count) * sizeof(G4aShmDrawCmd));
        if (vtx_count > 0) std::memcpy(verts_.data(), src.verts, size_t(vtx_count) * sizeof(G4aShmDrawVert));
        if (idx_count > 0) std::memcpy(indices_.data(), src.indices, size_t(idx_count) * sizeof(uint16_t));

        g4a_shm::fence_acquire();
        const uint64_t seq2 = g4a_shm::load_acquire(&shm->header.frame_seq);
        if (seq1 != seq2) continue;

        if (!std::isfinite(dp0) || !std::isfinite(dp1) || !std::isfinite(ds0) || !std::isfinite(ds1) ||
            !std::isfinite(fs0) || !std::isfinite(fs1) || ds0 <= 0.0f || ds1 <= 0.0f || fs0 <= 0.0f || fs1 <= 0.0f) {
            cmds_.clear();
            has_frame_ = true;
            last_frame_seq_ = seq1;
            return false;
        }

        cmds_.clear();
        cmds_.reserve(cmd_count);
        for (const G4aShmDrawCmd& c : raw_cmds_) {
            if (c.elem_count == 0) continue;
            if (c.idx_offset > idx_count || c.elem_count > idx_count - c.idx_offset) continue;
            if (c.vtx_offset >= vtx_count) continue;
            if (!std::isfinite(c.clip_rect[0]) || !std::isfinite(c.clip_rect[1]) ||
                !std::isfinite(c.clip_rect[2]) || !std::isfinite(c.clip_rect[3])) {
                continue;
            }
            uint32_t max_idx = 0;
            for (uint32_t k = 0; k < c.elem_count; ++k) {
                const uint32_t idx = indices_[c.idx_offset + k];
                if (idx > max_idx) max_idx = idx;
            }
            if (uint64_t(max_idx) + uint64_t(c.vtx_offset) >= uint64_t(vtx_count)) continue;
            cmds_.push_back(c);
        }

        display_pos_[0] = dp0;
        display_pos_[1] = dp1;
        display_size_[0] = ds0;
        display_size_[1] = ds1;
        fb_scale_[0] = fs0;
        fb_scale_[1] = fs1;
        last_frame_seq_ = seq1;
        has_frame_ = true;
        return !cmds_.empty() && !verts_.empty() && !indices_.empty();
    }

    return has_frame_ && !cmds_.empty() && !verts_.empty() && !indices_.empty();
}

bool VkRenderer::update_font_texture(const G4aShmRegion* shm, VkCommandBuffer cmd) {
    const uint32_t rev = g4a_shm::load_acquire(&shm->header.tex_revision);
    if (has_tex_rev_ && rev == uploaded_tex_rev_ && font_uploaded_) return true;

    const uint32_t w = g4a_shm::load_relaxed(&shm->header.tex_width);
    const uint32_t h = g4a_shm::load_relaxed(&shm->header.tex_height);
    const uint32_t bytes = g4a_shm::load_relaxed(&shm->header.tex_bytes);
    const uint32_t dx = g4a_shm::load_relaxed(&shm->header.tex_dirty_x);
    const uint32_t dy = g4a_shm::load_relaxed(&shm->header.tex_dirty_y);
    const uint32_t dw = g4a_shm::load_relaxed(&shm->header.tex_dirty_w);
    const uint32_t dh = g4a_shm::load_relaxed(&shm->header.tex_dirty_h);

    if (w == 0 || h == 0 || w > G4A_SHM_MAX_TEX_W || h > G4A_SHM_MAX_TEX_H) {
        return font_uploaded_;
    }
    const uint64_t full_bytes = uint64_t(w) * uint64_t(h) * 4u;
    if (full_bytes > G4A_SHM_TEX_BYTES || (bytes != 0 && bytes < full_bytes)) {
        return font_uploaded_;
    }

    const bool recreate = (!font_image_ || !font_view_ || w != font_w_ || h != font_h_);
    if (recreate) {
        destroy_font();

        VkImageCreateInfo img{};
        img.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        img.imageType = VK_IMAGE_TYPE_2D;
        img.format = VK_FORMAT_R8G8B8A8_UNORM;
        img.extent = {w, h, 1};
        img.mipLevels = 1;
        img.arrayLayers = 1;
        img.samples = VK_SAMPLE_COUNT_1_BIT;
        img.tiling = VK_IMAGE_TILING_OPTIMAL;
        img.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        img.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (f_.create_image(device_, &img, nullptr, &font_image_) != VK_SUCCESS) {
            destroy_font();
            return false;
        }

        VkMemoryRequirements req{};
        f_.image_requirements(device_, font_image_, &req);
        int type = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (type < 0) type = memory_type(req.memoryTypeBits, 0);
        if (type < 0) {
            destroy_font();
            return false;
        }

        VkMemoryAllocateInfo alloc{};
        alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        alloc.allocationSize = req.size;
        alloc.memoryTypeIndex = uint32_t(type);
        if (f_.allocate_memory(device_, &alloc, nullptr, &font_memory_) != VK_SUCCESS ||
            f_.bind_image_memory(device_, font_image_, font_memory_, 0) != VK_SUCCESS) {
            destroy_font();
            return false;
        }

        VkImageViewCreateInfo view{};
        view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        view.image = font_image_;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = VK_FORMAT_R8G8B8A8_UNORM;
        view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        if (f_.create_image_view(device_, &view, nullptr, &font_view_) != VK_SUCCESS) {
            destroy_font();
            return false;
        }

        VkDescriptorImageInfo img_info{};
        img_info.sampler = font_sampler_;
        img_info.imageView = font_view_;
        img_info.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        VkWriteDescriptorSet write{};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = imgui_desc_set_;
        write.dstBinding = 0;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.pImageInfo = &img_info;
        f_.update_descriptor_sets(device_, 1, &write, 0, nullptr);

        font_w_ = w;
        font_h_ = h;
        font_uploaded_ = false;
    }

    const bool use_dirty = !recreate && font_uploaded_ && dw > 0 && dh > 0 && uint64_t(dx) + dw <= w &&
                           uint64_t(dy) + dh <= h;
    const uint32_t up_x = use_dirty ? dx : 0u;
    const uint32_t up_y = use_dirty ? dy : 0u;
    const uint32_t up_w = use_dirty ? dw : w;
    const uint32_t up_h = use_dirty ? dh : h;
    const VkDeviceSize upload_bytes = VkDeviceSize(up_w) * VkDeviceSize(up_h) * 4u;

    Staging st{};
    VkBufferCreateInfo buf_info{};
    buf_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    buf_info.size = upload_bytes;
    buf_info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    if (f_.create_buffer(device_, &buf_info, nullptr, &st.buffer) != VK_SUCCESS) return font_uploaded_;
    staging_.push_back(st);
    Staging& staged = staging_.back();

    VkMemoryRequirements req{};
    f_.buffer_requirements(device_, staged.buffer, &req);
    bool coherent = true;
    int type = memory_type(req.memoryTypeBits,
                           VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (type < 0) {
        coherent = false;
        type = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    }
    VkMemoryAllocateInfo alloc{};
    alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = uint32_t(type);
    void* mapped = nullptr;
    if (type < 0 || f_.allocate_memory(device_, &alloc, nullptr, &staged.memory) != VK_SUCCESS ||
        f_.bind_buffer_memory(device_, staged.buffer, staged.memory, 0) != VK_SUCCESS ||
        f_.map_memory(device_, staged.memory, 0, upload_bytes, 0, &mapped) != VK_SUCCESS || !mapped) {
        return font_uploaded_;
    }

    if (!use_dirty) {
        std::memcpy(mapped, shm->tex_rgba, size_t(upload_bytes));
    } else {
        auto* dst_bytes = static_cast<uint8_t*>(mapped);
        const size_t row_bytes = size_t(up_w) * 4u;
        const size_t src_stride = size_t(w) * 4u;
        for (uint32_t row = 0; row < up_h; ++row) {
            const size_t src_off = size_t(up_y + row) * src_stride + size_t(up_x) * 4u;
            std::memcpy(dst_bytes + size_t(row) * row_bytes, shm->tex_rgba + src_off, row_bytes);
        }
    }
    if (!coherent) {
        VkMappedMemoryRange range{};
        range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
        range.memory = staged.memory;
        range.offset = 0;
        range.size = VK_WHOLE_SIZE;
        f_.flush_memory_ranges(device_, 1, &range);
    }
    f_.unmap_memory(device_, staged.memory);

    VkImageMemoryBarrier to_copy{};
    to_copy.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    to_copy.srcAccessMask = font_uploaded_ ? VK_ACCESS_SHADER_READ_BIT : 0;
    to_copy.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    to_copy.oldLayout =
        font_uploaded_ ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
    to_copy.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    to_copy.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_copy.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_copy.image = font_image_;
    to_copy.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    f_.cmd_pipeline_barrier(cmd, VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                            VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &to_copy);

    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageOffset = {int32_t(up_x), int32_t(up_y), 0};
    region.imageExtent = {up_w, up_h, 1};
    f_.cmd_copy_buffer_to_image(cmd, staged.buffer, font_image_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

    VkImageMemoryBarrier to_read = to_copy;
    to_read.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    to_read.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    to_read.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    to_read.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    f_.cmd_pipeline_barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr,
                            0, nullptr, 1, &to_read);

    font_uploaded_ = true;
    const uint32_t rev_after = g4a_shm::load_acquire(&shm->header.tex_revision);
    if (rev_after == rev) {
        uploaded_tex_rev_ = rev;
        has_tex_rev_ = true;
    } else {
        has_tex_rev_ = false;
    }
    return true;
}

void VkRenderer::ownership(VkCommandBuffer cmd, VkImage image, uint32_t from, uint32_t to,
                           VkPipelineStageFlags src_stage, VkAccessFlags src_access, VkPipelineStageFlags dst_stage,
                           VkAccessFlags dst_access) const {
    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.srcAccessMask = src_access;
    barrier.dstAccessMask = dst_access;
    barrier.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    barrier.srcQueueFamilyIndex = from;
    barrier.dstQueueFamilyIndex = to;
    barrier.image = image;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    f_.cmd_pipeline_barrier(cmd, src_stage, dst_stage, 0, 0, nullptr, 0, nullptr, 1, &barrier);
}

bool VkRenderer::present(PresentParams& p, const G4aShmRegion* shm) {
    std::lock_guard<std::mutex> lock(mutex_);
    p.signal_semaphore = VK_NULL_HANDLE;
    if (!shm || !p.device || !p.images || p.image_count == 0 || p.image_index >= p.image_count || p.width == 0 ||
        p.height == 0) {
        return false;
    }

    if (p.device != device_ || p.format != format_ || p.color_space != color_space_ ||
        p.input_attachment != input_attachment_) {
        if (device_) shutdown(true);
        if (failed_) return false;
        if (!init(p)) {
            failed_ = true;
            shutdown(true);
            return false;
        }
    }

    VkQueue draw_queue = VK_NULL_HANDLE;
    uint32_t draw_family = 0;
    if (!pick_queue(p, draw_queue, draw_family)) return false;

    if (draw_queue != queue_ || draw_family != family_ || p.present_queue_family != present_family_) {
        if (p.present_queue_family != present_family_) destroy_frames();
        if (draw_family != family_) {
            destroy_frames();
            free_staging();
            destroy_font();
        }
        queue_ = draw_queue;
        family_ = draw_family;
        present_family_ = p.present_queue_family;
    }

    if (p.swapchain != swapchain_ || p.width != width_ || p.height != height_ || frames_.size() != p.image_count ||
        !std::equal(images_.begin(), images_.end(), p.images) || frames_present_family_ != present_family_) {
        if (!make_frames(p)) return false;
    }

    if (!snapshot_frame(shm)) return false;

    // Wait for every earlier overlay submission before reusing command buffers, staging buffers, or font image.
    std::vector<VkFence> fences;
    fences.reserve(frames_.size());
    for (const Frame& other : frames_) {
        if (other.fence) fences.push_back(other.fence);
    }
    if (fences.size() != frames_.size() ||
        f_.wait_for_fences(device_, uint32_t(fences.size()), fences.data(), VK_TRUE, kFenceWaitNs) != VK_SUCCESS) {
        return false;
    }

    free_staging();

    Frame& fr = frames_[p.image_index];
    const VkDeviceSize vtx_bytes = VkDeviceSize(verts_.size()) * sizeof(G4aShmDrawVert);
    const VkDeviceSize idx_bytes = VkDeviceSize(indices_.size()) * sizeof(uint16_t);
    if (!ensure_buffer(fr.vtx, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, vtx_bytes) ||
        !ensure_buffer(fr.idx, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, idx_bytes)) {
        return false;
    }
    std::memcpy(fr.vtx.mapped, verts_.data(), size_t(vtx_bytes));
    std::memcpy(fr.idx.mapped, indices_.data(), size_t(idx_bytes));
    if (!flush_buffer(fr.vtx, vtx_bytes) || !flush_buffer(fr.idx, idx_bytes)) return false;

    f_.reset_fences(device_, 1, &fr.fence);
    f_.reset_command_pool(device_, fr.pool, 0);

    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;

    const VkImage image = p.images[p.image_index];
    const bool transfer = (present_family_ != family_) && !p.concurrent && fr.release && fr.acquire;
    const VkPipelineStageFlags draw_stages =
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
        ((mode_ == Mode::Hdr10) ? VkPipelineStageFlags(VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT) : VkPipelineStageFlags(0));

    if (f_.begin_command_buffer(fr.cmd, &begin) != VK_SUCCESS) return false;

    if (transfer) {
        ownership(fr.cmd, image, present_family_, family_, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0, draw_stages,
                  VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                      ((mode_ == Mode::Hdr10) ? VkAccessFlags(VK_ACCESS_INPUT_ATTACHMENT_READ_BIT) : VkAccessFlags(0)));
    }

    const bool has_font = update_font_texture(shm, fr.cmd);
    if (!has_font) {
        f_.end_command_buffer(fr.cmd);
        // Recreate fence signaled since we won't submit.
        f_.destroy_fence(device_, fr.fence, nullptr);
        VkFenceCreateInfo fence{};
        fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        fence.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        if (f_.create_fence(device_, &fence, nullptr, &fr.fence) != VK_SUCCESS) fr.fence = VK_NULL_HANDLE;
        return false;
    }

    VkRenderPassBeginInfo rp{};
    rp.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rp.renderPass = render_pass_;
    rp.framebuffer = fr.framebuffer;
    rp.renderArea.extent = {p.width, p.height};
    const VkClearValue clear[2] = {};
    rp.clearValueCount = (mode_ == Mode::Sdr) ? 0u : 2u;
    rp.pClearValues = clear;

    f_.cmd_begin_render_pass(fr.cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);

    f_.cmd_bind_pipeline(fr.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, imgui_pipeline_);
    f_.cmd_bind_descriptor_sets(fr.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, imgui_pipeline_layout_, 0, 1,
                                &imgui_desc_set_, 0, nullptr);
    const VkDeviceSize zero_offset = 0;
    f_.cmd_bind_vertex_buffers(fr.cmd, 0, 1, &fr.vtx.buffer, &zero_offset);
    f_.cmd_bind_index_buffer(fr.cmd, fr.idx.buffer, 0, VK_INDEX_TYPE_UINT16);

    const VkViewport viewport{0.0f, 0.0f, float(p.width), float(p.height), 0.0f, 1.0f};
    f_.cmd_set_viewport(fr.cmd, 0, 1, &viewport);

    ImGuiPushConstants pc{};
    pc.scale[0] = 2.0f / display_size_[0];
    pc.scale[1] = 2.0f / display_size_[1];
    pc.translate[0] = -1.0f - display_pos_[0] * pc.scale[0];
    pc.translate[1] = -1.0f - display_pos_[1] * pc.scale[1];
    f_.cmd_push_constants(fr.cmd, imgui_pipeline_layout_, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(pc), &pc);

    const float fb_w = float(p.width);
    const float fb_h = float(p.height);
    for (const G4aShmDrawCmd& c : cmds_) {
        float min_x = (c.clip_rect[0] - display_pos_[0]) * fb_scale_[0];
        float min_y = (c.clip_rect[1] - display_pos_[1]) * fb_scale_[1];
        float max_x = (c.clip_rect[2] - display_pos_[0]) * fb_scale_[0];
        float max_y = (c.clip_rect[3] - display_pos_[1]) * fb_scale_[1];

        min_x = std::clamp(min_x, 0.0f, fb_w);
        min_y = std::clamp(min_y, 0.0f, fb_h);
        max_x = std::clamp(max_x, 0.0f, fb_w);
        max_y = std::clamp(max_y, 0.0f, fb_h);
        if (max_x <= min_x || max_y <= min_y) continue;

        VkRect2D scissor{};
        scissor.offset.x = int32_t(min_x);
        scissor.offset.y = int32_t(min_y);
        scissor.extent.width = uint32_t(max_x - min_x);
        scissor.extent.height = uint32_t(max_y - min_y);
        if (scissor.extent.width == 0 || scissor.extent.height == 0) continue;

        f_.cmd_set_scissor(fr.cmd, 0, 1, &scissor);
        f_.cmd_draw_indexed(fr.cmd, c.elem_count, 1, c.idx_offset, int32_t(c.vtx_offset), 0);
    }

    if (mode_ != Mode::Sdr) {
        f_.cmd_next_subpass(fr.cmd, VK_SUBPASS_CONTENTS_INLINE);
        f_.cmd_bind_pipeline(fr.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, composite_pipeline_);
        const VkRect2D full_scissor{{0, 0}, {p.width, p.height}};
        f_.cmd_set_viewport(fr.cmd, 0, 1, &viewport);
        f_.cmd_set_scissor(fr.cmd, 0, 1, &full_scissor);
        f_.cmd_bind_descriptor_sets(fr.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, composite_pipeline_layout_, 0, 1,
                                    &fr.composite_set, 0, nullptr);
        const float white = (mode_ == Mode::ScRgb) ? (kWhiteNits / 80.0f) : (kWhiteNits / 10000.0f);
        f_.cmd_push_constants(fr.cmd, composite_pipeline_layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(white),
                              &white);
        f_.cmd_draw(fr.cmd, 3, 1, 0, 0);
    }

    f_.cmd_end_render_pass(fr.cmd);

    if (transfer) {
        ownership(fr.cmd, image, family_, present_family_, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0);
    }
    if (f_.end_command_buffer(fr.cmd) != VK_SUCCESS) {
        f_.destroy_fence(device_, fr.fence, nullptr);
        VkFenceCreateInfo fence{};
        fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        fence.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        if (f_.create_fence(device_, &fence, nullptr, &fr.fence) != VK_SUCCESS) fr.fence = VK_NULL_HANDLE;
        return false;
    }

    const bool own_queue = (queue_ == p.present_queue);
    std::vector<VkPipelineStageFlags> wait_stages(
        p.wait_semaphore_count,
        (own_queue || !transfer) ? draw_stages : VkPipelineStageFlags(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT));
    const VkPipelineStageFlags all_stages = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;

    if (transfer) {
        f_.reset_command_pool(device_, fr.present_pool, 0);
        f_.begin_command_buffer(fr.release, &begin);
        ownership(fr.release, image, present_family_, family_, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                  VK_ACCESS_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0);
        f_.end_command_buffer(fr.release);

        f_.begin_command_buffer(fr.acquire, &begin);
        ownership(fr.acquire, image, family_, present_family_, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0,
                  VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0);
        f_.end_command_buffer(fr.acquire);
    }

    VkSubmitInfo release{};
    release.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    release.waitSemaphoreCount = p.wait_semaphore_count;
    release.pWaitSemaphores = p.wait_semaphores;
    release.pWaitDstStageMask = wait_stages.data();
    release.commandBufferCount = 1;
    release.pCommandBuffers = &fr.release;
    release.signalSemaphoreCount = 1;
    release.pSignalSemaphores = &fr.released;

    VkSubmitInfo draw{};
    draw.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    if (transfer) {
        draw.waitSemaphoreCount = 1;
        draw.pWaitSemaphores = &fr.released;
        draw.pWaitDstStageMask = &draw_stages;
    } else {
        draw.waitSemaphoreCount = p.wait_semaphore_count;
        draw.pWaitSemaphores = p.wait_semaphores;
        draw.pWaitDstStageMask = wait_stages.data();
    }
    draw.commandBufferCount = 1;
    draw.pCommandBuffers = &fr.cmd;
    draw.signalSemaphoreCount = 1;
    draw.pSignalSemaphores = transfer ? &fr.drawn : &fr.done;

    VkSubmitInfo acquire{};
    acquire.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    acquire.waitSemaphoreCount = 1;
    acquire.pWaitSemaphores = &fr.drawn;
    acquire.pWaitDstStageMask = &all_stages;
    acquire.commandBufferCount = 1;
    acquire.pCommandBuffers = &fr.acquire;
    acquire.signalSemaphoreCount = 1;
    acquire.pSignalSemaphores = &fr.done;

    auto submit_draw = [&](VkFence fence) -> VkResult {
        if (!own_queue && p.lock_queue) p.lock_queue(p.lock_user, queue_, true);
        const VkResult r = f_.queue_submit(queue_, 1, &draw, fence);
        if (!own_queue && p.lock_queue) p.lock_queue(p.lock_user, queue_, false);
        return r;
    };

    bool failed = false;
    if (!transfer) {
        if (submit_draw(fr.fence) != VK_SUCCESS) failed = true;
    } else if (f_.queue_submit(p.present_queue, 1, &release, VK_NULL_HANDLE) != VK_SUCCESS) {
        failed = true;
    } else if (submit_draw(VK_NULL_HANDLE) != VK_SUCCESS) {
        failed = true;
        p.signal_semaphore = fr.released;
    } else if (f_.queue_submit(p.present_queue, 1, &acquire, fr.fence) != VK_SUCCESS) {
        failed = true;
        p.signal_semaphore = fr.drawn;
    }

    if (failed) {
        f_.destroy_fence(device_, fr.fence, nullptr);
        VkFenceCreateInfo fence{};
        fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        fence.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        if (f_.create_fence(device_, &fence, nullptr, &fr.fence) != VK_SUCCESS) fr.fence = VK_NULL_HANDLE;
        return p.signal_semaphore != VK_NULL_HANDLE;
    }

    p.signal_semaphore = fr.done;
    return true;
}

void VkRenderer::on_swapchain_destroyed(VkSwapchainKHR swapchain) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (swapchain && swapchain == swapchain_) destroy_frames();
}

void VkRenderer::on_device_destroyed() {
    std::lock_guard<std::mutex> lock(mutex_);
    shutdown(false);
    failed_ = false;
}

}  // namespace g4a_vk
