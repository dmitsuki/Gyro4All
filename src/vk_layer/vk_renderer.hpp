// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 gfgerard and the Gyro4All contributors
// Additional permissions under GNU GPL version 3 section 7: see COPYING.md

#pragma once

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>

#include <cstdint>
#include <mutex>
#include <vector>

#include "overlay_shm.h"

namespace g4a_vk {

struct PresentParams {
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical_device = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    PFN_vkGetInstanceProcAddr get_instance_proc_addr = nullptr;
    PFN_vkGetDeviceProcAddr get_device_proc_addr = nullptr;

    VkQueue present_queue = VK_NULL_HANDLE;
    uint32_t present_queue_family = 0;
    VkQueue graphics_queue = VK_NULL_HANDLE;
    uint32_t graphics_queue_family = 0;
    bool has_graphics_queue = false;
    void (*lock_queue)(void* user, VkQueue queue, bool lock) = nullptr;
    void* lock_user = nullptr;

    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    const VkImage* images = nullptr;
    uint32_t image_count = 0;
    uint32_t image_index = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkColorSpaceKHR color_space = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    bool concurrent = false;
    bool input_attachment = false;

    const VkSemaphore* wait_semaphores = nullptr;
    uint32_t wait_semaphore_count = 0;

    VkSemaphore signal_semaphore = VK_NULL_HANDLE;  // out
};

class VkRenderer {
public:
    VkRenderer() = default;
    ~VkRenderer();

    VkRenderer(const VkRenderer&) = delete;
    VkRenderer& operator=(const VkRenderer&) = delete;

    // Draws the current SHM overlay frame onto the swapchain image.
    // Returns true if p.signal_semaphore was populated and should be waited on by vkQueuePresentKHR.
    bool present(PresentParams& p, const G4aShmRegion* shm);

    void on_swapchain_destroyed(VkSwapchainKHR swapchain);
    void on_device_destroyed();

private:
    enum class Mode { Sdr, ScRgb, Hdr10, Hdr10Pq };

    struct Fns {
        PFN_vkGetInstanceProcAddr get_instance_proc = nullptr;
        PFN_vkGetDeviceProcAddr get_device_proc = nullptr;
        PFN_vkGetPhysicalDeviceQueueFamilyProperties queue_family_properties = nullptr;
        PFN_vkGetPhysicalDeviceMemoryProperties memory_properties = nullptr;

        PFN_vkCreateRenderPass create_render_pass = nullptr;
        PFN_vkDestroyRenderPass destroy_render_pass = nullptr;
        PFN_vkCreateImageView create_image_view = nullptr;
        PFN_vkDestroyImageView destroy_image_view = nullptr;
        PFN_vkCreateFramebuffer create_framebuffer = nullptr;
        PFN_vkDestroyFramebuffer destroy_framebuffer = nullptr;
        PFN_vkCreateCommandPool create_command_pool = nullptr;
        PFN_vkDestroyCommandPool destroy_command_pool = nullptr;
        PFN_vkResetCommandPool reset_command_pool = nullptr;
        PFN_vkAllocateCommandBuffers allocate_command_buffers = nullptr;
        PFN_vkBeginCommandBuffer begin_command_buffer = nullptr;
        PFN_vkEndCommandBuffer end_command_buffer = nullptr;
        PFN_vkCmdBeginRenderPass cmd_begin_render_pass = nullptr;
        PFN_vkCmdEndRenderPass cmd_end_render_pass = nullptr;
        PFN_vkCmdNextSubpass cmd_next_subpass = nullptr;
        PFN_vkCreateFence create_fence = nullptr;
        PFN_vkDestroyFence destroy_fence = nullptr;
        PFN_vkWaitForFences wait_for_fences = nullptr;
        PFN_vkResetFences reset_fences = nullptr;
        PFN_vkCreateSemaphore create_semaphore = nullptr;
        PFN_vkDestroySemaphore destroy_semaphore = nullptr;
        PFN_vkQueueSubmit queue_submit = nullptr;
        PFN_vkDeviceWaitIdle device_wait_idle = nullptr;

        PFN_vkCreateImage create_image = nullptr;
        PFN_vkDestroyImage destroy_image = nullptr;
        PFN_vkGetImageMemoryRequirements image_requirements = nullptr;
        PFN_vkBindImageMemory bind_image_memory = nullptr;
        PFN_vkCreateSampler create_sampler = nullptr;
        PFN_vkDestroySampler destroy_sampler = nullptr;

        PFN_vkCreateBuffer create_buffer = nullptr;
        PFN_vkDestroyBuffer destroy_buffer = nullptr;
        PFN_vkGetBufferMemoryRequirements buffer_requirements = nullptr;
        PFN_vkBindBufferMemory bind_buffer_memory = nullptr;
        PFN_vkAllocateMemory allocate_memory = nullptr;
        PFN_vkFreeMemory free_memory = nullptr;
        PFN_vkMapMemory map_memory = nullptr;
        PFN_vkUnmapMemory unmap_memory = nullptr;
        PFN_vkFlushMappedMemoryRanges flush_memory_ranges = nullptr;

        PFN_vkCmdPipelineBarrier cmd_pipeline_barrier = nullptr;
        PFN_vkCmdCopyBufferToImage cmd_copy_buffer_to_image = nullptr;

        PFN_vkCreateShaderModule create_shader_module = nullptr;
        PFN_vkDestroyShaderModule destroy_shader_module = nullptr;
        PFN_vkCreateDescriptorSetLayout create_set_layout = nullptr;
        PFN_vkDestroyDescriptorSetLayout destroy_set_layout = nullptr;
        PFN_vkCreateDescriptorPool create_descriptor_pool = nullptr;
        PFN_vkDestroyDescriptorPool destroy_descriptor_pool = nullptr;
        PFN_vkAllocateDescriptorSets allocate_descriptor_sets = nullptr;
        PFN_vkUpdateDescriptorSets update_descriptor_sets = nullptr;
        PFN_vkCreatePipelineLayout create_pipeline_layout = nullptr;
        PFN_vkDestroyPipelineLayout destroy_pipeline_layout = nullptr;
        PFN_vkCreateGraphicsPipelines create_graphics_pipelines = nullptr;
        PFN_vkDestroyPipeline destroy_pipeline = nullptr;

        PFN_vkCmdBindPipeline cmd_bind_pipeline = nullptr;
        PFN_vkCmdBindDescriptorSets cmd_bind_descriptor_sets = nullptr;
        PFN_vkCmdBindVertexBuffers cmd_bind_vertex_buffers = nullptr;
        PFN_vkCmdBindIndexBuffer cmd_bind_index_buffer = nullptr;
        PFN_vkCmdPushConstants cmd_push_constants = nullptr;
        PFN_vkCmdSetViewport cmd_set_viewport = nullptr;
        PFN_vkCmdSetScissor cmd_set_scissor = nullptr;
        PFN_vkCmdDraw cmd_draw = nullptr;
        PFN_vkCmdDrawIndexed cmd_draw_indexed = nullptr;
    };

    struct Staging {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
    };

    struct DynamicBuffer {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        void* mapped = nullptr;
        VkDeviceSize capacity = 0;
        bool coherent = false;
    };

    struct Frame {
        VkImageView view = VK_NULL_HANDLE;
        VkFramebuffer framebuffer = VK_NULL_HANDLE;
        VkCommandPool pool = VK_NULL_HANDLE;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        VkSemaphore done = VK_NULL_HANDLE;

        // Used when presenting from a non-graphics queue with exclusive swapchain images.
        VkCommandPool present_pool = VK_NULL_HANDLE;
        VkCommandBuffer release = VK_NULL_HANDLE;
        VkCommandBuffer acquire = VK_NULL_HANDLE;
        VkSemaphore released = VK_NULL_HANDLE;
        VkSemaphore drawn = VK_NULL_HANDLE;

        VkDescriptorSet composite_set = VK_NULL_HANDLE;

        DynamicBuffer vtx;
        DynamicBuffer idx;
    };

    bool load_functions(const PresentParams& p);
    int memory_type(uint32_t bits, VkMemoryPropertyFlags flags) const;
    bool can_draw(uint32_t family) const;
    bool pick_queue(const PresentParams& p, VkQueue& queue, uint32_t& family) const;
    static Mode pick_mode(VkColorSpaceKHR color_space, bool input_attachment);

    VkShaderModule create_shader(const uint32_t* code, size_t bytes) const;
    VkRenderPass make_render_pass(Mode mode) const;
    bool make_imgui_pipeline();
    bool make_composite_pipeline(Mode mode);
    bool make_panel_target(const PresentParams& p);
    bool make_frame_composite_set(Frame& fr);
    bool make_frames(const PresentParams& p);
    bool init(const PresentParams& p);

    void destroy_buffer(DynamicBuffer& buf);
    bool ensure_buffer(DynamicBuffer& buf, VkBufferUsageFlags usage, VkDeviceSize needed);
    bool flush_buffer(const DynamicBuffer& buf, VkDeviceSize size);
    void free_staging();
    void destroy_font();
    void destroy_frames();
    void destroy_composite();
    void destroy_imgui_pipeline();
    void shutdown(bool in_present);

    bool snapshot_frame(const G4aShmRegion* shm);
    bool update_font_texture(const G4aShmRegion* shm, VkCommandBuffer cmd);
    void ownership(VkCommandBuffer cmd, VkImage image, uint32_t from, uint32_t to, VkPipelineStageFlags src_stage,
                   VkAccessFlags src_access, VkPipelineStageFlags dst_stage, VkAccessFlags dst_access) const;

    std::mutex mutex_;
    Fns f_{};
    VkInstance instance_ = VK_NULL_HANDLE;
    VkPhysicalDevice physical_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;
    uint32_t family_ = 0;
    uint32_t present_family_ = 0;
    uint32_t frames_present_family_ = UINT32_MAX;
    std::vector<VkQueueFlags> family_flags_;
    VkPhysicalDeviceMemoryProperties memory_{};

    VkFormat format_ = VK_FORMAT_UNDEFINED;
    VkColorSpaceKHR color_space_ = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    bool input_attachment_ = false;
    Mode mode_ = Mode::Sdr;
    bool failed_ = false;

    VkRenderPass render_pass_ = VK_NULL_HANDLE;

    // ImGui draw pipeline (subpass 0).
    VkSampler font_sampler_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout imgui_set_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool imgui_desc_pool_ = VK_NULL_HANDLE;
    VkDescriptorSet imgui_desc_set_ = VK_NULL_HANDLE;
    VkPipelineLayout imgui_pipeline_layout_ = VK_NULL_HANDLE;
    VkPipeline imgui_pipeline_ = VK_NULL_HANDLE;

    // Font atlas texture.
    VkImage font_image_ = VK_NULL_HANDLE;
    VkDeviceMemory font_memory_ = VK_NULL_HANDLE;
    VkImageView font_view_ = VK_NULL_HANDLE;
    uint32_t font_w_ = 0;
    uint32_t font_h_ = 0;
    bool font_uploaded_ = false;
    uint32_t uploaded_tex_rev_ = 0;
    bool has_tex_rev_ = false;

    // HDR composite pipeline (subpass 1).
    VkDescriptorSetLayout composite_set_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout composite_pipeline_layout_ = VK_NULL_HANDLE;
    VkPipeline composite_pipeline_ = VK_NULL_HANDLE;
    VkDescriptorPool composite_desc_pool_ = VK_NULL_HANDLE;
    VkImage panel_image_ = VK_NULL_HANDLE;
    VkDeviceMemory panel_memory_ = VK_NULL_HANDLE;
    VkImageView panel_view_ = VK_NULL_HANDLE;

    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    std::vector<VkImage> images_;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    std::vector<Frame> frames_;
    std::vector<Staging> staging_;

    // Snapshot of the latest valid SHM frame (reused across presents to avoid allocations).
    std::vector<G4aShmDrawCmd> raw_cmds_;
    std::vector<G4aShmDrawCmd> cmds_;
    std::vector<G4aShmDrawVert> verts_;
    std::vector<uint16_t> indices_;
    float display_pos_[2] = {0.0f, 0.0f};
    float display_size_[2] = {0.0f, 0.0f};
    float fb_scale_[2] = {1.0f, 1.0f};
    uint64_t last_frame_seq_ = 0;
    bool has_frame_ = false;
};

}  // namespace g4a_vk
