#include <VSL/lifetime/direct.hpp>
#include <VSL/operation/sync_ops.hpp>
#include <VSL/lifetime/wsi_retirement.hpp>
#include <VSL/vulkan/synchronize.hpp>
#include <VSL/vulkan/_pimpls.hpp>
#include "submission.hpp"
#include <stdexcept>

namespace VSL_NAMESPACE {
    namespace {
        template<class Map, class T>
        void erase_handle(Map& map, const T& target) {
            std::erase_if(map, [&](const auto& entry) { return entry.second == target; });
        }
        void require_fence(const impl::FenceRef& data) {
            if (!data || data->fences.empty())
                throw std::logic_error("Fence has been destroyed");
        }
        void track_all(impl::SubmissionSnapshot& works, const impl::FenceImpl& fence) {
            for (std::size_t i = 0; i < fence.submissions.size(); ++i)
                works.track(fence, i);
        }
    } // namespace
    impl::SynchroManagerImpl::~SynchroManagerImpl() = default;

    std::size_t SemaphoreHolder::size() const {
        return data_ ? data_->semaphores.size() : 0;
    }
    void SemaphoreHolder::destroy() {
        if (!data_)
            return;
        const auto data = data_;
        if (!data.owner() || !data.owner()->device)
            throw std::invalid_argument("Semaphore requires a device owner");
        if (data->reservations)
            throw std::logic_error("Semaphore is still in use by a phase");
        if (data->wsi && !lifetime::wait_wsi(*data->wsi))
            throw std::runtime_error("Semaphore presentation or acquisition completion is unknown");
        if (auto manager = data->manager.lock())
            erase_handle(manager->semaphores, data);
        lifetime::SemaphoreRecipe::Finalize(*data, *data.owner()->device);
    }
    // 各操作は入口でfenceと追跡中の送信の所有を確保する。観測で確定した保持は操作の後で解放するため、
    // deleterがこのholderを別のfenceへ代入しても、入口のfenceを操作する。
    bool FenceHolder::wait(std::uint64_t timeout) {
        const auto data = data_;
        require_fence(data);
        if (data.owner()->device->device.waitForFences(data->fences, true, timeout) != vk::Result::eSuccess)
            return false;
        // signalされたfenceで追跡している送信の結果を保存する。
        impl::SubmissionSnapshot works;
        track_all(works, *data);
        works.observe();
        return true;
    }
    bool FenceHolder::wait(std::uint32_t index, std::uint64_t timeout) {
        const auto data = data_;
        require_fence(data);
        if (data.owner()->device->device.waitForFences(data->fences.at(index), true, timeout) != vk::Result::eSuccess)
            return false;
        impl::SubmissionSnapshot works;
        works.track(*data, index);
        works.observe();
        return true;
    }
    void FenceHolder::reset() {
        const auto data = data_;
        require_fence(data);
        // 全slotの送信を先に確かめ、終了を確認できないslotがあればどのfenceもresetしない。
        impl::SubmissionSnapshot works;
        track_all(works, *data);
        works.observe();
        works.require_unused("Fence is still used by a submission");
        data.owner()->device->device.resetFences(data->fences);
    }
    void FenceHolder::reset(std::uint32_t index) {
        const auto data = data_;
        require_fence(data);
        const auto fence = data->fences.at(index);
        // 終了した送信は結果を先に保存し、終了を確認できなければresetしない。
        impl::SubmissionSnapshot works;
        works.track(*data, index);
        works.observe();
        works.require_unused("Fence slot is still used by a submission");
        data.owner()->device->device.resetFences(fence);
    }
    void FenceHolder::destroy() {
        const auto data = data_;
        if (!data)
            return;
        // 全slotの送信を先に確かめ、終了を確認できなければ登録もnative fenceも変更しない。
        impl::SubmissionSnapshot works;
        track_all(works, *data);
        works.observe();
        works.require_unused("Fence is still used by a submission");
        if (auto manager = data->manager.lock())
            erase_handle(manager->fences, data);
        for (auto handle : data->fences)
            data.owner()->device->device.destroyFence(handle);
        data->fences.clear();
        data->submissions.clear();
    }
    SynchroManager::SynchroManager(LogicalDeviceAccessor device)
        : data_(std::make_shared<impl::SynchroManagerImpl>()) {
        data_->device = device.data_;
    }
    SemaphoreHolder SynchroManager::create_semaphore(std::string name) {
        return create_semaphore(std::move(name), 1);
    }
    SemaphoreHolder SynchroManager::create_semaphore(std::string name, std::size_t amount) {
        if (!amount)
            throw std::invalid_argument("Semaphore count must be positive");
        auto placed = lifetime::make_direct<impl::SemaphoreImpl, lifetime::SemaphoreRecipe>(impl::ResourceHeader{data_->device}, amount);
        impl::SemaphoreRef data(*placed.value, std::move(placed.owner));
        data->manager = data_;
        data_->semaphores[std::move(name)] = data;
        return {data};
    }
    FenceHolder SynchroManager::create_fence(std::string name, bool signal) {
        return create_fence(std::move(name), std::size_t{1}, signal);
    }
    FenceHolder SynchroManager::create_fence(std::string name, std::size_t amount, bool signal) {
        if (!amount)
            throw std::invalid_argument("Fence count must be positive");
        // 親Deviceを持つheaderと実体1つを1回の確保で作る。native fenceはこの後で作る。
        auto placed = lifetime::make_direct<impl::FenceImpl, operation::FenceRecipe>(impl::ResourceHeader{data_->device});
        impl::FenceRef data(*placed.value, std::move(placed.owner));
        data->manager = data_;
        vk::FenceCreateInfo info{};
        if (signal)
            info.flags = vk::FenceCreateFlagBits::eSignaled;
        for (std::size_t i = 0; i < amount; ++i)
            data->fences.push_back(data_->device->device.createFence(info));
        data_->fences[std::move(name)] = data;
        return {data};
    }
    std::optional<SemaphoreHolder> SynchroManager::get_semaphore(std::string name) {
        auto found = data_->semaphores.find(name);
        if (found == data_->semaphores.end())
            return std::nullopt;
        return SemaphoreHolder{found->second};
    }
    std::optional<FenceHolder> SynchroManager::get_fence(std::string name) {
        auto found = data_->fences.find(name);
        if (found == data_->fences.end())
            return std::nullopt;
        return FenceHolder{found->second};
    }
    bool SynchroManager::destroy_semaphore(std::string name) {
        auto holder = get_semaphore(name);
        if (!holder)
            return false;
        holder->destroy();
        return true;
    }
    bool SynchroManager::destroy_fence(std::string name) {
        auto holder = get_fence(name);
        if (!holder)
            return false;
        holder->destroy();
        return true;
    }
    std::optional<FenceHolder> SynchroManager::operator[](std::string name) {
        return get_fence(std::move(name));
    }
} // namespace VSL_NAMESPACE
