#include <VSL/operation/sync_ops.hpp>

namespace VSL_NAMESPACE::operation {
    void CommandPoolRecipe::Initialize(impl::CommandPoolImpl&, impl::LogicalDeviceImpl&) noexcept {}

    void CommandPoolRecipe::Finalize(impl::CommandPoolImpl& value, impl::LogicalDeviceImpl& device) noexcept {
        if (value.command_pool)
            device.device.destroyCommandPool(value.command_pool);
        value.command_pool = nullptr;
    }

    void SemaphoreRecipe::Initialize(impl::SemaphoreImpl&, impl::LogicalDeviceImpl&) noexcept {}

    void SemaphoreRecipe::Finalize(impl::SemaphoreImpl& value, impl::LogicalDeviceImpl& device) noexcept {
        for (auto handle : value.semaphores)
            device.device.destroySemaphore(handle);
        value.semaphores.clear();
    }

    void SwapchainRecipe::Initialize(impl::SwapchainImpl&, impl::LogicalDeviceImpl&) noexcept {}

    void SwapchainRecipe::Finalize(impl::SwapchainImpl& value, impl::LogicalDeviceImpl& device) noexcept {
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
