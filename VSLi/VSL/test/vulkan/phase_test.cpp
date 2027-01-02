#include "support/vulkan_fixture.hpp"
#include "support/window_fixture.hpp"
#include "../../src/vulkan/submission.hpp"
#include <VSL/lifetime/direct.hpp>
#include <VSL/lifetime/wsi_retirement.hpp>
#include <VSL/operation/sync_ops.hpp>
#include <VSL/vulkan/commands/image_readback.hpp>
#include <array>
#include <functional>
#include <system_error>
namespace {
    struct RecordCommand : VSL_NAMESPACE::command::Command {
        std::shared_ptr<int> calls;
        explicit RecordCommand(std::shared_ptr<int> calls);
        void invoke(VSL_NAMESPACE::CommandPool, VSL_NAMESPACE::CommandBuffer, VSL_NAMESPACE::CommandManager) override;
    };

    struct RecordDelegate : VSL_NAMESPACE::command::DelegateCommand {
        std::shared_ptr<int> calls;
        explicit RecordDelegate(std::shared_ptr<int> calls);
        void invoke(VSL_NAMESPACE::DefaultPhaseStream& stream, VSL_NAMESPACE::CommandPool, VSL_NAMESPACE::CommandBuffer,
                    VSL_NAMESPACE::CommandManager manager) override;
    };

    using PhaseVulkanIntegrationTest = vsl_test::VulkanIntegrationTest;

    class PhaseCompletionVulkanIntegrationTest : public vsl_test::VulkanIntegrationTest {
        bool validate_vulkan() const override;
    };

    class PresentPhaseWindowIntegrationTest : public vsl_test::WindowIntegrationTest {
        bool validate_vulkan() const override;
    };

    struct VertexCountSource {
        std::size_t count;
        std::size_t get_vertex_size() { return count; }
        void invoke(VSL_NAMESPACE::CommandPool, VSL_NAMESPACE::CommandBuffer, VSL_NAMESPACE::CommandManager) {}
    };

    struct VertexCountConsumer {
        std::shared_ptr<std::optional<std::size_t>> received;
        void set_vertex_size(std::optional<std::size_t> value) { *received = value; }
        void invoke(VSL_NAMESPACE::CommandPool, VSL_NAMESPACE::CommandBuffer, VSL_NAMESPACE::CommandManager) {}
    };

    struct VertexCountDelegate : VSL_NAMESPACE::command::DelegateCommand, VSL_NAMESPACE::command::VertexSizeRequire {
        std::optional<std::size_t> received;
        void set_vertex_size(std::optional<std::size_t> value) override { received = value; }
        void invoke(VSL_NAMESPACE::DefaultPhaseStream&, VSL_NAMESPACE::CommandPool, VSL_NAMESPACE::CommandBuffer, VSL_NAMESPACE::CommandManager) override {}
    };

    struct IncrementVertexCount : VSL_NAMESPACE::command::Command,
                                  VSL_NAMESPACE::command::VertexSizeRequire,
                                  VSL_NAMESPACE::command::VertexSizeHolder {
        std::optional<std::size_t> input;
        void set_vertex_size(std::optional<std::size_t> count) override { input = count; }
        std::size_t get_vertex_size() override { return input.value_or(0) + 1; }
        void invoke(VSL_NAMESPACE::CommandPool, VSL_NAMESPACE::CommandBuffer, VSL_NAMESPACE::CommandManager) override {}
    };

    using Status = VSL_NAMESPACE::Completion::Status;
    using Use = VSL_NAMESPACE::impl::SubmissionUse;

    // native resetを呼ばずに記録を始める。RESET_COMMAND_BUFFERを持たないpoolで、取消時のreset失敗を再現する。
    struct RecordingWithoutReset : VSL_NAMESPACE::ComputePhase {
        explicit RecordingWithoutReset(VSL_NAMESPACE::CommandManager manager);
        void begin_without_reset();
    };

    // 観測で使用完了の保持が外れた時点でcallbackを呼ぶ送信。
    VSL_NAMESPACE::Completion submit_with_release(VSL_NAMESPACE::CommandManager manager, std::function<void()> on_release, std::optional<VSL_NAMESPACE::FenceHolder> fence);

    RecordCommand::RecordCommand(std::shared_ptr<int> calls) : calls(std::move(calls)) {}

    void RecordCommand::invoke(VSL_NAMESPACE::CommandPool, VSL_NAMESPACE::CommandBuffer, VSL_NAMESPACE::CommandManager) {
        ++*calls;
    }

    RecordDelegate::RecordDelegate(std::shared_ptr<int> calls) : calls(std::move(calls)) {}

    void RecordDelegate::invoke(VSL_NAMESPACE::DefaultPhaseStream& stream, VSL_NAMESPACE::CommandPool, VSL_NAMESPACE::CommandBuffer,
                                VSL_NAMESPACE::CommandManager manager) {
        EXPECT_EQ(stream.manager.data_, manager.data_);
        ++*calls;
    }

    TEST_F(PhaseVulkanIntegrationTest, PostponedSetupAndSubmissionFollowStateTransitions) {
        auto manager = make_manager();
        VSL_NAMESPACE::ComputePhase phase(manager, std::nullopt, std::nullopt, std::nullopt, true);
        EXPECT_EQ(phase.state, VSL_NAMESPACE::ComputePhase::State::BEFORE_SETUP);
        EXPECT_EQ(phase.submit(), VSL_NAMESPACE::ComputePhase::SubmitResult::FAILED);
        phase.setup();
        EXPECT_EQ(phase.state, VSL_NAMESPACE::ComputePhase::State::WAIT_SUBMIT);
        phase.setup();
        EXPECT_EQ(phase.state, VSL_NAMESPACE::ComputePhase::State::WAIT_SUBMIT);
        EXPECT_EQ(phase.submit(), VSL_NAMESPACE::ComputePhase::SubmitResult::SUCCESS);
        EXPECT_EQ(phase.state, VSL_NAMESPACE::ComputePhase::State::FINISH_SUBMIT);
        EXPECT_EQ(phase.submit(), VSL_NAMESPACE::ComputePhase::SubmitResult::FAILED);
        device.data_->device.waitIdle();
    }
    TEST_F(PhaseVulkanIntegrationTest, StreamsInvokeValueAndSharedCommandsAndDelegates) {
        auto calls = std::make_shared<int>(0);
        auto manager = make_manager();
        {
            auto phase = manager.start_phase<VSL_NAMESPACE::ComputePhase>();
            auto stream = phase << RecordCommand(calls);
            EXPECT_EQ(*calls, 1);
            stream << RecordCommand(calls) << RecordDelegate(calls);
            EXPECT_EQ(*calls, 3);
            stream << std::shared_ptr<VSL_NAMESPACE::command::Command>(std::make_shared<RecordCommand>(calls));
            stream << std::shared_ptr<VSL_NAMESPACE::command::DelegateCommand>(std::make_shared<RecordDelegate>(calls));
            EXPECT_EQ(*calls, 5);
            phase << std::shared_ptr<VSL_NAMESPACE::command::Command>(std::make_shared<RecordCommand>(calls));
            phase << std::shared_ptr<VSL_NAMESPACE::command::DelegateCommand>(std::make_shared<RecordDelegate>(calls));
            phase << RecordDelegate(calls);
            EXPECT_EQ(*calls, 8);
        }
        device.data_->device.waitIdle();
    }
    TEST_F(PhaseVulkanIntegrationTest, PostponedDefaultPhaseCanBeInspectedWithoutAcquiringAnImage) {
        auto manager = make_manager();
        VSL_NAMESPACE::DefaultPhase phase(manager, VSL_NAMESPACE::SwapchainAccessor{}, std::nullopt, std::nullopt, std::nullopt,
                                          true);
        EXPECT_EQ(phase.state, VSL_NAMESPACE::ComputePhase::State::BEFORE_SETUP);
        EXPECT_EQ(phase.get_current_index(), manager.get_current_buffer_idx());
        EXPECT_EQ(phase.submit(), VSL_NAMESPACE::ComputePhase::SubmitResult::FAILED);
        EXPECT_EQ(phase.get_image_index(), UINT32_MAX);
    }
} // namespace

namespace {

    bool PhaseCompletionVulkanIntegrationTest::validate_vulkan() const {
        return true;
    }

    TEST_F(PhaseCompletionVulkanIntegrationTest, RepeatedSubmissionsReuseBuffersWithoutExternalFenceOrIdle) {
        auto manager = make_manager();
        VSL_NAMESPACE::Completion previous;
        for (unsigned i = 0; i < 20; ++i) {
            VSL_NAMESPACE::ComputePhase phase(manager);
            if (previous)
                EXPECT_TRUE(previous.ready());
            auto token = phase.completion();
            EXPECT_EQ(token.status(), VSL_NAMESPACE::Completion::Status::PENDING);
            EXPECT_FALSE(token.wait(0));
            EXPECT_EQ(phase.submit(), VSL_NAMESPACE::ComputePhase::SubmitResult::SUCCESS);
            previous = token;
        }
        ASSERT_TRUE(previous.wait());
        EXPECT_EQ(previous.status(), VSL_NAMESPACE::Completion::Status::COMPLETE);
    }
    TEST_F(PhaseCompletionVulkanIntegrationTest, CancellationAndNestedRecordingDoNotSubmitOrResetActiveBuffer) {
        auto manager = make_manager();
        VSL_NAMESPACE::ComputePhase first(manager);
        EXPECT_THROW((VSL_NAMESPACE::ComputePhase(manager)), std::logic_error);
        auto cancelled = first.completion();
        first.cancel();
        EXPECT_EQ(cancelled.status(), VSL_NAMESPACE::Completion::Status::CANCELLED);
        EXPECT_FALSE(cancelled.wait(0));
        EXPECT_EQ(first.submit(), VSL_NAMESPACE::ComputePhase::SubmitResult::FAILED);
        VSL_NAMESPACE::ComputePhase next(manager);
        EXPECT_EQ(next.submit(), VSL_NAMESPACE::ComputePhase::SubmitResult::SUCCESS);
        EXPECT_TRUE(next.completion().wait());
    }
    TEST_F(PhaseCompletionVulkanIntegrationTest, OldCompletionRemainsCompleteWhenNativeFenceIsReused) {
        auto manager = make_manager();
        VSL_NAMESPACE::ComputePhase first(manager);
        auto original = first.completion();
        first.submit();
        VSL_NAMESPACE::ComputePhase second(manager);
        EXPECT_TRUE(original.ready());
        second.submit();
        EXPECT_TRUE(original.wait(0));
        EXPECT_TRUE(second.completion().wait());
    }
    TEST_F(PhaseCompletionVulkanIntegrationTest, SemaphoreDestroyRejectsEveryRecordingUntilTheLastCancel) {
        auto first = make_manager().independent(1);
        auto second = first.independent(1);
        VSL_NAMESPACE::SynchroManager sync(device);
        auto semaphore = sync.create_semaphore("shared");
        auto alias = semaphore;
        VSL_NAMESPACE::ComputePhase producer(first, std::nullopt, semaphore);
        VSL_NAMESPACE::ComputePhase consumer(second, semaphore);
        EXPECT_THROW(alias.destroy(), std::logic_error);
        consumer.cancel();
        EXPECT_THROW(sync.destroy_semaphore("shared"), std::logic_error);
        EXPECT_TRUE(sync.get_semaphore("shared"));
        EXPECT_EQ(semaphore.size(), 1u);
        producer.cancel();
        EXPECT_TRUE(sync.destroy_semaphore("shared"));
        EXPECT_EQ(alias.size(), 0u);
    }

    TEST_F(PhaseCompletionVulkanIntegrationTest, FailedSetupReleasesEarlierReservationsAndSubmitUsesTheOriginalSignal) {
        auto manager = make_manager().independent(1);
        VSL_NAMESPACE::SynchroManager sync(device);
        auto original = sync.create_semaphore("original");
        auto destroyed = sync.create_semaphore("destroyed");
        destroyed.destroy();
        EXPECT_THROW((VSL_NAMESPACE::ComputePhase(manager, original, destroyed)), std::logic_error);
        EXPECT_NO_THROW(original.destroy());

        original = sync.create_semaphore("original");
        auto other = sync.create_semaphore("other");
        VSL_NAMESPACE::ComputePhase phase(manager, std::nullopt, original);
        phase.calculation_finish = other;
        EXPECT_NO_THROW(other.destroy());
        EXPECT_THROW(original.destroy(), std::logic_error);
        ASSERT_EQ(phase.submit(), VSL_NAMESPACE::ComputePhase::SubmitResult::SUCCESS);
        EXPECT_THROW(original.destroy(), std::logic_error);
        ASSERT_TRUE(phase.completion().wait());
        EXPECT_NO_THROW(original.destroy());
    }

    TEST_F(PhaseCompletionVulkanIntegrationTest, SemaphoreReservationFollowsTheSubmissionOutcome) {
        VSL_NAMESPACE::SynchroManager sync(device);
        for (const auto use : {Use::IN_FLIGHT, Use::UNKNOWN, Use::NOT_SUBMITTED, Use::LOST}) {
            SCOPED_TRACE(static_cast<int>(use));
            auto signal = sync.create_semaphore("signal");
            auto work = VSL_NAMESPACE::impl::make_submission_work(device.data_);
            work->signal_semaphore.reserve(signal.data_);
            VSL_NAMESPACE::impl::save_submit_result(*work, use);
            VSL_NAMESPACE::impl::release_completion_resources(*work);
            if (use == Use::IN_FLIGHT || use == Use::UNKNOWN) {
                // 未確定の Work が移動しても、元の Work の破棄で予約を外さない。
                auto adopted = std::make_shared<VSL_NAMESPACE::impl::SubmissionWork>(std::move(*work));
                work = std::move(adopted);
                EXPECT_THROW(signal.destroy(), std::logic_error);
                EXPECT_EQ(signal.size(), 1u);
                VSL_NAMESPACE::impl::save_submit_result(*work, Use::LOST);
                VSL_NAMESPACE::impl::release_completion_resources(*work);
            }
            EXPECT_NO_THROW(signal.destroy());
            EXPECT_EQ(signal.size(), 0u);
        }
    }

    TEST_F(PhaseCompletionVulkanIntegrationTest, SubmitResultDecidesTheStatusAndReleaseOfCompletionResources) {
        const auto native = device.data_->device;
        struct Outcome {
            vk::Result submit;
            Use use;
            Status status;
            bool released;
        };
        int released = 0;
        for (const auto& outcome : std::array{Outcome{vk::Result::eErrorOutOfHostMemory, Use::NOT_SUBMITTED, Status::CANCELLED, true},
                                              Outcome{vk::Result::eErrorOutOfDeviceMemory, Use::NOT_SUBMITTED, Status::CANCELLED, true},
                                              Outcome{vk::Result::eErrorDeviceLost, Use::LOST, Status::CANCELLED, true},
                                              Outcome{vk::Result::eErrorUnknown, Use::UNKNOWN, Status::SUBMITTED, false},
                                              Outcome{vk::Result::eSuccess, Use::IN_FLIGHT, Status::SUBMITTED, false}}) {
            SCOPED_TRACE(vk::to_string(outcome.submit));
            released = 0;
            auto work = VSL_NAMESPACE::impl::make_submission_work(device.data_);
            // 破棄時の確認が停止しないよう、投入済みはsignal済み、成否不明は未signalの実fenceにする。
            const auto flags = outcome.use == Use::IN_FLIGHT ? vk::FenceCreateFlags(vk::FenceCreateFlagBits::eSignaled) : vk::FenceCreateFlags{};
            work->owned_fence = std::make_shared<vk::UniqueFence>(native.createFenceUnique(vk::FenceCreateInfo{.flags = flags}));
            work->fence = **work->owned_fence;
            work->completion_resources.emplace_back(new int(0), [&released](int* value) {
                delete value;
                ++released;
            });
            const auto use = VSL_NAMESPACE::impl::submitted_use(outcome.submit);
            EXPECT_EQ(use, outcome.use);
            VSL_NAMESPACE::impl::save_submit_result(*work, use);
            VSL_NAMESPACE::impl::release_completion_resources(*work);
            EXPECT_EQ(work->use, outcome.use);
            EXPECT_EQ(work->result->status, outcome.status);
            EXPECT_EQ(released, outcome.released ? 1 : 0);
            EXPECT_EQ(work->completion_resources.empty(), outcome.released);
            // 使用中のWorkは破棄時に終了を確定してから、一度だけ回収する。
            work.reset();
            EXPECT_EQ(released, 1);
        }
    }

    TEST_F(PhaseCompletionVulkanIntegrationTest, FailedDeviceIdleKeepsUnsettledWorkUntilItsEndIsSettledOnce) {
        const auto native = device.data_->device;
        // 保持の回収を数える。Workより長く生存させる。
        int released = 0;
        const auto make_work = [&](vk::Result submit, vk::FenceCreateFlags flags) {
            auto work = VSL_NAMESPACE::impl::make_submission_work(device.data_);
            work->owned_fence = std::make_shared<vk::UniqueFence>(native.createFenceUnique(vk::FenceCreateInfo{.flags = flags}));
            work->fence = **work->owned_fence;
            work->completion_resources.emplace_back(new int(0), [&released](int* value) {
                delete value;
                ++released;
            });
            VSL_NAMESPACE::impl::save_submit_result(*work, VSL_NAMESPACE::impl::submitted_use(submit));
            return work;
        };
        // 投入済みはsignal済みのfence、成否不明は投入されなかった未signalのfenceにする。
        auto in_flight = make_work(vk::Result::eSuccess, vk::FenceCreateFlagBits::eSignaled);
        auto unknown = make_work(vk::Result::eErrorUnknown, {});
        const auto add_both = [&](VSL_NAMESPACE::impl::SubmissionSnapshot& snapshot) {
            snapshot.add(in_flight);
            snapshot.add(unknown);
        };
        {
            VSL_NAMESPACE::impl::SubmissionSnapshot failed;
            add_both(failed);
            failed.settle_device_idle(vk::Result::eErrorOutOfHostMemory);
            EXPECT_THROW(failed.require_unused("Submission is still in use"), std::logic_error);
        }
        // idleの失敗では使用の終了を確定せず、状態と保持を残す。
        EXPECT_EQ(in_flight->use, Use::IN_FLIGHT);
        EXPECT_EQ(unknown->use, Use::UNKNOWN);
        EXPECT_EQ(in_flight->result->status, Status::SUBMITTED);
        EXPECT_EQ(unknown->result->status, Status::SUBMITTED);
        EXPECT_EQ(released, 0);
        {
            VSL_NAMESPACE::impl::SubmissionSnapshot settled;
            add_both(settled);
            settled.settle_device_idle(vk::Result::eSuccess);
            EXPECT_NO_THROW(settled.require_unused("Submission is still in use"));
            // 結果を先に確定し、保持はsnapshotの破棄で解放する。
            EXPECT_EQ(in_flight->use, Use::IDLE);
            EXPECT_EQ(unknown->use, Use::NOT_SUBMITTED);
            EXPECT_EQ(in_flight->result->status, Status::COMPLETE);
            EXPECT_EQ(unknown->result->status, Status::CANCELLED);
            EXPECT_EQ(released, 0);
        }
        EXPECT_EQ(released, 2);
        // 確定後の再確認・解放・破棄では、重ねて回収しない。
        {
            VSL_NAMESPACE::impl::SubmissionSnapshot again;
            add_both(again);
            again.settle_device_idle(vk::Result::eSuccess);
        }
        VSL_NAMESPACE::impl::release_completion_resources(*in_flight);
        VSL_NAMESPACE::impl::release_completion_resources(*unknown);
        in_flight.reset();
        unknown.reset();
        EXPECT_EQ(released, 2);
    }

    TEST_F(PhaseCompletionVulkanIntegrationTest, SubmittedWorkRetainsItsWaitAndSignalSemaphores) {
        auto manager = make_manager();
        // 寿命の検証に失敗しても使用中のハンドルを破棄しないよう、別の参照を保持する。
        std::shared_ptr<VSL_NAMESPACE::impl::ResourceHeader> available_owner, finished_owner;
        VSL_NAMESPACE::Completion completion;
        {
            VSL_NAMESPACE::SynchroManager synchronization(device);
            auto available = synchronization.create_semaphore("available", manager.get_buffer().get_size());
            auto finished = synchronization.create_semaphore("finished", manager.get_buffer().get_size());
            available_owner = available.data_.owner();
            finished_owner = finished.data_.owner();
            auto signal = available.data_->semaphores.at(manager.get_current_buffer_idx());
            manager.data_->graphics_queue.submit(vk::SubmitInfo{
                .signalSemaphoreCount = 1, .pSignalSemaphores = &signal});
            VSL_NAMESPACE::ComputePhase phase(manager, available, finished);
            completion = phase.completion();
            ASSERT_EQ(phase.submit(), VSL_NAMESPACE::ComputePhase::SubmitResult::SUCCESS);
        }
        EXPECT_GT(available_owner.use_count(), 1);
        EXPECT_GT(finished_owner.use_count(), 1);
        ASSERT_TRUE(completion.wait());
        EXPECT_EQ(available_owner.use_count(), 1);
        EXPECT_EQ(finished_owner.use_count(), 1);
        manager.wait_idle();
    }
    TEST_F(PhaseCompletionVulkanIntegrationTest, ExternalFenceWaitAndResetPreserveTheOriginalCompletion) {
        for (unsigned mode = 0; mode < 3; ++mode) {
            SCOPED_TRACE(mode);
            auto manager = make_manager();
            VSL_NAMESPACE::SynchroManager synchronization(device);
            auto fence = synchronization.create_fence("frames", manager.get_buffer().get_size(), true);
            VSL_NAMESPACE::ComputePhase first(manager, std::nullopt, std::nullopt, fence);
            auto original = first.completion();
            ASSERT_EQ(first.submit(), VSL_NAMESPACE::ComputePhase::SubmitResult::SUCCESS);
            if (mode == 0) {
                ASSERT_TRUE(fence.wait(first.frame_slot, UINT64_MAX));
                fence.reset(first.frame_slot);
            } else if (mode == 1) {
                ASSERT_TRUE(fence.wait());
                fence.reset();
            } else {
                // 別のAPIで完了を待ってから公開APIでリセットする場合も確かめる。
                ASSERT_EQ(device.data_->device.waitForFences(fence.data_->fences, true, UINT64_MAX), vk::Result::eSuccess);
                fence.reset(first.frame_slot);
            }
            EXPECT_TRUE(original.ready());
            EXPECT_TRUE(original.wait(0));
            // 回帰時にも破棄時のフェンス待ちが停止しないよう、再度シグナルを送る。
            manager.data_->graphics_queue.submit(vk::SubmitInfo{}, fence.data_->fences.at(first.frame_slot));
            ASSERT_TRUE(fence.wait(first.frame_slot, UINT64_MAX));
            fence.destroy();
            EXPECT_TRUE(original.ready());
        }
    }

    TEST_F(PhaseCompletionVulkanIntegrationTest, RetainedResourcesSurviveUntilCompletionTokenIsReleased) {
        auto manager = make_manager();
        std::weak_ptr<int> resource;
        {
            VSL_NAMESPACE::ComputePhase phase(manager);
            auto retained = std::make_shared<int>(7);
            resource = retained;
            phase.completion().retain(retained);
            retained.reset();
            EXPECT_FALSE(resource.expired());
            phase.submit();
            EXPECT_TRUE(phase.completion().wait());
        }
        {
            VSL_NAMESPACE::ComputePhase next(manager);
            next.cancel();
        }
        // 同じスロットへ再送信するまで、最後の送信がリソースを保持する。
        {
            VSL_NAMESPACE::ComputePhase next(manager);
            next.submit();
            next.completion().wait();
        }
        EXPECT_TRUE(resource.expired());
    }

    TEST_F(PhaseCompletionVulkanIntegrationTest, ResultObservesTheWorkOwnedByThePhaseAndFrameSlot) {
        auto manager = make_manager().independent(1);
        VSL_NAMESPACE::Completion result;
        std::weak_ptr<VSL_NAMESPACE::impl::SubmissionWork> work;
        {
            VSL_NAMESPACE::ComputePhase phase(manager);
            result = phase.completion();
            work = result.data_->work;
            ASSERT_FALSE(work.expired());
            EXPECT_EQ(manager.get_buffer().data_->recording_submission, work.lock());
            EXPECT_EQ(work.lock()->result, result.data_);
            ASSERT_EQ(phase.submit(), VSL_NAMESPACE::ComputePhase::SubmitResult::SUCCESS);
            EXPECT_FALSE(manager.get_buffer().data_->recording_submission);
        }
        // Phaseの破棄後は送信済みslotがWorkを所有する。
        EXPECT_EQ(manager.get_buffer().data_->submissions.at(0), work.lock());
        ASSERT_TRUE(result.wait());
        {
            VSL_NAMESPACE::ComputePhase next(manager);
            ASSERT_EQ(next.submit(), VSL_NAMESPACE::ComputePhase::SubmitResult::SUCCESS);
            ASSERT_TRUE(next.completion().wait());
        }
        // slotの再利用でWorkは破棄され、結果だけが完了を保つ。
        EXPECT_TRUE(work.expired());
        EXPECT_EQ(result.status(), VSL_NAMESPACE::Completion::Status::COMPLETE);
        EXPECT_TRUE(result.wait(0));
        EXPECT_THROW(result.retain(std::make_shared<int>(0)), std::logic_error);
    }
} // namespace

namespace {
    RecordingWithoutReset::RecordingWithoutReset(VSL_NAMESPACE::CommandManager manager)
        : ComputePhase(std::move(manager), std::nullopt, std::nullopt, std::nullopt, true) {}

    void RecordingWithoutReset::begin_without_reset() {
        prepare();
        auto buffers = manager.data_->command_buffer;
        buffers->command_buffers.at(frame_slot).begin(vk::CommandBufferBeginInfo{});
        buffers->recording = true;
        buffers->recording_slot = frame_slot;
        buffers->recording_submission = work;
        state = State::WAIT_SUBMIT;
    }

    VSL_NAMESPACE::Completion submit_with_release(VSL_NAMESPACE::CommandManager manager, std::function<void()> on_release, std::optional<VSL_NAMESPACE::FenceHolder> fence) {
        VSL_NAMESPACE::ComputePhase phase(manager, std::nullopt, std::nullopt, std::move(fence));
        {
            VSL_NAMESPACE::impl::CompletionRetention retention(manager.get_buffer(), 1);
            retention.add(std::shared_ptr<int>(new int(0), [on_release = std::move(on_release)](int* value) {
                delete value;
                on_release();
            }));
            retention.commit();
        }
        auto result = phase.completion();
        EXPECT_EQ(phase.submit(), VSL_NAMESPACE::ComputePhase::SubmitResult::SUCCESS);
        return result;
    }

    TEST_F(PhaseCompletionVulkanIntegrationTest, FenceResetAndDestroyAreRejectedUntilTheTrackedWorkIsObservedFinished) {
        const auto native = device.data_->device;
        const auto queue = native.getQueue(queue_family, 0);
        VSL_NAMESPACE::SynchroManager synchronization(device);
        auto fence = synchronization.create_fence("frames", 2, false);
        // 送信済みと同じ状態で、未signalのslot 0を追跡する。slot 1は追跡せずにsignalする。
        auto work = VSL_NAMESPACE::impl::make_submission_work(device.data_);
        work->external_fence = fence.data_;
        work->fence = fence.data_->fences.at(0);
        work->use = Use::UNKNOWN;
        work->result->status = Status::SUBMITTED;
        std::weak_ptr<int> held;
        {
            auto owner = std::make_shared<int>(0);
            held = owner;
            work->completion_resources.push_back(std::move(owner));
        }
        fence.data_->submissions.resize(2);
        fence.data_->submissions.at(0) = work;
        const VSL_NAMESPACE::Completion result{work->result};
        queue.submit(vk::SubmitInfo{}, fence.data_->fences.at(1));
        ASSERT_TRUE(fence.wait(1, UINT64_MAX));
        for (const auto use : {Use::IN_FLIGHT, Use::UNKNOWN}) {
            SCOPED_TRACE(static_cast<int>(use));
            work->use = use;
            EXPECT_THROW(fence.reset(0), std::logic_error);
            EXPECT_THROW(fence.reset(), std::logic_error);
            EXPECT_THROW(fence.destroy(), std::logic_error);
            // 全slotを先に確かめ、追跡していないslotもresetしない。登録とnative fenceも残す。
            EXPECT_EQ(native.getFenceStatus(fence.data_->fences.at(1)), vk::Result::eSuccess);
            EXPECT_EQ(fence.data_->fences.size(), 2u);
            EXPECT_TRUE(synchronization.get_fence("frames").has_value());
            EXPECT_EQ(result.status(), Status::SUBMITTED);
            EXPECT_FALSE(held.expired());
        }
        EXPECT_NO_THROW(fence.reset(1));
        // signalを投入してから送信済みへ戻し、fenceの観測が停止しないようにする。
        queue.submit(vk::SubmitInfo{}, fence.data_->fences.at(0));
        work->use = Use::IN_FLIGHT;
        ASSERT_TRUE(fence.wait(0, UINT64_MAX));
        // 終了を観測した送信は、結果を保存してから再利用・破棄できる。
        EXPECT_EQ(result.status(), Status::COMPLETE);
        EXPECT_TRUE(held.expired());
        EXPECT_NO_THROW(fence.reset());
        EXPECT_NO_THROW(fence.destroy());
        EXPECT_NO_THROW(fence.destroy());
        EXPECT_FALSE(synchronization.get_fence("frames").has_value());
        EXPECT_EQ(result.status(), Status::COMPLETE);
    }

    TEST_F(PhaseCompletionVulkanIntegrationTest, SubmissionWithAnExternalFenceKeepsTheRecordingWhileThePreviousUserIsUnfinished) {
        const auto native = device.data_->device;
        auto manager = make_manager().independent(1);
        VSL_NAMESPACE::SynchroManager synchronization(device);
        const auto fence = synchronization.create_fence("frames", 1, true);
        const auto handle = fence.data_->fences.at(0);
        VSL_NAMESPACE::ComputePhase phase(manager, std::nullopt, std::nullopt, fence);
        // 準備の後に、別の送信が同じslotのfenceを使い始めた状態にする。
        native.resetFences(handle);
        auto other = VSL_NAMESPACE::impl::make_submission_work(device.data_);
        other->external_fence = fence.data_;
        other->fence = handle;
        other->use = Use::UNKNOWN;
        other->result->status = Status::SUBMITTED;
        fence.data_->submissions.at(0) = other;
        const VSL_NAMESPACE::Completion previous{other->result};
        EXPECT_THROW(phase.submit(), std::logic_error);
        // 記録をend・破棄せずに残し、前の送信の終了を観測した後で送信できる。
        EXPECT_EQ(phase.state, VSL_NAMESPACE::ComputePhase::State::WAIT_SUBMIT);
        EXPECT_TRUE(manager.get_buffer().data_->recording);
        EXPECT_EQ(previous.status(), Status::SUBMITTED);
        native.getQueue(queue_family, 0).submit(vk::SubmitInfo{}, handle);
        ASSERT_EQ(native.waitForFences(handle, true, UINT64_MAX), vk::Result::eSuccess);
        EXPECT_EQ(phase.submit(), VSL_NAMESPACE::ComputePhase::SubmitResult::SUCCESS);
        EXPECT_EQ(previous.status(), Status::COMPLETE);
        EXPECT_TRUE(phase.completion().wait());
    }

    TEST_F(PhaseCompletionVulkanIntegrationTest, ReleaseDuringObservationDoesNotRereadAReassignedReceiver) {
        auto manager = make_manager().independent(1);
        const auto native = device.data_->device;
        VSL_NAMESPACE::Completion cancelled;
        {
            VSL_NAMESPACE::ComputePhase phase(manager);
            cancelled = phase.completion();
            phase.cancel();
        }
        // wait()中のdeleterが同じCompletionへ別の結果を代入しても、観測を始めた結果を返す。
        VSL_NAMESPACE::Completion observed;
        observed = submit_with_release(manager, [&] { observed = cancelled; }, std::nullopt);
        EXPECT_TRUE(observed.wait());
        EXPECT_EQ(observed, cancelled);
        // status()中のdeleterが観測元のCompletionを破棄しても、元の結果を返して終了する。
        std::optional<VSL_NAMESPACE::Completion> holder;
        holder = submit_with_release(manager, [&] { holder.reset(); }, std::nullopt);
        native.waitIdle();
        EXPECT_EQ(holder->status(), Status::COMPLETE);
        EXPECT_FALSE(holder.has_value());
        // fenceのreset中にdeleterがholderを別のfenceへ代入しても、入口のfenceだけをresetする。
        VSL_NAMESPACE::SynchroManager synchronization(device);
        const auto original = synchronization.create_fence("original", 1, true);
        const auto replacement = synchronization.create_fence("replacement", 1, true);
        auto receiver = original;
        const auto tracked = submit_with_release(manager, [&] { receiver = replacement; }, receiver);
        native.waitIdle();
        receiver.reset();
        EXPECT_EQ(receiver.data_, replacement.data_);
        EXPECT_EQ(native.getFenceStatus(original.data_->fences.at(0)), vk::Result::eNotReady);
        EXPECT_EQ(native.getFenceStatus(replacement.data_->fences.at(0)), vk::Result::eSuccess);
        EXPECT_EQ(tracked.status(), Status::COMPLETE);
    }

    TEST_F(PhaseCompletionVulkanIntegrationTest, UnresolvedWorkKeepsItsStateUntilItsEndIsObservedOnTheDevice) {
        const auto native = device.data_->device;
        auto manager = make_manager().independent(2);
        const auto pool = manager.data_->command_pool;
        const auto commands = manager.data_->command_buffer->command_buffers;
        // 破棄済みのfenceは検証layerがdriverを呼ばずに拒否するため、観測が常にエラーになる送信を作る。
        const auto rejected = native.createFence({});
        native.destroyFence(rejected);
        std::array<VSL_NAMESPACE::Completion, 2> results;
        std::array<std::weak_ptr<int>, 2> held;
        {
            auto& slots = manager.data_->command_buffer->submissions;
            slots.resize(results.size());
            for (std::size_t i = 0; i < slots.size(); ++i) {
                auto work = VSL_NAMESPACE::impl::make_submission_work(device.data_);
                work->fence = rejected;
                work->use = Use::UNKNOWN;
                work->result->status = Status::SUBMITTED;
                auto owner = std::make_shared<int>(static_cast<int>(i));
                held[i] = owner;
                work->completion_resources.push_back(std::move(owner));
                results[i] = VSL_NAMESPACE::Completion{work->result};
                slots[i] = std::move(work);
            }
        }
        expect_validation_abort("VUID-vkGetFenceStatus-fence-parameter");
        // ringを破棄しても、device全体の完了後の観測エラーを投入されなかった証明にしない。
        manager.data_.reset();
        EXPECT_EQ(VSL_NAMESPACE::impl::unresolved_count(*device.data_), 2u);
        for (std::size_t i = 0; i < results.size(); ++i) {
            SCOPED_TRACE(i);
            const auto work = results[i].data_->work.lock();
            ASSERT_TRUE(work);
            // Workの状態と、native command buffer・pool・保持をまとめたまま預ける。
            EXPECT_TRUE(work->unresolved);
            EXPECT_EQ(work->use, Use::UNKNOWN);
            EXPECT_EQ(work->command_pool, pool);
            EXPECT_EQ(work->command_buffer, commands.at(i));
            EXPECT_EQ(work->device, device.data_);
            // 観測のエラーは例外にし、結果と保持を変えない。
            EXPECT_THROW(results[i].status(), std::runtime_error);
            EXPECT_EQ(results[i].data_->status, Status::SUBMITTED);
            EXPECT_FALSE(held[i].expired());
        }
        EXPECT_GE(validation_abort_count(), 2u);
        // 観測できるfenceへ差し替える。slot 0は完了済み、slot 1は投入されなかった送信にする。
        {
            const auto complete = results[0].data_->work.lock();
            complete->owned_fence = std::make_shared<vk::UniqueFence>(native.createFenceUnique(vk::FenceCreateInfo{.flags = vk::FenceCreateFlagBits::eSignaled}));
            complete->fence = **complete->owned_fence;
            const auto unsubmitted = results[1].data_->work.lock();
            unsubmitted->owned_fence = std::make_shared<vk::UniqueFence>(native.createFenceUnique({}));
            unsubmitted->fence = **unsubmitted->owned_fence;
        }
        // 以降の検証エラーは通常どおり失敗にする。
        expect_validation_abort("");
        // 完了を観測した送信は結果を確定し、Deviceから外してcommand bufferとpoolごと回収する。
        EXPECT_TRUE(results[0].wait());
        EXPECT_TRUE(held[0].expired());
        EXPECT_TRUE(results[0].data_->work.expired());
        EXPECT_EQ(VSL_NAMESPACE::impl::unresolved_count(*device.data_), 1u);
        // 投入の成否が不明な送信は、fenceが未signalでも照会だけでは確定しない。
        EXPECT_EQ(results[1].status(), Status::SUBMITTED);
        EXPECT_FALSE(held[1].expired());
        // device全体の完了を確認すると、signalされない送信は投入されなかったと確定して回収する。
        make_manager().wait_idle();
        EXPECT_EQ(results[1].status(), Status::CANCELLED);
        EXPECT_TRUE(held[1].expired());
        EXPECT_TRUE(results[1].data_->work.expired());
        EXPECT_EQ(VSL_NAMESPACE::impl::unresolved_count(*device.data_), 0u);
        EXPECT_EQ(pool.owner().use_count(), 1);
    }

    TEST_F(PhaseCompletionVulkanIntegrationTest, ExclusiveSubmissionUsesItsOwnRingWithoutChangingTheRecordingParent) {
        auto manager = make_manager();
        const auto ring = manager.get_buffer().data_;
        // 親の状態の詳細はBufferの同期転送のテストで確かめ、ここでは記録中の親と併用できることだけを見る。
        VSL_NAMESPACE::ComputePhase parent(manager);
        const auto recording = ring->recording_submission;

        // 送信せずに終えた場合と記録中の例外では、送信せずに取り消して保持を解放する。
        for (const bool thrown : {false, true}) {
            SCOPED_TRACE(thrown);
            std::weak_ptr<int> held;
            VSL_NAMESPACE::Completion cancelled;
            const auto record = [&] {
                VSL_NAMESPACE::impl::ExclusiveSubmission transfer(manager);
                auto owner = std::make_shared<int>(0);
                held = owner;
                VSL_NAMESPACE::impl::retain_until_completion(transfer.manager().get_buffer(), owner);
                owner.reset();
                cancelled = transfer.manager().get_buffer().completion();
                if (thrown)
                    throw std::runtime_error("Recording failed");
            };
            if (thrown)
                EXPECT_THROW(record(), std::runtime_error);
            else
                record();
            EXPECT_EQ(cancelled.status(), Status::CANCELLED);
            EXPECT_TRUE(held.expired());
        }

        // 送信したWorkは、親と同じdevice・queue・poolを使う専用ringのslotが所有する。
        {
            VSL_NAMESPACE::impl::ExclusiveSubmission transfer(manager);
            auto exclusive = transfer.manager();
            EXPECT_NE(exclusive.data_, manager.data_);
            EXPECT_EQ(exclusive.data_->device, manager.data_->device);
            EXPECT_EQ(exclusive.data_->command_pool, manager.data_->command_pool);
            EXPECT_EQ(exclusive.data_->graphics_queue, manager.data_->graphics_queue);
            const auto exclusive_ring = exclusive.data_->command_buffer;
            EXPECT_NE(exclusive_ring, ring);
            EXPECT_EQ(exclusive_ring->command_buffers.size(), 1u);
            std::weak_ptr<int> held;
            {
                auto owner = std::make_shared<int>(0);
                held = owner;
                VSL_NAMESPACE::impl::retain_until_completion(exclusive.get_buffer(), owner);
            }
            // submitの前に、所有者を保持するのは専用のWorkだけになっている。
            ASSERT_FALSE(held.expired());
            const auto submitted = exclusive.get_buffer().completion();
            transfer.submit_and_wait();
            // 完了を確定した時点で、親とは独立に保持を回収する。
            EXPECT_EQ(submitted.status(), Status::COMPLETE);
            EXPECT_TRUE(held.expired());
            ASSERT_EQ(exclusive_ring->submissions.size(), 1u);
            EXPECT_EQ(exclusive_ring->submissions.front(), submitted.data_->work.lock());
            // 送信済みの記録は再送しない。
            EXPECT_THROW(transfer.submit_and_wait(), std::logic_error);
            EXPECT_THROW(transfer.submit_and_wait_queue_idle(), std::logic_error);
        }

        // 親の記録はその後も送信できる。
        EXPECT_EQ(ring->recording_submission, recording);
        EXPECT_EQ(parent.submit(), VSL_NAMESPACE::ComputePhase::SubmitResult::SUCCESS);
        EXPECT_TRUE(parent.completion().wait());
    }

    TEST_F(PhaseCompletionVulkanIntegrationTest, RecordingWhoseNativeResetFailedIsNotReusedAsACommand) {
        const auto native = device.data_->device;
        // RESET_COMMAND_BUFFERを持たないpoolでは、個別のresetを検証layerが拒否して失敗を返す。
        auto placed = VSL_NAMESPACE::lifetime::make_direct<VSL_NAMESPACE::impl::CommandPoolImpl, VSL_NAMESPACE::operation::CommandPoolRecipe>(
            VSL_NAMESPACE::impl::ResourceHeader{device.data_});
        VSL_NAMESPACE::impl::CommandPoolRef pool(*placed.value, std::move(placed.owner));
        pool->command_pool = native.createCommandPool(vk::CommandPoolCreateInfo{.queueFamilyIndex = queue_family});
        VSL_NAMESPACE::CommandBuffer ring(VSL_NAMESPACE::CommandPool{pool}, 1);
        auto data = std::make_shared<VSL_NAMESPACE::impl::CommandManagerImpl>();
        data->device = device.data_;
        data->command_pool = pool;
        data->command_buffer = ring.data_;
        data->graphics_queue = data->present_queue = native.getQueue(queue_family, 0);
        const VSL_NAMESPACE::CommandManager manager(data);
        std::weak_ptr<int> held;
        VSL_NAMESPACE::Completion cancelled;
        {
            RecordingWithoutReset phase(manager);
            phase.begin_without_reset();
            cancelled = phase.completion();
            {
                VSL_NAMESPACE::impl::CompletionRetention retention(ring, 1);
                const auto owner = std::make_shared<int>(0);
                held = owner;
                retention.add(owner);
                retention.commit();
            }
            expect_validation_abort("VUID-vkResetCommandBuffer-commandBuffer-00046");
            phase.cancel();
            EXPECT_EQ(validation_abort_count(), 1u);
            // resetに失敗しても状態と結果を公開して保持を解放し、記録した内容をend・送信しない。
            EXPECT_EQ(phase.state, VSL_NAMESPACE::ComputePhase::State::ERROR_);
            EXPECT_FALSE(ring.data_->recording);
            EXPECT_EQ(cancelled.status(), Status::CANCELLED);
            EXPECT_TRUE(held.expired());
            EXPECT_EQ(phase.submit(), VSL_NAMESPACE::ComputePhase::SubmitResult::FAILED);
        }
        // 次の記録は残った内容を引き継がない。resetに失敗した場合は記録を始めない。
        expect_validation_abort("VUID-vkResetCommandBuffer-commandBuffer-00046");
        EXPECT_THROW((VSL_NAMESPACE::ComputePhase(manager)), std::system_error);
        EXPECT_EQ(validation_abort_count(), 1u);
        EXPECT_FALSE(ring.data_->recording);
        EXPECT_FALSE(ring.data_->recording_submission);
    }
} // namespace

namespace {

    bool PresentPhaseWindowIntegrationTest::validate_vulkan() const {
        return true;
    }

    TEST_F(PresentPhaseWindowIntegrationTest, UsesAcquiredImageForFramebufferReadbackAndPresentAcrossFrames) {
        make_surface();
        ASSERT_FALSE(HasFatalFailure());
        if (!physical.data_->device.getSurfaceSupportKHR(queue_family, surface->data_->surface))
            GTEST_SKIP() << "Graphics queue cannot present";
        if (!(physical.data_->device.getSurfaceCapabilitiesKHR(surface->data_->surface).supportedUsageFlags & vk::ImageUsageFlagBits::eTransferSrc))
            GTEST_SKIP() << "Surface images cannot be read back";
        VSL_NAMESPACE::Swapchain chain(device, surface, std::nullopt, 64, 48,
                                       VSL_NAMESPACE::ImageType::COLOR_ATTACHMENT | VSL_NAMESPACE::ImageType::TRANSFER_SRC);
        VSL_NAMESPACE::RenderPass pass(chain);
        VSL_NAMESPACE::FrameBuffer target(chain, pass);
        auto manager = make_manager();
        auto bytes = std::size_t(chain.data_->extent.width) * chain.data_->extent.height * 4;
        VSL_NAMESPACE::StagingBuffer<VSL_NAMESPACE::MemoryType::TRANSFER_DESTINATION> destination(device, bytes);
        bool different_index = false;
        for (unsigned frame = 0; frame < 12; ++frame) {
            VSL_NAMESPACE::DefaultPhase phase(manager, chain); // セマフォやフェンスを外から渡さない。
            auto index = phase.get_image_index();
            different_index |= index != phase.get_current_index();
            auto begin = VSL_NAMESPACE::command::RenderPassBegin(pass, target);
            begin.clear_values[0] = VSL_NAMESPACE::ClearColor{1.f, 0.f, 0.f, 1.f};
            phase << begin << VSL_NAMESPACE::command::RenderPassEnd{}
                  << VSL_NAMESPACE::command::ImageReadback(&destination, chain.images.at(index), VSL_NAMESPACE::ImageLayout::PRESENT);
            EXPECT_EQ(phase.submit_commands(), VSL_NAMESPACE::ComputePhase::SubmitResult::SUCCESS);
            EXPECT_EQ(phase.present(), VSL_NAMESPACE::ComputePhase::SubmitResult::SUCCESS);
            ASSERT_TRUE(phase.completion().wait());
            auto mapped = destination.data();
            const bool bgra = chain.get_format().type() == VSL_NAMESPACE::data_format::FormatTypes::SRGB8_BGRA ||
                              chain.get_format().type() == VSL_NAMESPACE::data_format::FormatTypes::UNSIGNED_NORMALIZED8_BGRA;
            const auto* pixel = static_cast<const unsigned char*>(mapped.data);
            EXPECT_EQ(pixel[bgra ? 2 : 0], 255);
            EXPECT_EQ(pixel[1], 0);
            EXPECT_EQ(pixel[3], 255);
            EXPECT_EQ(phase.present(), VSL_NAMESPACE::ComputePhase::SubmitResult::FAILED);
        }
        // 画像の取得順がフレームのスロット順と一致する実装でも動作する。
        (void)different_index;
        device.data_->device.waitIdle();
    }
    TEST_F(PhaseCompletionVulkanIntegrationTest, DeferredAcquireNeedsItsOwnFenceAfterDeviceIdle) {
        auto manager = make_manager();
        const auto native = device.data_->device;
        vsl::SynchroManager sync(device);
        auto available = sync.create_semaphore("available");
        auto& use = vsl::lifetime::prepare_wsi(available.data_->wsi, device.data_);
        use.acquire_fences.push_back(native.createFenceUnique({}));
        const auto fence = *use.acquire_fences.front();
        const std::weak_ptr pending = available.data_->wsi;
        // 自動破棄で使用終了を確認できなかった直後から、実際の未 signal fence で再試行する。
        vsl::lifetime::defer_wsi(*available.data_);
        EXPECT_FALSE(available.data_->wsi);
        EXPECT_EQ(available.size(), 0u);
        manager.wait_idle();
        ASSERT_FALSE(pending.expired());
        native.getQueue(queue_family, 0).submit(vk::SubmitInfo{}, fence);
        manager.wait_idle();
        EXPECT_TRUE(pending.expired());
        EXPECT_FALSE(device.data_->unresolved_wsi);
    }

    TEST_F(PhaseCompletionVulkanIntegrationTest, FailedIdleKeepsSurfaceAndExcludesLaterRetirementsFromRetry) {
        auto manager = make_manager();
        auto chain = vsl_test::metadata_swapchain(device);
        chain->surface = std::make_shared<vsl::impl::SurfaceImpl>();
        chain->presentation_semaphores.push_back(device.data_->device.createSemaphoreUnique({}));
        const std::weak_ptr old_surface = chain->surface;
        vsl::lifetime::prepare_wsi(chain->wsi, device.data_);
        vsl::lifetime::defer_wsi(*chain);
        chain = {};
        auto first = vsl::lifetime::take_wsi(*device.data_);
        vsl::lifetime::settle_wsi(std::move(first), vk::Result::eErrorOutOfHostMemory);
        EXPECT_FALSE(old_surface.expired());

        auto retry = vsl::lifetime::take_wsi(*device.data_);
        auto next = vsl_test::metadata_swapchain(device);
        vsl::lifetime::prepare_wsi(next->wsi, device.data_);
        const std::weak_ptr later = next->wsi;
        vsl::lifetime::defer_wsi(*next);
        vsl::lifetime::settle_wsi(std::move(retry), vk::Result::eSuccess);
        EXPECT_TRUE(old_surface.expired());
        EXPECT_FALSE(later.expired());
        manager.wait_idle();
        EXPECT_TRUE(later.expired());
    }

    TEST_F(PresentPhaseWindowIntegrationTest, DeferredSwapchainKeepsItsSurfaceAfterTheFacadeIsGone) {
        make_surface();
        ASSERT_FALSE(HasFatalFailure());
        if (!physical.data_->device.getSurfaceSupportKHR(queue_family, surface->data_->surface))
            GTEST_SKIP() << "Graphics queue cannot present";
        auto manager = make_manager();
        const std::weak_ptr parent = surface->data_;
        const std::weak_ptr native = window->data_->native;
        {
            vsl::Swapchain chain(device, surface, std::nullopt, 64, 48);
            {
                vsl::DefaultPhase phase(manager, chain);
                // 取得済みの画像は close 後も返す。次の取得は native 呼び出し前に拒否する。
                ASSERT_TRUE(window->close());
                phase.cancel();
                ASSERT_TRUE(phase.completion().wait());
            }
            EXPECT_THROW((vsl::DefaultPhase(manager, chain)), std::invalid_argument);
            surface.reset();
            chain.images.clear();
            ASSERT_TRUE(chain.data_->wsi);
            vsl::lifetime::defer_wsi(*chain.data_);
            EXPECT_FALSE(chain.data_->swap_chain);
        }
        EXPECT_FALSE(parent.expired());
        EXPECT_FALSE(native.expired());
        manager.wait_idle();
        EXPECT_TRUE(parent.expired());
        EXPECT_TRUE(native.expired());
    }

    TEST_F(PresentPhaseWindowIntegrationTest, PresentUsesAcquiredGenerationEvenAfterAccessorReplacement) {
        make_surface();
        ASSERT_FALSE(HasFatalFailure());
        if (!physical.data_->device.getSurfaceSupportKHR(queue_family, surface->data_->surface))
            GTEST_SKIP() << "Graphics queue cannot present";
        auto manager = make_manager();
        vsl::DefaultPhase phase(manager, vsl::Swapchain(device, surface, std::nullopt, 64, 48));
        const std::weak_ptr generation = phase.swapchain.data_.owner();
        {
            vsl::RenderPass pass(phase.swapchain);
            vsl::FrameBuffer target(phase.swapchain, pass);
            phase << vsl::command::RenderPassBegin(pass, target) << vsl::command::RenderPassEnd{};
        }
        phase.swapchain = {};
        ASSERT_EQ(phase.submit_commands(), vsl::ComputePhase::SubmitResult::SUCCESS);
        ASSERT_TRUE(phase.completion().wait());
        EXPECT_FALSE(generation.expired());
        EXPECT_EQ(phase.present(), vsl::ComputePhase::SubmitResult::SUCCESS);
        EXPECT_TRUE(generation.expired());
    }

    TEST_F(PresentPhaseWindowIntegrationTest, CancelledAcquiredFrameCanBeFollowedByAnotherFrame) {
        make_surface();
        ASSERT_FALSE(HasFatalFailure());
        if (!physical.data_->device.getSurfaceSupportKHR(queue_family, surface->data_->surface))
            GTEST_SKIP() << "Graphics queue cannot present";
        VSL_NAMESPACE::Swapchain chain(device, surface, std::nullopt, 64, 48);
        VSL_NAMESPACE::RenderPass pass(chain);
        VSL_NAMESPACE::FrameBuffer target(chain, pass);
        auto manager = make_manager();
        {
            VSL_NAMESPACE::DefaultPhase phase(manager, chain);
            auto discarded = phase.completion();
            phase << VSL_NAMESPACE::command::RenderPassBegin(pass, target); // 終了コマンドを省略し、記録途中のキャンセルを確かめる。
            phase.swapchain = {};
            phase.cancel();
            EXPECT_EQ(discarded.status(), VSL_NAMESPACE::Completion::Status::CANCELLED);
            EXPECT_TRUE(phase.completion().wait());
        }
        {
            VSL_NAMESPACE::DefaultPhase phase(manager, chain);
            phase << VSL_NAMESPACE::command::RenderPassBegin(pass, target) << VSL_NAMESPACE::command::RenderPassEnd{};
            EXPECT_EQ(phase.submit(), VSL_NAMESPACE::ComputePhase::SubmitResult::SUCCESS);
            EXPECT_TRUE(phase.completion().wait());
        }
        device.data_->device.waitIdle();
    }
    TEST_F(PresentPhaseWindowIntegrationTest, PresentKeepsItsSignalAfterGraphicsCompletionAndAcrossCancel) {
        make_surface();
        ASSERT_FALSE(HasFatalFailure());
        if (!physical.data_->device.getSurfaceSupportKHR(queue_family, surface->data_->surface))
            GTEST_SKIP() << "Graphics queue cannot present";
        VSL_NAMESPACE::Swapchain chain(device, surface, std::nullopt, 64, 48);
        VSL_NAMESPACE::RenderPass pass(chain);
        VSL_NAMESPACE::FrameBuffer target(chain, pass);
        auto manager = make_manager().independent(1);
        VSL_NAMESPACE::SynchroManager sync(device);
        auto available = sync.create_semaphore("available");
        auto finished = sync.create_semaphore("finished", chain.get_swap_image_size());
        {
            VSL_NAMESPACE::DefaultPhase phase(manager, chain, available, finished);
            auto discarded = phase.completion();
            phase.cancel();
            EXPECT_EQ(discarded.status(), VSL_NAMESPACE::Completion::Status::CANCELLED);
            ASSERT_TRUE(phase.completion().wait());
        }
        VSL_NAMESPACE::DefaultPhase phase(manager, chain, available, finished);
        phase << VSL_NAMESPACE::command::RenderPassBegin(pass, target) << VSL_NAMESPACE::command::RenderPassEnd{};
        ASSERT_EQ(phase.submit_commands(), VSL_NAMESPACE::ComputePhase::SubmitResult::SUCCESS);
        ASSERT_TRUE(phase.completion().wait());
        EXPECT_NO_THROW(available.destroy());
        EXPECT_THROW(finished.destroy(), std::logic_error);
        ASSERT_TRUE(sync.get_semaphore("finished"));
        ASSERT_EQ(phase.present(), VSL_NAMESPACE::ComputePhase::SubmitResult::SUCCESS);
        ASSERT_TRUE(finished.data_->wsi);
        EXPECT_TRUE(finished.data_->wsi->queue);
        EXPECT_NO_THROW(finished.destroy());
        EXPECT_FALSE(finished.data_->wsi);
        EXPECT_EQ(finished.size(), 0u);
    }

    TEST_F(PresentPhaseWindowIntegrationTest, PresentDoesNotWaitForUnrelatedUnsignaledFrameFences) {
        make_surface();
        ASSERT_FALSE(HasFatalFailure());
        if (!physical.data_->device.getSurfaceSupportKHR(queue_family, surface->data_->surface))
            GTEST_SKIP() << "Graphics queue cannot present";
        VSL_NAMESPACE::Swapchain chain(device, surface, std::nullopt, 64, 48);
        VSL_NAMESPACE::RenderPass pass(chain);
        VSL_NAMESPACE::FrameBuffer target(chain, pass);
        auto manager = make_manager();
        VSL_NAMESPACE::SynchroManager synchronization(device);
        auto fences = synchronization.create_fence("frames", manager.get_buffer().get_size(), true);
        const auto next_slot = (manager.get_current_buffer_idx() + 1) % manager.get_buffer().get_size();
        const auto unrelated = (next_slot + 1) % manager.get_buffer().get_size();
        fences.reset(static_cast<std::uint32_t>(unrelated));
        VSL_NAMESPACE::DefaultPhase phase(manager, chain, std::nullopt, std::nullopt, fences);
        EXPECT_EQ(phase.get_current_index(), next_slot);
        phase << VSL_NAMESPACE::command::RenderPassBegin(pass, target) << VSL_NAMESPACE::command::RenderPassEnd{};
        EXPECT_EQ(phase.submit(), VSL_NAMESPACE::ComputePhase::SubmitResult::SUCCESS);
        EXPECT_TRUE(phase.completion().wait());
        EXPECT_FALSE(fences.wait(static_cast<std::uint32_t>(unrelated), 0));
        device.data_->device.waitIdle();
    }

} // namespace

namespace {
    TEST_F(PhaseVulkanIntegrationTest, ValueCommandsExportAndReceiveVertexCountsThroughTheirOwnRoles) {
        auto manager = make_manager();
        auto received = std::make_shared<std::optional<std::size_t>>(99);
        VSL_NAMESPACE::DefaultPhaseStream stream{manager};
        stream << VertexCountConsumer{received};
        EXPECT_FALSE(*received);
        stream << VertexCountSource{17} << VertexCountConsumer{received};
        EXPECT_EQ(stream.vertex_size, 17u);
        EXPECT_EQ(*received, 17u);
        stream << VertexCountSource{0} << VertexCountConsumer{received};
        EXPECT_EQ(*received, 0u);
    }
    TEST_F(PhaseVulkanIntegrationTest, ValueAndSharedDelegatesReceiveTheSameVertexCount) {
        auto manager = make_manager();
        VSL_NAMESPACE::DefaultPhaseStream stream{manager, 23};
        struct ValueDelegate {
            std::shared_ptr<std::optional<std::size_t>> received;
            void set_vertex_size(std::optional<std::size_t> value) { *received = value; }
            void invoke(VSL_NAMESPACE::DefaultPhaseStream&, VSL_NAMESPACE::CommandPool, VSL_NAMESPACE::CommandBuffer, VSL_NAMESPACE::CommandManager) {}
        };
        auto received = std::make_shared<std::optional<std::size_t>>();
        stream << ValueDelegate{received};
        EXPECT_EQ(*received, 23u);
        auto shared = std::make_shared<VertexCountDelegate>();
        stream << std::shared_ptr<VSL_NAMESPACE::command::DelegateCommand>(shared);
        EXPECT_EQ(shared->received, *received);
    }
} // namespace

namespace {
    TEST_F(PhaseVulkanIntegrationTest, CommandsConsumeThePreviousCountBeforeExportingTheirOwnCount) {
        auto manager = make_manager();
        VSL_NAMESPACE::DefaultPhaseStream value_stream{manager, 17};
        value_stream << IncrementVertexCount{};
        EXPECT_EQ(value_stream.vertex_size, 18u);
        auto command = std::make_shared<IncrementVertexCount>();
        VSL_NAMESPACE::DefaultPhaseStream shared_stream{manager, 17};
        shared_stream << std::shared_ptr<VSL_NAMESPACE::command::Command>(command);
        EXPECT_EQ(command->input, 17u);
        EXPECT_EQ(shared_stream.vertex_size, 18u);
        EXPECT_EQ(value_stream.vertex_size, shared_stream.vertex_size);
    }
} // namespace
