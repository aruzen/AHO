#include <VSL/operation/submission_ops.hpp>

namespace VSL_NAMESPACE::operation {
    vk::Result poll_fence(vk::Device device, vk::Fence fence) noexcept {
        return static_cast<vk::Result>(VULKAN_HPP_DEFAULT_DISPATCHER.vkGetFenceStatus(static_cast<VkDevice>(device), static_cast<VkFence>(fence)));
    }

    vk::Result wait_fence(vk::Device device, vk::Fence fence, std::uint64_t timeout) noexcept {
        return device.waitForFences(1, &fence, VK_TRUE, timeout);
    }

    vk::Result wait_device_idle(vk::Device device) noexcept {
        return static_cast<vk::Result>(VULKAN_HPP_DEFAULT_DISPATCHER.vkDeviceWaitIdle(static_cast<VkDevice>(device)));
    }

    vk::Result wait_queue_idle(vk::Queue queue) noexcept {
        return static_cast<vk::Result>(VULKAN_HPP_DEFAULT_DISPATCHER.vkQueueWaitIdle(static_cast<VkQueue>(queue)));
    }

    vk::Result submit_queue(vk::Queue queue, const vk::SubmitInfo& info, vk::Fence fence) noexcept {
        return queue.submit(1, &info, fence);
    }

    vk::Result reset_command_buffer(vk::CommandBuffer command) noexcept {
        return static_cast<vk::Result>(VULKAN_HPP_DEFAULT_DISPATCHER.vkResetCommandBuffer(static_cast<VkCommandBuffer>(command), 0));
    }
} // namespace VSL_NAMESPACE::operation
