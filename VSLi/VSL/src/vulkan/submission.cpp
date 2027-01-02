#include "submission.hpp"
#include <VSL/operation/submission_ops.hpp>

#include <algorithm>
#include <exception>
#include <iterator>
#include <mutex>
#include <stdexcept>
#include <vector>

namespace VSL_NAMESPACE::impl {
    namespace {
        void publish(SubmissionWork& work, Completion::Status status) noexcept;
        bool finished(const SubmissionWork& work) noexcept;
        vk::Result query_fence(const SubmissionWork& work, std::uint64_t timeout) noexcept;
        void settle_native(SubmissionWork& work, vk::Result result) noexcept;
        void settle_after_idle(SubmissionWork& work, vk::Result idle) noexcept;
        void withdraw_unresolved(SubmissionWork& work) noexcept;
        void adopt_unresolved(SubmissionWork& work) noexcept;

        void publish(SubmissionWork& work, Completion::Status status) noexcept {
            if (work.result)
                work.result->status = status;
        }

        // GPUが使用せず、保持を解放できる状態か。記録中は保持を残す。
        bool finished(const SubmissionWork& work) noexcept {
            return work.use == SubmissionUse::NOT_SUBMITTED || work.use == SubmissionUse::IDLE ||
                   work.use == SubmissionUse::LOST;
        }

        // fenceを照会する。投入の成否が不明な送信のfenceはsignalされない場合があるため、blockしない。
        vk::Result query_fence(const SubmissionWork& work, std::uint64_t timeout) noexcept {
            if (timeout && work.use == SubmissionUse::IN_FLIGHT)
                return operation::wait_fence(work.device->device, work.fence, timeout);
            return operation::poll_fence(work.device->device, work.fence);
        }

        // 同期の観測結果を保存する。完了とdevice lostだけを使用の終了として扱う。
        void settle_native(SubmissionWork& work, vk::Result result) noexcept {
            if (!in_use(work))
                return;
            if (result == vk::Result::eSuccess) {
                work.use = SubmissionUse::IDLE;
                publish(work, Completion::Status::COMPLETE);
            } else if (result == vk::Result::eErrorDeviceLost) {
                work.use = SubmissionUse::LOST;
                publish(work, Completion::Status::CANCELLED);
            }
        }

        // device全体の完了を待った結果を保存する。投入済みの送信は完了し、成否が不明な送信はfenceで投入の有無を確かめる。
        void settle_after_idle(SubmissionWork& work, vk::Result idle) noexcept {
            if (!in_use(work) || (idle != vk::Result::eSuccess && idle != vk::Result::eErrorDeviceLost))
                return;
            if (idle == vk::Result::eErrorDeviceLost || work.use == SubmissionUse::IN_FLIGHT) {
                settle_native(work, idle);
                return;
            }
            // device全体の完了後もfenceがsignalされない送信は、queueへ投入されなかった。
            // 観測のエラーは投入されなかった証明にしない。
            const auto fence = operation::poll_fence(work.device->device, work.fence);
            if (fence == vk::Result::eNotReady)
                save_submit_result(work, SubmissionUse::NOT_SUBMITTED);
            else
                settle_native(work, fence);
        }

        // 使用の終了を確定したWorkを、Deviceのunresolvedから外す。
        // 呼び出し側がWorkを所有しているため、登録を外してもここでは破棄されない。
        void withdraw_unresolved(SubmissionWork& work) noexcept {
            if (!work.unresolved || in_use(work))
                return;
            std::shared_ptr<SubmissionWork> withdrawn;
            {
                const std::lock_guard lock(work.device->unresolved_mutex);
                for (auto* link = &work.device->unresolved_submissions; *link; link = &(*link)->unresolved_next)
                    if (link->get() == &work) {
                        withdrawn = std::move(*link);
                        *link = std::move(withdrawn->unresolved_next);
                        withdrawn->unresolved = false;
                        break;
                    }
            }
        }

        // 破棄するWorkの状態を新しいWorkへ移し、Deviceへ預ける。結果は新しいWorkを観測する。
        void adopt_unresolved(SubmissionWork& work) noexcept {
            try {
                auto adopted = std::make_shared<SubmissionWork>(std::move(work));
                if (adopted->result)
                    adopted->result->work = adopted;
                retain_unresolved(std::move(adopted));
            } catch (...) {
                // 確保に失敗した場合は、使用中の可能性がある実体を解放せずに終了する。
                std::terminate();
            }
        }

    } // namespace

    SemaphoreUse::~SemaphoreUse() {
        reset();
    }

    void SemaphoreUse::reserve(const SemaphoreRef& value) {
        if (_value || !value || !value.owner() || value->semaphores.empty())
            throw std::logic_error("Semaphore is destroyed or already reserved by this use");
        _value = value;
        ++_value->reservations;
    }

    void SemaphoreUse::reset() noexcept {
        if (_value) {
            --_value->reservations;
            _value = {};
        }
    }

    CompletionRetention::CompletionRetention(const CommandBuffer& buffer, std::size_t owners) {
        if (!buffer.data_)
            throw std::invalid_argument("CommandBuffer is empty");
        _work = buffer.data_->recording_submission;
        if (!_work)
            return;
        if (!buffer.data_->recording || _work->use != SubmissionUse::RECORDING || !_work->result ||
            _work->result->status != Completion::Status::PENDING)
            throw std::logic_error("Resource retention requires a recording phase");
        _restore = _work->completion_resources.size();
        // 単体は重複の検査後、追加が必要な場合だけ emplace_back で確保する。
        if (owners > 1)
            _work->completion_resources.reserve(_restore + owners);
        _reserved = owners;
    }

    CompletionRetention::~CompletionRetention() {
        if (!_work || _committed)
            return;
        auto& owners = _work->completion_resources;
        if (owners.size() > _restore)
            owners.erase(std::next(owners.begin(), static_cast<std::ptrdiff_t>(_restore)), owners.end());
    }

    SubmissionSnapshot::~SubmissionSnapshot() {
        for (const auto& work : _works)
            release_completion_resources(*work);
    }

    void SubmissionSnapshot::add(std::shared_ptr<SubmissionWork> work) {
        if (work && std::ranges::find(_works, work) == _works.end())
            _works.push_back(std::move(work));
    }

    void SubmissionSnapshot::track(const FenceImpl& fence, std::size_t index) {
        // 追跡はweakで、Workが破棄済みなら結果は確定している。
        if (index < fence.submissions.size())
            add(fence.submissions[index].lock());
    }

    void SubmissionSnapshot::observe() {
        for (const auto& work : _works)
            require_observed(observe_submission(*work, 0));
    }

    void SubmissionSnapshot::settle_device_idle(vk::Result idle) noexcept {
        for (const auto& work : _works) {
            settle_after_idle(*work, idle);
            withdraw_unresolved(*work);
        }
    }

    void SubmissionSnapshot::require_unused(const char* message) const {
        if (std::ranges::any_of(_works, [](const auto& work) { return in_use(*work); }))
            throw std::logic_error(message);
    }

    std::shared_ptr<SubmissionWork> make_submission_work(std::shared_ptr<LogicalDeviceImpl> device) {
        auto work = std::make_shared<SubmissionWork>();
        work->device = std::move(device);
        work->result->work = work;
        return work;
    }

    bool in_use(const SubmissionWork& work) noexcept {
        return work.use == SubmissionUse::IN_FLIGHT || work.use == SubmissionUse::UNKNOWN;
    }

    SubmissionUse submitted_use(vk::Result result) noexcept {
        switch (result) {
            case vk::Result::eSuccess:
                return SubmissionUse::IN_FLIGHT;
            case vk::Result::eErrorOutOfHostMemory:
            case vk::Result::eErrorOutOfDeviceMemory:
                return SubmissionUse::NOT_SUBMITTED; // 失敗した投入は資源と同期objectの状態を変えない。
            case vk::Result::eErrorDeviceLost:
                return SubmissionUse::LOST;
            default:
                return SubmissionUse::UNKNOWN;
        }
    }

    void save_submit_result(SubmissionWork& work, SubmissionUse use) noexcept {
        work.use = use;
        publish(work, in_use(work) ? Completion::Status::SUBMITTED : Completion::Status::CANCELLED);
    }

    void cancel_submission(SubmissionWork& work) noexcept {
        if (work.use == SubmissionUse::RECORDING)
            save_submit_result(work, SubmissionUse::NOT_SUBMITTED);
    }

    void release_completion_resources(SubmissionWork& work) noexcept {
        if (!finished(work))
            return;
        // 一覧を外してから破棄し、deleterが同じWorkを観測しても空の一覧だけを見る。
        const auto released = std::move(work.completion_resources);
        work.completion_resources.clear();
        work.wait_semaphore.reset();
        work.signal_semaphore.reset();
    }

    vk::Result observe_submission(SubmissionWork& work, std::uint64_t timeout) noexcept {
        if (!in_use(work))
            return vk::Result::eSuccess;
        const auto result = query_fence(work, timeout);
        settle_native(work, result);
        withdraw_unresolved(work);
        return result;
    }

    void require_observed(vk::Result result) {
        if (result != vk::Result::eSuccess && result != vk::Result::eNotReady && result != vk::Result::eTimeout &&
            result != vk::Result::eErrorDeviceLost)
            throw std::runtime_error("Submission completion observation failed: " + vk::to_string(result));
    }

    Completion::Status observe_result(std::shared_ptr<SubmissionImpl> result, std::uint64_t timeout) {
        if (result->status == Completion::Status::SUBMITTED)
            if (const auto work = result->work.lock()) {
                require_observed(observe_submission(*work, timeout));
                // 結果を保存してから保持を解放する。deleterが観測元のCompletionを代入・破棄しても、
                // このWorkと結果はここで所有しているため、同じ結果を返す。
                release_completion_resources(*work);
            }
        return result->status;
    }

    bool wait_until_unused(SubmissionWork& work) noexcept {
        cancel_submission(work);
        if (!in_use(work))
            return true;
        settle_native(work, query_fence(work, UINT64_MAX));
        if (!in_use(work))
            return true;
        // fenceで確認できない場合は、device全体の完了を待ってから使用の終了を確定する。
        settle_after_idle(work, operation::wait_device_idle(work.device->device));
        return !in_use(work);
    }

    void retain_unresolved(std::shared_ptr<SubmissionWork> work) noexcept {
        auto& device = *work->device;
        const std::lock_guard lock(device.unresolved_mutex);
        work->unresolved = true;
        work->unresolved_next = std::move(device.unresolved_submissions);
        device.unresolved_submissions = std::move(work);
    }

    void collect_unresolved(LogicalDeviceImpl& device, vk::Result idle) noexcept {
        std::shared_ptr<SubmissionWork> resolved;
        {
            const std::lock_guard lock(device.unresolved_mutex);
            auto* link = &device.unresolved_submissions;
            while (*link) {
                auto& work = **link;
                settle_after_idle(work, idle);
                if (in_use(work)) {
                    link = &work.unresolved_next;
                    continue;
                }
                auto taken = std::move(*link);
                *link = std::move(taken->unresolved_next);
                taken->unresolved = false;
                taken->unresolved_next = std::move(resolved);
                resolved = std::move(taken);
            }
        }
        // 登録を外して結果を公開した後で保持を解放し、Workの破棄でnative command bufferとpoolを解放する。
        while (resolved) {
            const auto work = std::move(resolved);
            resolved = std::move(work->unresolved_next);
            release_completion_resources(*work);
        }
    }

    std::size_t unresolved_count(LogicalDeviceImpl& device) noexcept {
        const std::lock_guard lock(device.unresolved_mutex);
        std::size_t count = 0;
        for (auto* work = device.unresolved_submissions.get(); work; work = work->unresolved_next.get())
            ++count;
        return count;
    }

    void ExclusiveSubmission::submit_and_wait_queue_idle() {
        const auto completion = submit();
        // 結果を確定する間、この送信のWorkを所有する。他の送信は対象にしない。
        const auto work = completion.data_->work.lock();
        if (!work)
            throw std::logic_error("Exclusive submission has no work");
        const auto idle = operation::wait_queue_idle(_phase.manager.data_->graphics_queue);
        // その他のエラーでは使用の終了を確認できないため、Workを専用ringのslotに残す。
        if (idle != vk::Result::eSuccess && idle != vk::Result::eErrorDeviceLost)
            throw std::runtime_error("Exclusive submission queue wait failed: " + vk::to_string(idle));
        // queueの完了でfenceもsignal済みのため、再照会せずに待機の結果で確定する。device lostは取消として保存する。
        settle_native(*work, idle);
        release_completion_resources(*work);
        if (idle != vk::Result::eSuccess)
            throw std::runtime_error("Exclusive submission did not complete: " + vk::to_string(idle));
    }

    SubmissionImpl::~SubmissionImpl() {
        if (observed_status)
            *observed_status = status == Completion::Status::PENDING ? Completion::Status::CANCELLED : status;
    }

    SubmissionWork::~SubmissionWork() {
        if (!result)
            return; // 移動先が送信の状態と予約を引き継いだ。
        // 使用の終了を確認できない場合は、保持している実体を解放せず、状態ごとDeviceへ預ける。
        if (!wait_until_unused(*this)) {
            adopt_unresolved(*this);
            return;
        }
        release_completion_resources(*this);
        if (command_pool && command_buffer && command_pool->command_pool)
            command_pool.owner()->device->device.freeCommandBuffers(command_pool->command_pool, 1, &command_buffer);
    }
} // namespace VSL_NAMESPACE::impl

namespace VSL_NAMESPACE {
    Completion::Status Completion::status() const {
        // 観測中の解放でこのCompletionが代入・破棄されても、入口で保存した結果を観測して返す。
        const auto result = data_;
        return result ? impl::observe_result(result, 0) : Status::CANCELLED;
    }

    bool Completion::ready() const {
        return status() == Status::COMPLETE;
    }

    bool Completion::wait(std::uint64_t timeout) const {
        const auto result = data_;
        return result && impl::observe_result(result, timeout) == Status::COMPLETE;
    }

    void Completion::retain(std::shared_ptr<void> resource) const {
        const auto work = data_ ? data_->work.lock() : nullptr;
        if (!work || data_->status != Status::PENDING || work->use != impl::SubmissionUse::RECORDING)
            throw std::logic_error("Resources must be retained before submission");
        // 明示した Work 寿命が優先する。追加に失敗しても使用完了までの保持は残す。
        work->resources.push_back(std::move(resource));
        const auto& owner = work->resources.back();
        std::erase_if(work->completion_resources, [&](const auto& held) {
            return !held.owner_before(owner) && !owner.owner_before(held);
        });
    }
} // namespace VSL_NAMESPACE
