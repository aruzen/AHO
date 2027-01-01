#pragma once
#include <VSL/vulkan/_pimpls.hpp>

// 同期資源の native 操作。WSI の使用終了の判断と回収の延期は lifetime が行う。
namespace VSL_NAMESPACE::operation {
    struct CommandPoolRecipe {
        static void Initialize(impl::CommandPoolImpl& value, impl::LogicalDeviceImpl& device) noexcept;
        static void Finalize(impl::CommandPoolImpl& value, impl::LogicalDeviceImpl& device) noexcept;
    };
    bool wait_present_queue(vk::Queue& queue, vk::Device device) noexcept;
    vk::UniqueFence prepare_acquire_fence(vk::Device device, vk::UniqueFence& previous);
    void create_semaphores(vk::Device device, std::vector<vk::Semaphore>& handles);
    void destroy_semaphores(vk::Device device, std::vector<vk::Semaphore>& handles) noexcept;
    void destroy_swapchain(vk::Device device, vk::SwapchainKHR& chain) noexcept;
    struct FenceRecipe {
        static void Initialize(impl::FenceImpl& value, impl::LogicalDeviceImpl& device) noexcept;
        static void Finalize(impl::FenceImpl& value, impl::LogicalDeviceImpl& device) noexcept;
    };
} // namespace VSL_NAMESPACE::operation
