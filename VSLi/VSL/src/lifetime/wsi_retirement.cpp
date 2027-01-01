#include <VSL/lifetime/wsi_retirement.hpp>
#include <VSL/operation/submission_ops.hpp>
#include <VSL/operation/sync_ops.hpp>
#include <utility>

namespace VSL_NAMESPACE::lifetime {
    namespace {
        void enqueue(std::shared_ptr<impl::WsiUse> use) noexcept {
            auto& device = *use->device;
            const std::lock_guard lock(device.unresolved_mutex);
            use->next = std::move(device.unresolved_wsi);
            device.unresolved_wsi = std::move(use);
        }

        bool can_release(const impl::WsiUse& use, vk::Result idle) noexcept {
            if (idle == vk::Result::eErrorDeviceLost)
                return true;
            if (idle != vk::Result::eSuccess)
                return false;
            // Device idle で present queue を確認済みでも、acquire の signal は個別に確認する。
            for (const auto& fence : use.acquire_fences) {
                if (!fence)
                    continue;
                const auto result = operation::poll_fence(use.device->device, *fence);
                if (result == vk::Result::eErrorDeviceLost)
                    return true;
                if (result != vk::Result::eSuccess)
                    return false;
            }
            return true;
        }
    } // namespace

    impl::WsiUse& prepare_wsi(std::shared_ptr<impl::WsiUse>& use, const std::shared_ptr<impl::LogicalDeviceImpl>& device) {
        if (!use) {
            use = std::make_shared<impl::WsiUse>();
            use->device = device;
        }
        return *use;
    }

    bool wait_wsi(impl::WsiUse& value) noexcept {
        const auto device = value.device->device;
        for (auto& fence : value.acquire_fences) {
            if (!fence)
                continue;
            const auto result = operation::wait_fence(device, *fence, UINT64_MAX);
            if (result != vk::Result::eSuccess && result != vk::Result::eErrorDeviceLost)
                return false;
        }
        if (!operation::wait_present_queue(value.queue, device))
            return false;
        value.acquire_fences.clear();
        return true;
    }

    void defer_wsi(impl::SemaphoreImpl& value) noexcept {
        value.wsi->retired = std::move(value.semaphores);
        enqueue(std::move(value.wsi));
    }

    void defer_wsi(impl::SwapchainImpl& value) noexcept {
        value.wsi->retired = impl::RetiredSwapchain{std::move(value.surface), std::exchange(value.swap_chain, nullptr),
                                                    std::move(value.presentation_semaphores)};
        enqueue(std::move(value.wsi));
    }

    std::shared_ptr<impl::WsiUse> take_wsi(impl::LogicalDeviceImpl& device) noexcept {
        const std::lock_guard lock(device.unresolved_mutex);
        return std::move(device.unresolved_wsi);
    }

    void settle_wsi(std::shared_ptr<impl::WsiUse> pending, vk::Result idle) noexcept {
        while (pending) {
            auto use = std::move(pending);
            pending = std::move(use->next);
            if (!can_release(*use, idle)) {
                enqueue(std::move(use));
                continue;
            }
            const auto device = use->device->device;
            if (auto* chain = std::get_if<impl::RetiredSwapchain>(&use->retired))
                operation::destroy_swapchain(device, chain->handle);
            else
                operation::destroy_semaphores(device, std::get<std::vector<vk::Semaphore>>(use->retired));
        }
    }

    void SemaphoreRecipe::Initialize(impl::SemaphoreImpl& value, impl::LogicalDeviceImpl& device) {
        operation::create_semaphores(device.device, value.semaphores);
    }

    void SemaphoreRecipe::Finalize(impl::SemaphoreImpl& value, impl::LogicalDeviceImpl& device) noexcept {
        if (value.wsi && !wait_wsi(*value.wsi))
            return defer_wsi(value);
        operation::destroy_semaphores(device.device, value.semaphores);
        value.wsi.reset();
    }

    void SwapchainRecipe::Initialize(impl::SwapchainImpl&, impl::LogicalDeviceImpl&) noexcept {}

    void SwapchainRecipe::Finalize(impl::SwapchainImpl& value, impl::LogicalDeviceImpl& device) noexcept {
        if (value.wsi && !wait_wsi(*value.wsi))
            return defer_wsi(value);
        operation::destroy_swapchain(device.device, value.swap_chain);
    }
} // namespace VSL_NAMESPACE::lifetime
