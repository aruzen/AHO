#pragma once
#include <VSL/vulkan/_pimpls.hpp>

// command pool・semaphore・fence・swapchainの破棄recipe。親ownerはたどらず、引数で渡したDeviceを使う。
// native資源は所有単位の構築後に呼び出し側が作り、recipeは所有単位の破棄時に作成済みの分だけを回収する。
namespace VSL_NAMESPACE::operation {
    struct CommandPoolRecipe {
        static void Initialize(impl::CommandPoolImpl& value, impl::LogicalDeviceImpl& device) noexcept;
        static void Finalize(impl::CommandPoolImpl& value, impl::LogicalDeviceImpl& device) noexcept;
    };
    struct SemaphoreRecipe {
        static void Initialize(impl::SemaphoreImpl& value, impl::LogicalDeviceImpl& device) noexcept;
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
