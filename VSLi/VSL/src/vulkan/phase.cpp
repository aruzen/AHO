#include "submission.hpp"
#include <VSL/lifetime/wsi_retirement.hpp>
#include <VSL/lifetime/native_window.hpp>
#include <VSL/operation/submission_ops.hpp>
#include <VSL/operation/sync_ops.hpp>
#include <VSL/vulkan/phase.hpp>
#include <exception>
#include <stdexcept>

namespace VSL_NAMESPACE {
    ComputePhase::ComputePhase(CommandManager manager,
                               std::optional<SemaphoreHolder> available,
                               std::optional<SemaphoreHolder> finished,
                               std::optional<FenceHolder> fence, bool postpone,
                               PipelineStage stage)
        : manager(manager), next_image_available(available), calculation_finish(finished),
          in_flight_fence(fence), wait_stage(stage), initial_exceptions(std::uncaught_exceptions()) {
        if (!postpone)
            setup();
    }

    void ComputePhase::prepare() {
        if ((next_image_available && !next_image_available->data_) || (calculation_finish && !calculation_finish->data_))
            throw std::invalid_argument("Semaphore is empty");
        prepare(next_image_available ? next_image_available->data_ : impl::SemaphoreRef{},
                calculation_finish ? calculation_finish->data_ : impl::SemaphoreRef{});
    }

    void ComputePhase::prepare(const impl::SemaphoreRef& wait, const impl::SemaphoreRef& signal) {
        auto buffers = manager.data_->command_buffer;
        if (buffers->recording)
            throw std::logic_error("A phase is already recording on this manager");
        if (wait && (!wait.owner() || wait.owner()->device != manager.data_->device))
            throw std::invalid_argument("Acquire semaphore device mismatch");
        if (signal && (!signal.owner() || signal.owner()->device != manager.data_->device))
            throw std::invalid_argument("Signal semaphore device mismatch");
        if (in_flight_fence && (!in_flight_fence->data_ ||
                                in_flight_fence->data_.owner()->device != manager.data_->device))
            throw std::invalid_argument("Completion fence device mismatch");
        frame_slot = buffers->current_buffer_idx;
        signal_index = frame_slot;
        auto device = manager.data_->device->device;
        if (buffers->submissions.size() < buffers->command_buffers.size())
            buffers->submissions.resize(buffers->command_buffers.size());
        const auto previous = buffers->submissions.at(frame_slot);
        // 前の送信の結果を保存し、使用の終了を確認してからcommand bufferとfenceを再利用する。
        if (previous) {
            if (!impl::wait_until_unused(*previous))
                throw std::runtime_error("Previous submission on this frame slot could not be confirmed");
            // 結果を保存した後で保持を解放する。解放中にslotが使われた場合はbegin()で拒否する。
            impl::release_completion_resources(*previous);
        }
        auto next = impl::make_submission_work(manager.data_->device);
        if (wait) {
            next->wait_semaphore.reserve(wait);
            if (next->wait_semaphore.ref()->semaphores.size() <= frame_slot)
                throw std::invalid_argument("Acquire semaphore count must cover frame slots");
        }
        if (signal)
            next->signal_semaphore.reserve(signal);
        if (in_flight_fence && in_flight_fence->data_->fences.size() <= frame_slot)
            throw std::invalid_argument("Fence count must cover frame slots");
        if (in_flight_fence) {
            next->external_fence = in_flight_fence->data_;
            next->external_fence->submissions.resize(next->external_fence->fences.size());
            next->fence = in_flight_fence->data_->fences.at(frame_slot);
            if (!in_flight_fence->wait(frame_slot, UINT64_MAX))
                throw std::runtime_error("Frame completion wait failed");
        } else {
            next->owned_fence = previous ? previous->owned_fence : nullptr;
            if (!next->owned_fence)
                next->owned_fence = std::make_shared<vk::UniqueFence>(device.createFenceUnique({}));
            next->fence = **next->owned_fence;
        }
        work = next;
        completion_ = Completion{next->result};
        buffers->acquired_image_index.reset();
        buffers->acquired_swapchain.reset();
    }

    void ComputePhase::begin() {
        auto buffers = manager.data_->command_buffer;
        // 準備の後に別の記録や送信がslotを使い始めていれば、native commandをresetしない。
        if (buffers->recording)
            throw std::logic_error("A phase is already recording on this manager");
        if (const auto& previous = buffers->submissions.at(frame_slot); previous && impl::in_use(*previous))
            throw std::logic_error("Frame slot is still used by a submission");
        auto command = buffers->command_buffers.at(frame_slot);
        // 取消や送信失敗でresetできなかった内容も引き継がない。resetに失敗した場合は記録を始めない。
        command.reset();
        command.begin(vk::CommandBufferBeginInfo{});
        buffers->recording = true;
        buffers->recording_slot = frame_slot;
        buffers->recording_submission = work;
        state = State::WAIT_SUBMIT;
    }
    void ComputePhase::setup() {
        if (state != State::BEFORE_SETUP)
            return;
        prepare();
        begin();
    }
    ComputePhase::SubmitResult ComputePhase::submit() {
        if (state != State::WAIT_SUBMIT)
            return SubmitResult::FAILED;
        auto buffers = manager.data_->command_buffer;
        if (buffers->current_buffer_idx != frame_slot)
            throw std::logic_error("Frame slot changed while recording");
        std::vector<vk::Semaphore> waits, signals;
        if (const auto& wait = work->wait_semaphore.ref())
            waits.push_back(wait->semaphores.at(frame_slot));
        if (const auto& signal = work->signal_semaphore.ref())
            signals.push_back(signal->semaphores.at(signal_index));
        else if (auto chain = buffers->acquired_swapchain.lock())
            signals.push_back(*chain->presentation_semaphores.at(signal_index));
        auto stages = vk::PipelineStageFlags(static_cast<std::uint32_t>(wait_stage));
        if (!stages && !waits.empty())
            throw std::invalid_argument("Semaphore wait stage cannot be empty");
        // 外部fenceで追跡している前の送信の結果を保存し、終了を確認できなければ記録を保ったまま拒否する。
        // 確定した保持はsnapshotの破棄で、この送信の状態を公開した後に解放する。
        impl::SubmissionSnapshot fence_users;
        if (const auto& external = work->external_fence) {
            if (external->fences.size() <= frame_slot || external->fences[frame_slot] != work->fence ||
                external->submissions.size() <= frame_slot)
                throw std::logic_error("Completion fence has been destroyed");
            fence_users.track(*external, frame_slot);
            fence_users.observe();
            fence_users.require_unused("Completion fence is still used by another submission");
        }
        auto command = buffers->command_buffers.at(frame_slot);
        auto device = manager.data_->device->device;
        try {
            command.end();
            device.resetFences(work->fence); // 画像の取得に成功するまでフェンスをリセットしない。
        } catch (...) {
            // 送信前の失敗では記録を破棄し、同じ内容を再びend・送信しない。
            ComputePhase::cancel();
            throw;
        }
        vk::SubmitInfo info{
            .waitSemaphoreCount = static_cast<std::uint32_t>(waits.size()), .pWaitSemaphores = waits.data(), .pWaitDstStageMask = &stages, .commandBufferCount = 1, .pCommandBuffers = &command, .signalSemaphoreCount = static_cast<std::uint32_t>(signals.size()), .pSignalSemaphores = signals.data()};
        const auto result = operation::submit_queue(manager.data_->graphics_queue, info, work->fence);
        const auto use = impl::submitted_use(result);
        buffers->recording = false;
        buffers->recording_submission.reset();
        // 投入されなかった記録は無効化する。resetに失敗した内容も、次の記録の前にbegin()がresetする。
        if (use == impl::SubmissionUse::NOT_SUBMITTED || use == impl::SubmissionUse::LOST)
            (void)operation::reset_command_buffer(command);
        impl::save_submit_result(*work, use);
        if (impl::in_use(*work)) {
            // 使用の終了を確認するまで、同じslotのcommand bufferとfenceを再利用しない。
            if (const auto& external = work->external_fence)
                external->submissions[frame_slot] = work;
            buffers->submissions.at(frame_slot) = work;
        }
        state = use == impl::SubmissionUse::IN_FLIGHT ? State::FINISH_SUBMIT : State::ERROR_;
        // phase・ring・結果の状態を公開してから、投入されなかった送信の保持を解放する。
        impl::release_completion_resources(*work);
        if (use != impl::SubmissionUse::IN_FLIGHT)
            throw std::runtime_error("Queue submission failed: " + vk::to_string(result));
        return SubmitResult::SUCCESS;
    }
    void ComputePhase::cancel() {
        if (state != State::WAIT_SUBMIT && state != State::BEFORE_SETUP)
            return;
        auto buffers = manager.data_->command_buffer;
        if (work && buffers->recording_submission == work) {
            buffers->recording = false;
            buffers->recording_submission.reset();
            // 記録を無効化してから、記録が参照する保持を解放する。
            // resetに失敗した内容は、次の記録の前にbegin()がresetし、送信には使わない。
            (void)operation::reset_command_buffer(buffers->command_buffers.at(frame_slot));
        }
        if (work)
            impl::cancel_submission(*work);
        state = State::ERROR_;
        // phase・ring・結果の状態を公開してから保持を解放する。
        if (work)
            impl::release_completion_resources(*work);
    }
    void ComputePhase::finish_noexcept() noexcept {
        try {
            if (std::uncaught_exceptions() > initial_exceptions)
                cancel();
            else
                submit();
        } catch (...) {
            ComputePhase::cancel();
            loggingln("Phase submission failed during destruction");
        }
    }
    ComputePhase::~ComputePhase() {
        finish_noexcept();
    }
    std::uint32_t ComputePhase::get_image_index() {
        return image_index;
    }

    DefaultPhase::DefaultPhase(CommandManager manager, SwapchainAccessor chain,
                               std::optional<SemaphoreHolder> available,
                               std::optional<SemaphoreHolder> finished,
                               std::optional<FenceHolder> fence, bool postpone)
        : ComputePhase(manager, available, finished, fence, true), swapchain(chain) {
        if (!postpone)
            setup();
    }
    void DefaultPhase::setup() {
        if (state != State::BEFORE_SETUP)
            return;
        if (!swapchain.data_ || !swapchain.data_->swap_chain ||
            swapchain.data_.owner()->device != manager.data_->device)
            throw std::invalid_argument("A swapchain is required");
        const auto& surface = swapchain.data_->surface;
        if (!surface || !surface->window || surface->window->closed)
            throw std::invalid_argument("Cannot acquire an image for a closed window");
        auto buffers = manager.data_->command_buffer;
        if (buffers->recording)
            throw std::logic_error("A phase is already recording");
        buffers->current_buffer_idx = (buffers->current_buffer_idx + 1) % buffers->command_buffers.size();
        prepare();
        const auto count = swapchain.data_->swap_chain_images.size();
        const auto& wait = work->wait_semaphore.ref();
        const auto& signal = work->signal_semaphore.ref();
        if (signal && signal->semaphores.size() < count)
            throw std::invalid_argument("Present semaphores must cover swapchain images");
        const auto queue = manager.data_->present_queue;
        const auto& parent = manager.data_->device;
        auto& chain_use = lifetime::prepare_wsi(swapchain.data_->wsi, parent);
        if (signal)
            lifetime::prepare_wsi(signal->wsi, parent);
        if ((signal && signal->wsi->queue && signal->wsi->queue != queue) ||
            (chain_use.queue && chain_use.queue != queue))
            throw std::logic_error("Presentation queue changed while still in use");
        auto device = manager.data_->device->device;
        if (!signal && swapchain.data_->presentation_semaphores.empty()) {
            std::vector<vk::UniqueSemaphore> semaphores;
            semaphores.reserve(count);
            for (std::size_t i = 0; i < count; ++i)
                semaphores.push_back(device.createSemaphoreUnique({}));
            swapchain.data_->presentation_semaphores = std::move(semaphores);
        }
        auto& acquire_use = wait ? lifetime::prepare_wsi(wait->wsi, parent) : chain_use;
        const auto slot = wait ? frame_slot : 0;
        if (acquire_use.acquire_fences.empty())
            acquire_use.acquire_fences.resize(wait ? wait->semaphores.size() : 1);
        auto& fence = acquire_use.acquire_fences.at(slot);
        auto acquired = operation::prepare_acquire_fence(device, fence);
        const auto available = wait ? wait->semaphores.at(frame_slot) : vk::Semaphore{};
        auto result = device.acquireNextImageKHR(swapchain.data_->swap_chain, UINT64_MAX, available, *acquired, &image_index);
        if (result == vk::Result::eErrorOutOfDateKHR) {
            recreate = true;
            ComputePhase::cancel();
            return;
        }
        if (result != vk::Result::eSuccess && result != vk::Result::eSuboptimalKHR)
            throw std::runtime_error("Swapchain acquire failed: " + vk::to_string(result));
        recreate = result == vk::Result::eSuboptimalKHR;
        _acquired = swapchain.data_;
        fence = std::move(acquired);
        if (!wait && operation::wait_fence(device, *fence, UINT64_MAX) != vk::Result::eSuccess)
            throw std::runtime_error("Swapchain acquire wait failed");
        if (signal)
            _present_signal.reserve(signal);
        signal_index = image_index;
        begin();
        buffers->acquired_image_index = image_index;
        buffers->acquired_swapchain = _acquired;
        impl::retain_until_completion(manager.get_buffer(), _acquired.owner());
    }
    std::uint32_t DefaultPhase::get_current_index() {
        return manager.get_current_buffer_idx();
    }
    DefaultPhase::SubmitResult DefaultPhase::submit_commands() {
        if (state == State::ERROR_ && recreate)
            return SubmitResult::WANT_RECREATE_SWAPCHAIN;
        try {
            return ComputePhase::submit();
        } catch (...) {
            // 再試行できない送信には present が続かない。投入が未確定なら Work の予約は残る。
            if (state == State::ERROR_)
                _present_signal.reset();
            throw;
        }
    }
    DefaultPhase::SubmitResult DefaultPhase::present() {
        if (state != State::FINISH_SUBMIT || _presented)
            return SubmitResult::FAILED;
        const auto& signal = _present_signal.ref();
        const auto finished = signal ? signal->semaphores.at(image_index) : *_acquired->presentation_semaphores.at(image_index);
        auto chain = _acquired->swap_chain;
        vk::PresentInfoKHR info{.waitSemaphoreCount = 1, .pWaitSemaphores = &finished, .swapchainCount = 1, .pSwapchains = &chain, .pImageIndices = &image_index};
        // graphics fence は present の wait を含まない。回収時に queue を確認する。
        const auto queue = manager.data_->present_queue;
        _acquired->wsi->queue = queue;
        if (signal)
            signal->wsi->queue = queue;
        auto result = queue.presentKHR(&info);
        _presented = true;
        _acquired = {};
        _present_signal.reset();
        if (recreate || result == vk::Result::eSuboptimalKHR || result == vk::Result::eErrorOutOfDateKHR)
            return SubmitResult::WANT_RECREATE_SWAPCHAIN;
        if (result != vk::Result::eSuccess)
            return SubmitResult::FAILED;
        return SubmitResult::SUCCESS;
    }
    DefaultPhase::SubmitResult DefaultPhase::submit() {
        if (state == State::ERROR_ && recreate)
            return SubmitResult::WANT_RECREATE_SWAPCHAIN;
        if (state == State::WAIT_SUBMIT && submit_commands() != SubmitResult::SUCCESS)
            return SubmitResult::FAILED;
        return present();
    }
    void DefaultPhase::cancel() {
        if (image_index == UINT32_MAX || _presented) {
            ComputePhase::cancel();
            return;
        }
        if (state == State::WAIT_SUBMIT) {
            // 途中の記録を破棄し、取得時のセマフォを消費して画像を画面表示に戻す。
            // 破棄した記録の完了状態はキャンセルのまま維持する。
            impl::SemaphoreUse available;
            if (const auto& wait = work->wait_semaphore.ref())
                available.reserve(wait);
            ComputePhase::cancel();
            prepare(available.ref(), _present_signal.ref());
            signal_index = image_index;
            begin();
            auto buffers = manager.data_->command_buffer;
            buffers->acquired_image_index = image_index;
            buffers->acquired_swapchain = _acquired;
            impl::retain_until_completion(manager.get_buffer(), _acquired.owner());
            vk::ImageMemoryBarrier barrier{
                .oldLayout = vk::ImageLayout::eUndefined, .newLayout = vk::ImageLayout::ePresentSrcKHR, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = _acquired->swap_chain_images.at(image_index), .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1}};
            buffers->command_buffers.at(frame_slot).pipelineBarrier(vk::PipelineStageFlagBits::eTopOfPipe, vk::PipelineStageFlagBits::eBottomOfPipe, {}, {}, {}, barrier);
            DefaultPhase::submit_commands(); // キャンセル時は派生クラスの終了コールバックを呼ばない。
        }
        if (state == State::FINISH_SUBMIT)
            present();
    }
    DefaultPhase::~DefaultPhase() {
        finish_noexcept();
    }
} // namespace VSL_NAMESPACE

VSL_NAMESPACE::DefaultPhaseStream VSL_NAMESPACE::ComputePhase::operator<<(std::shared_ptr<command::Command> cmd) {
    DefaultPhaseStream op{this->manager};
    op << cmd;
    return op;
}

VSL_NAMESPACE::DefaultPhaseStream VSL_NAMESPACE::ComputePhase::operator<<(std::shared_ptr<command::DelegateCommand> cmd) {
    DefaultPhaseStream op{this->manager};
    op << cmd;
    return op;
}

VSL_NAMESPACE::DefaultPhaseStream& VSL_NAMESPACE::DefaultPhaseStream::operator<<(std::shared_ptr<command::Command> cmd) {
    resolve_holder_require_ptr(cmd);
    cmd->invoke(manager.get_pool(), manager.get_buffer(), manager);
    return *this;
}

VSL_NAMESPACE::DefaultPhaseStream& VSL_NAMESPACE::DefaultPhaseStream::operator<<(std::shared_ptr<command::DelegateCommand> cmd) {
    resolve_holder_require_ptr(cmd);
    cmd->invoke(*this, manager.get_pool(), manager.get_buffer(), manager);
    return *this;
}

namespace VSL_NAMESPACE::impl {
    namespace {
        // 親のdevice・queue・command_poolを共有し、専用の1 slot command bufferを持つmanagerを作る。
        CommandManager make_exclusive_manager(CommandManager parent);

        CommandManager make_exclusive_manager(CommandManager parent) {
            if (!parent.data_ || !parent.data_->device || !parent.data_->command_pool)
                throw std::invalid_argument("Command manager is empty");
            auto buffer = parent.make_exclusive_buffer(1);
            auto data = std::make_shared<CommandManagerImpl>();
            data->device = parent.data_->device;
            data->command_pool = parent.data_->command_pool;
            data->command_buffer = std::move(buffer.data_);
            data->graphics_queue = parent.data_->graphics_queue;
            data->present_queue = parent.data_->present_queue;
            return CommandManager(std::move(data));
        }
    } // namespace

    ExclusiveSubmission::ExclusiveSubmission(CommandManager parent) : _phase(make_exclusive_manager(std::move(parent))) {}

    ExclusiveSubmission::~ExclusiveSubmission() {
        // Phaseの破棄による自動送信を行わない。送信済み・取消済みでは何もしない。
        _phase.cancel();
    }

    vk::CommandBuffer ExclusiveSubmission::command() const {
        if (_phase.state != ComputePhase::State::WAIT_SUBMIT)
            throw std::logic_error("Exclusive submission is not recording");
        return _phase.manager.data_->command_buffer->command_buffers.at(_phase.frame_slot);
    }

    void ExclusiveSubmission::submit_and_wait() {
        const auto completion = submit();
        if (!completion.wait(UINT64_MAX))
            throw std::runtime_error("Exclusive submission did not complete");
    }

    Completion ExclusiveSubmission::submit() {
        if (_phase.state != ComputePhase::State::WAIT_SUBMIT)
            throw std::logic_error("Exclusive submission is not recording");
        const auto completion = _phase.completion();
        // 投入の失敗は例外になり、成否が不明なWorkは専用ringのslotに残る。
        if (_phase.submit() != ComputePhase::SubmitResult::SUCCESS)
            throw std::logic_error("Exclusive submission was not submitted");
        return completion;
    }
} // namespace VSL_NAMESPACE::impl
