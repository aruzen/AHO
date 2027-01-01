#include <VSL/operation/sync_ops.hpp>
#include <VSL/operation/submission_ops.hpp>
#include <exception>
#include <stdexcept>

namespace VSL_NAMESPACE::operation {
    void CommandPoolRecipe::Initialize(impl::CommandPoolImpl&, impl::LogicalDeviceImpl&) noexcept {}

    void CommandPoolRecipe::Finalize(impl::CommandPoolImpl& value, impl::LogicalDeviceImpl& device) noexcept {
        if (value.command_pool)
            device.device.destroyCommandPool(value.command_pool);
        value.command_pool = nullptr;
    }

    namespace {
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
    } // namespace

    // acquire 後、graphics へ投入できなかった場合にも signal の終了を確認できるようにする。
    // 成功した acquire の fence だけを呼び出し側が slot に戻す。
    vk::UniqueFence prepare_acquire_fence(impl::SemaphoreImpl& value, vk::Device device, size_t slot) {
        if (value.acquire_fences.empty())
            value.acquire_fences.resize(value.semaphores.size());
        auto& fence = value.acquire_fences.at(slot);
        if (!fence)
            return device.createFenceUnique({});
        if (wait_fence(device, *fence, UINT64_MAX) != vk::Result::eSuccess)
            throw std::runtime_error("Previous acquire could not be confirmed");
        auto reusable = std::move(fence);
        device.resetFences(*reusable);
        return reusable;
    }

    bool wait_semaphore_users(impl::SemaphoreImpl& value, vk::Device device) noexcept {
        for (auto& fence : value.acquire_fences) {
            if (!fence)
                continue;
            const auto result = wait_fence(device, *fence, UINT64_MAX);
            if (result != vk::Result::eSuccess && result != vk::Result::eErrorDeviceLost)
                return false;
        }
        if (!wait_present_queue(value.presentation_queue, device))
            return false;
        value.acquire_fences.clear();
        return true;
    }

    void SemaphoreRecipe::Initialize(impl::SemaphoreImpl& value, impl::LogicalDeviceImpl& device) {
        for (auto& handle : value.semaphores)
            handle = device.device.createSemaphore({});
    }

    void SemaphoreRecipe::Finalize(impl::SemaphoreImpl& value, impl::LogicalDeviceImpl& device) noexcept {
        if (!wait_semaphore_users(value, device.device))
            std::terminate();
        for (auto handle : value.semaphores)
            if (handle)
                device.device.destroySemaphore(handle);
        value.semaphores.clear();
    }

    void SwapchainRecipe::Initialize(impl::SwapchainImpl&, impl::LogicalDeviceImpl&) noexcept {}

    void SwapchainRecipe::Finalize(impl::SwapchainImpl& value, impl::LogicalDeviceImpl& device) noexcept {
        if (!wait_present_queue(value.presentation_queue, device.device))
            std::terminate();
        if (value.swap_chain)
            device.device.destroySwapchainKHR(value.swap_chain);
        value.swap_chain = nullptr;
    }

    void FenceRecipe::Initialize(impl::FenceImpl&, impl::LogicalDeviceImpl&) noexcept {}

    void FenceRecipe::Finalize(impl::FenceImpl& value, impl::LogicalDeviceImpl& device) noexcept {
        for (auto handle : value.fences)
            device.device.destroyFence(handle);
        value.fences.clear();
    }
} // namespace VSL_NAMESPACE::operation
