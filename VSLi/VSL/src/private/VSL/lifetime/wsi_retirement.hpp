#pragma once
#include <VSL/vulkan/_pimpls.hpp>
#include <variant>

namespace VSL_NAMESPACE::impl {
    struct RetiredSwapchain {
        std::shared_ptr<SurfaceImpl> surface;
        vk::SwapchainKHR handle;
        std::vector<vk::UniqueSemaphore> signals;
    };

    // 初めて WSI に使うときに確保する。自動破棄で待機に失敗した場合だけ、
    // native 資源をここへ移し、Device の未回収リストにつなぐ。元の配置領域は保持しない。
    struct WsiUse {
        std::shared_ptr<LogicalDeviceImpl> device;
        vk::Queue queue;
        std::vector<vk::UniqueFence> acquire_fences;
        std::variant<std::vector<vk::Semaphore>, RetiredSwapchain> retired;
        std::shared_ptr<WsiUse> next;
    };
} // namespace VSL_NAMESPACE::impl

namespace VSL_NAMESPACE::lifetime {
    impl::WsiUse& prepare_wsi(std::shared_ptr<impl::WsiUse>& use, const std::shared_ptr<impl::LogicalDeviceImpl>& device);
    bool wait_wsi(impl::WsiUse& use) noexcept;
    void defer_wsi(impl::SemaphoreImpl& value) noexcept;
    void defer_wsi(impl::SwapchainImpl& value) noexcept;

    // waitIdle の開始前に切り離した分だけを対象にする。待機・破棄中にロックを保持しない。
    std::shared_ptr<impl::WsiUse> take_wsi(impl::LogicalDeviceImpl& device) noexcept;
    void settle_wsi(std::shared_ptr<impl::WsiUse> pending, vk::Result idle) noexcept;

    struct SemaphoreRecipe {
        static void Initialize(impl::SemaphoreImpl& value, impl::LogicalDeviceImpl& device);
        static void Finalize(impl::SemaphoreImpl& value, impl::LogicalDeviceImpl& device) noexcept;
    };
    struct SwapchainRecipe {
        static void Initialize(impl::SwapchainImpl& value, impl::LogicalDeviceImpl& device) noexcept;
        static void Finalize(impl::SwapchainImpl& value, impl::LogicalDeviceImpl& device) noexcept;
    };
} // namespace VSL_NAMESPACE::lifetime
