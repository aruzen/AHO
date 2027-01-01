#include <VSL/lifetime/direct.hpp>
#include <VSL/lifetime/wsi_retirement.hpp>
#include <VSL/operation/sync_ops.hpp>
#include <VSL/define.hpp>

#include <VSL/vulkan/_pimpls.hpp>
#include <VSL/exceptions.hpp>
#include "submission.hpp"

#include <VSL/vulkan/vulkan.hpp>
#include <VSL/vulkan/command.hpp>
#include <VSL/vulkan/phase.hpp>
#include <VSL/vulkan/surface.hpp>
#include <limits>
#include <stdexcept>

VSL_NAMESPACE::CommandPool::CommandPool(VSL_NAMESPACE::LogicalDeviceAccessor device) {
    if (!device.data_ || !device.data_->device)
        throw std::invalid_argument("Command pool requires a device");
    // 親Deviceを持つheaderと実体1つを1回の確保で作る。native poolはこの後で作る。
    auto placed = VSL_NAMESPACE::lifetime::make_direct<VSL_NAMESPACE::impl::CommandPoolImpl, VSL_NAMESPACE::operation::CommandPoolRecipe>(
        VSL_NAMESPACE::impl::ResourceHeader{device.data_});
    data_ = VSL_NAMESPACE::impl::CommandPoolRef(*placed.value, std::move(placed.owner));

    vk::CommandPoolCreateInfo pool_info;
    pool_info.flags = vk::CommandPoolCreateFlagBits::eResetCommandBuffer;
    pool_info.queueFamilyIndex = device.data_->graphics_family;

    data_->command_pool = device.data_->device.createCommandPool(pool_info);
}

VSL_NAMESPACE::CommandPool::CommandPool(VSL_NAMESPACE::impl::CommandPoolRef data) : data_(std::move(data)) {
    // ownerのない参照は、command bufferの確保やDeviceの照合でDeviceを解決できない。
    if (!data_ || !data_.owner() || !data_.owner()->device || !data_.owner()->device->device || !data_->command_pool)
        throw std::invalid_argument("Placed command pool requires an entity, an owner, a device and a native pool");
}

VSL_NAMESPACE::CommandBuffer::CommandBuffer(VSL_NAMESPACE::CommandPool pool, std::uint32_t size) {
    if (!size)
        throw std::invalid_argument("Command buffer count must be positive");
    data_ = std::shared_ptr<VSL_NAMESPACE::impl::CommandBufferImpl>(new VSL_NAMESPACE::impl::CommandBufferImpl);
    data_->command_pool = pool.data_;

    data_->command_buffers.resize(size);
    vk::CommandBufferAllocateInfo alloc_info;
    alloc_info.commandPool = pool.data_->command_pool;
    alloc_info.level = vk::CommandBufferLevel::ePrimary;
    alloc_info.commandBufferCount = size;

    data_->current_buffer_idx = 0;
    data_->command_buffers = pool.data_.owner()->device->device.allocateCommandBuffers(alloc_info);
}

VSL_NAMESPACE::CommandBuffer::CommandBuffer(std::shared_ptr<VSL_NAMESPACE::impl::CommandBufferImpl> data) : data_(data) {}

std::uint32_t VSL_NAMESPACE::CommandBuffer::get_current_buffer_idx() {
    return data_->current_buffer_idx;
}

size_t VSL_NAMESPACE::CommandBuffer::get_size() {
    return data_->command_buffers.size();
}

void VSL_NAMESPACE::CommandBuffer::next() {
    data_->current_buffer_idx = (data_->current_buffer_idx + 1) % data_->command_buffers.size();
}

namespace {
    // 公開resetの対象slotを確かめる。Phaseが記録中のslotは拒否し、送信済みのWorkはsnapshotへ加える。
    void track_reset(const VSL_NAMESPACE::impl::CommandBufferImpl& buffers, VSL_NAMESPACE::impl::SubmissionSnapshot& works, std::uint32_t idx) {
        if (buffers.recording && buffers.recording_slot == idx)
            throw std::logic_error("Command buffer slot is being recorded by a phase");
        if (idx < buffers.submissions.size())
            works.add(buffers.submissions[idx]);
    }
} // namespace

void VSL_NAMESPACE::CommandBuffer::reset() {
    // 観測中の解放でreceiverが代入されても、入口のringを操作する。
    const auto data = data_;
    VSL_NAMESPACE::impl::SubmissionSnapshot works;
    for (std::uint32_t i = 0; i < data->command_buffers.size(); ++i)
        track_reset(*data, works, i);
    // 全slotを確かめてからresetし、確認できないslotがあればどのslotもresetしない。
    works.observe();
    works.require_unused("Command buffer is still used by a submission");
    for (auto& buff : data->command_buffers)
        buff.reset();
}

void VSL_NAMESPACE::CommandBuffer::reset(std::uint32_t idx) {
    const auto data = data_;
    auto command = data->command_buffers.at(idx);
    VSL_NAMESPACE::impl::SubmissionSnapshot works;
    track_reset(*data, works, idx);
    works.observe();
    works.require_unused("Command buffer slot is still used by a submission");
    command.reset();
}

VSL_NAMESPACE::impl::CommandBufferImpl::~CommandBufferImpl() {
    if (!command_pool)
        return;
    // 確保を行わずに閉じる。使用の終了を確認できないslotは、native command bufferとpoolをWorkへ移し、
    // fence・Device・保持と合わせてDeviceへ預ける。確認できたslotだけをここで解放する。
    const auto device = command_pool.owner()->device->device;
    for (std::size_t i = 0; i < command_buffers.size(); ++i) {
        const auto command = command_buffers[i];
        if (i < submissions.size() && submissions[i] && !wait_until_unused(*submissions[i])) {
            submissions[i]->command_pool = command_pool;
            submissions[i]->command_buffer = command;
            retain_unresolved(std::move(submissions[i]));
            continue;
        }
        if (command && command_pool->command_pool)
            device.freeCommandBuffers(command_pool->command_pool, 1, &command);
    }
}

VSL_NAMESPACE::CommandManager::CommandManager(std::shared_ptr<VSL_NAMESPACE::impl::CommandManagerImpl> data) : data_(data) {}

VSL_NAMESPACE::CommandManager::CommandManager(VSL_NAMESPACE::LogicalDeviceAccessor device) {
    data_ = std::shared_ptr<VSL_NAMESPACE::impl::CommandManagerImpl>(new VSL_NAMESPACE::impl::CommandManagerImpl);
    data_->device = device.data_;
    vk::Device de = device.data_->device;
    CommandPool pool(device);
    CommandBuffer buffer(pool);

    data_->command_pool = pool.data_;
    data_->command_buffer = buffer.data_;
    data_->graphics_queue = de.getQueue(device.data_->graphics_family, 0);
    data_->present_queue = de.getQueue(device.data_->present_family, 0);
}

VSL_NAMESPACE::CommandPool VSL_NAMESPACE::CommandManager::get_pool() {
    return CommandPool{data_->command_pool};
}

VSL_NAMESPACE::CommandBuffer VSL_NAMESPACE::CommandManager::get_buffer() {
    return CommandBuffer{data_->command_buffer};
}

std::uint32_t VSL_NAMESPACE::CommandManager::get_current_buffer_idx() {
    return data_->command_buffer->current_buffer_idx;
}

VSL_NAMESPACE::CommandBuffer VSL_NAMESPACE::CommandManager::make_exclusive_buffer(size_t size) {
    if (size > std::numeric_limits<std::uint32_t>::max())
        throw std::length_error("Command buffer count exceeds uint32_t");
    return CommandBuffer(CommandPool{data_->command_pool}, static_cast<std::uint32_t>(size));
}
void VSL_NAMESPACE::CommandManager::wait_idle() {
    // 回収中のcallbackでreceiverが代入されても、入口のDeviceとringを操作する。
    const auto data = data_;
    const auto device = data->device;
    // 待機中に加わる送信を完了扱いにしないよう、ringの送信済みWorkはnativeの待機前に所有する。
    VSL_NAMESPACE::impl::SubmissionSnapshot works;
    if (data->command_buffer) {
        for (const auto& work : data->command_buffer->submissions)
            works.add(work);
    }
    // ringの全Workの結果を保存してから預けたWorkを回収する。ringのWorkの保持は、worksの破棄で解放する。
    auto pending = VSL_NAMESPACE::lifetime::take_wsi(*device);
    const auto settle = [&](vk::Result idle) noexcept {
        VSL_NAMESPACE::lifetime::settle_wsi(std::move(pending), idle);
        works.settle_device_idle(idle);
        VSL_NAMESPACE::impl::collect_unresolved(*device, idle);
    };
    try {
        device->device.waitIdle();
    } catch (const vk::DeviceLostError&) {
        settle(vk::Result::eErrorDeviceLost);
        throw;
    } catch (...) {
        VSL_NAMESPACE::lifetime::settle_wsi(std::move(pending), vk::Result::eErrorUnknown);
        throw;
    }
    // device全体の完了で、ringの送信と、ringの破棄時に確認できなかった送信を確定する。
    settle(vk::Result::eSuccess);
}

VSL_NAMESPACE::LogicalDeviceAccessor VSL_NAMESPACE::CommandManager::get_device() const {
    if (!data_ || !data_->device || !data_->device->device)
        throw std::invalid_argument("Command manager is empty");
    return {data_->device};
}
VSL_NAMESPACE::CommandManager VSL_NAMESPACE::CommandManager::independent(std::uint32_t count) const {
    if (!count)
        throw std::invalid_argument("Command buffer count must be positive");
    CommandPool pool(get_device());
    CommandBuffer buffers(pool, count);
    auto next = std::make_shared<impl::CommandManagerImpl>();
    next->device = data_->device;
    next->command_pool = pool.data_;
    next->command_buffer = buffers.data_;
    next->graphics_queue = data_->graphics_queue;
    next->present_queue = data_->present_queue;
    return CommandManager(next);
}

void VSL_NAMESPACE::CommandBuffer::retain(std::shared_ptr<void> resource) const {
    if (!data_)
        throw std::invalid_argument("CommandBuffer is empty");
    if (resource && data_->recording_submission)
        Completion{data_->recording_submission->result}.retain(std::move(resource));
}

VSL_NAMESPACE::Completion VSL_NAMESPACE::CommandBuffer::completion() const {
    return {data_ && data_->recording_submission ? data_->recording_submission->result : nullptr};
}
