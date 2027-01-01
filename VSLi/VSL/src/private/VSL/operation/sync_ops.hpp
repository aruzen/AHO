#pragma once
#include <VSL/vulkan/_pimpls.hpp>

// command pool・semaphore・fence・swapchainの破棄recipe。親ownerはたどらず、引数で渡したDeviceを使う。
// Semaphore は配列の領域を確保した後に Initialize で生成する。途中の失敗時も作成済みの分だけを回収する。
namespace VSL_NAMESPACE::operation {
    struct CommandPoolRecipe {
        static void Initialize(impl::CommandPoolImpl& value, impl::LogicalDeviceImpl& device) noexcept;
        static void Finalize(impl::CommandPoolImpl& value, impl::LogicalDeviceImpl& device) noexcept;
    };
    bool wait_semaphore_users(impl::SemaphoreImpl& value, vk::Device device) noexcept;
    vk::UniqueFence prepare_acquire_fence(impl::SemaphoreImpl& value, vk::Device device, size_t slot);
    struct SemaphoreRecipe {
        static void Initialize(impl::SemaphoreImpl& value, impl::LogicalDeviceImpl& device);
        static void Finalize(impl::SemaphoreImpl& value, impl::LogicalDeviceImpl& device) noexcept;
    };
    struct SwapchainRecipe {
        static void Initialize(impl::SwapchainImpl& value, impl::LogicalDeviceImpl& device) noexcept;
        static void Finalize(impl::SwapchainImpl& value, impl::LogicalDeviceImpl& device) noexcept;
    };
    struct FenceRecipe {
        static void Initialize(impl::FenceImpl& value, impl::LogicalDeviceImpl& device) noexcept;
        static void Finalize(impl::FenceImpl& value, impl::LogicalDeviceImpl& device) noexcept;
    };
} // namespace VSL_NAMESPACE::operation
