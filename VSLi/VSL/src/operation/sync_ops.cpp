#include <VSL/operation/sync_ops.hpp>
#include <VSL/operation/submission_ops.hpp>
#include <stdexcept>

namespace VSL_NAMESPACE::operation {
    void CommandPoolRecipe::Initialize(impl::CommandPoolImpl&, impl::LogicalDeviceImpl&) noexcept {}

    void CommandPoolRecipe::Finalize(impl::CommandPoolImpl& value, impl::LogicalDeviceImpl& device) noexcept {
        if (value.command_pool)
            device.device.destroyCommandPool(value.command_pool);
        value.command_pool = nullptr;
    }

    bool wait_present_queue(vk::Queue& queue, vk::Device device) noexcept {
        if (!queue)
            return true;
        auto result = static_cast<vk::Result>(VULKAN_HPP_DEFAULT_DISPATCHER.vkQueueWaitIdle(static_cast<VkQueue>(queue)));
        if (result != vk::Result::eSuccess && result != vk::Result::eErrorDeviceLost)
            result = wait_device_idle(device);
        if (result != vk::Result::eSuccess && result != vk::Result::eErrorDeviceLost)
            return false;
        queue = nullptr;
        return true;
    }

    // acquire 後、graphics へ投入できなかった場合にも signal の終了を確認できるようにする。
    // 成功した acquire の fence だけを呼び出し側が slot に戻す。
    vk::UniqueFence prepare_acquire_fence(vk::Device device, vk::UniqueFence& fence) {
        if (!fence)
            return device.createFenceUnique({});
        if (wait_fence(device, *fence, UINT64_MAX) != vk::Result::eSuccess)
            throw std::runtime_error("Previous acquire could not be confirmed");
        auto reusable = std::move(fence);
        device.resetFences(*reusable);
        return reusable;
    }

    void create_semaphores(vk::Device device, std::vector<vk::Semaphore>& handles) {
        for (auto& handle : handles)
            handle = device.createSemaphore({});
    }

    void destroy_semaphores(vk::Device device, std::vector<vk::Semaphore>& handles) noexcept {
        for (auto handle : handles)
            if (handle)
                device.destroySemaphore(handle);
        handles.clear();
    }

    void destroy_swapchain(vk::Device device, vk::SwapchainKHR& chain) noexcept {
        if (chain)
            device.destroySwapchainKHR(chain);
        chain = nullptr;
    }

    void FenceRecipe::Initialize(impl::FenceImpl&, impl::LogicalDeviceImpl&) noexcept {}

    void FenceRecipe::Finalize(impl::FenceImpl& value, impl::LogicalDeviceImpl& device) noexcept {
        for (auto handle : value.fences)
            device.device.destroyFence(handle);
        value.fences.clear();
    }
} // namespace VSL_NAMESPACE::operation
