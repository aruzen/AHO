#include "support/vulkan_fixture.hpp"
#include "../../../src/vulkan/submission.hpp"
#include <VSL/vulkan/commands/copy_buffer.hpp>

namespace {
    class CopyBufferVulkanIntegrationTest : public vsl_test::VulkanIntegrationTest {
        bool validate_vulkan() const override;
    };

    using Native = vsl::Buffer<vsl::MemoryType::TRANSFER_SOURCE | vsl::MemoryType::TRANSFER_DESTINATION, vsl::MemoryProperty::HOST_VISIBLE>;

    // 一つのcontrol blockが複数のBufferを所有する構成。
    struct SharedOwner {
        vsl::impl::BufferRef first, second;
    };

    // ownerのcontrol blockを共有し、実体だけが異なるAccessor。
    vsl::BufferAccessor share_owner(const std::shared_ptr<SharedOwner>& owner, const vsl::impl::BufferRef& buffer);

    bool CopyBufferVulkanIntegrationTest::validate_vulkan() const {
        return true;
    }

    vsl::BufferAccessor share_owner(const std::shared_ptr<SharedOwner>& owner, const vsl::impl::BufferRef& buffer) {
        return vsl::BufferAccessor(vsl::impl::BufferRef(*buffer, std::shared_ptr<vsl::impl::ResourceHeader>(owner, buffer.owner().get())));
    }

    TEST_F(CopyBufferVulkanIntegrationTest, UnalignedRangesAndDeferredCommandsRetainTheOriginalBuffers) {
        auto manager = make_manager();
        Native destination(device, 8);
        auto mapping = destination.data();
        mapping.write(std::array<std::byte, 8>{});
        std::optional<vsl::command::CopyBuffer> copy;
        std::weak_ptr<vsl::impl::ResourceHeader> source_weak;
        {
            Native source(device, 8);
            source_weak = source.backend().owner();
            source.data().write(std::array<std::byte, 8>{std::byte{11}, std::byte{22}, std::byte{33}, std::byte{44}, std::byte{55}, std::byte{66}, std::byte{77}, std::byte{88}});
            copy.emplace(&source, &destination, 3, 1, 2, true);
        }
        ASSERT_FALSE(source_weak.expired());
        auto phase = manager.start_phase<vsl::ComputePhase>();
        copy->validate();
        phase << *copy;
        copy.reset();
        ASSERT_EQ(phase.submit(), vsl::ComputePhase::SubmitResult::SUCCESS);
        ASSERT_TRUE(phase.completion().wait());
        const auto bytes = mapping.read(8);
        EXPECT_EQ(bytes[1], std::byte{});
        EXPECT_EQ(bytes[2], std::byte{22});
        EXPECT_EQ(bytes[4], std::byte{44});
        EXPECT_EQ(bytes[5], std::byte{});
    }

    TEST_F(CopyBufferVulkanIntegrationTest, InvalidContractsAreRejectedBeforeRecording) {
        Native a(device, 8), b(device, 8);
        vsl::Buffer<vsl::MemoryType::UNIFORM_BUFFER, vsl::MemoryProperty::HOST_VISIBLE> wrong(device, 8);
        EXPECT_THROW((vsl::command::CopyBuffer(&a, &b, 0).validate()), std::out_of_range);
        EXPECT_THROW((vsl::command::CopyBuffer(&a, &b, 1, SIZE_MAX).validate()), std::out_of_range);
        EXPECT_THROW((vsl::command::CopyBuffer(&a, &b, 4, 0, 6).validate()), std::out_of_range);
        EXPECT_THROW((vsl::command::CopyBuffer(&a, &a, 4, 0, 2).validate()), std::invalid_argument);
        EXPECT_THROW((vsl::command::CopyBuffer(&wrong, &b, 4).validate()), std::invalid_argument);
        EXPECT_THROW((vsl::command::CopyBuffer(&a, &wrong, 4).validate()), std::invalid_argument);
        EXPECT_THROW((vsl::command::CopyBuffer(nullptr, &b, 4).validate()), std::invalid_argument);
        auto manager = make_manager();
        vsl::CommandBuffer empty(std::shared_ptr<vsl::impl::CommandBufferImpl>{});
        EXPECT_THROW(vsl::command::CopyBuffer(&a, &b, 4).invoke(manager.get_pool(), empty, manager), std::invalid_argument);
    }

    TEST_F(CopyBufferVulkanIntegrationTest, WorkKeepsBuffersWithoutWrappersUntilTheResultIsObservedComplete) {
        auto manager = make_manager();
        Native destination(device, 4);
        auto mapping = destination.data();
        mapping.write(std::array<std::byte, 4>{});
        const auto destination_owners = destination.backend().owner().use_count();
        std::weak_ptr<vsl::impl::ResourceHeader> source_weak;
        vsl::Completion result;
        {
            auto phase = manager.start_phase<vsl::ComputePhase>();
            {
                Native source(device, 4);
                source_weak = source.backend().owner();
                source.data().write(std::array<std::byte, 4>{std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}});
                phase << vsl::command::CopyBuffer(&source, &destination, 4, 0, 0, true);
            }
            // 元のBufferとコマンドを手放しても、記録中のWorkが保持する。
            EXPECT_FALSE(source_weak.expired());
            EXPECT_EQ(destination.backend().owner().use_count(), destination_owners + 1);
            result = phase.completion();
            ASSERT_EQ(phase.submit(), vsl::ComputePhase::SubmitResult::SUCCESS);
        }
        // Phaseを破棄しても、完了を観測するまでは送信済みslotのWorkが保持する。
        EXPECT_FALSE(source_weak.expired());
        ASSERT_TRUE(result.wait());
        // 結果とWorkが残っていても、使用完了で回収する保持は外れる。
        EXPECT_TRUE(source_weak.expired());
        EXPECT_EQ(destination.backend().owner().use_count(), destination_owners);
        const auto work = result.data_->work.lock();
        ASSERT_TRUE(work);
        EXPECT_TRUE(work->completion_resources.empty());
        EXPECT_EQ(result.status(), vsl::Completion::Status::COMPLETE);
        const auto bytes = mapping.read(4);
        EXPECT_EQ(bytes[0], std::byte{1});
        EXPECT_EQ(bytes[3], std::byte{4});
    }

    TEST_F(CopyBufferVulkanIntegrationTest, WaitIdleSettlesRingSubmissionsAndReleasesRetainedBuffers) {
        auto manager = make_manager();
        Native destination(device, 4);
        auto mapping = destination.data();
        mapping.write(std::array<std::byte, 4>{});
        const auto destination_owners = destination.backend().owner().use_count();
        std::weak_ptr<vsl::impl::ResourceHeader> source_weak;
        vsl::Completion result;
        {
            auto phase = manager.start_phase<vsl::ComputePhase>();
            {
                Native source(device, 4);
                source_weak = source.backend().owner();
                source.data().write(std::array<std::byte, 4>{std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}});
                phase << vsl::command::CopyBuffer(&source, &destination, 4, 0, 0, true);
            }
            result = phase.completion();
            ASSERT_EQ(phase.submit(), vsl::ComputePhase::SubmitResult::SUCCESS);
        }
        ASSERT_FALSE(source_weak.expired());
        manager.wait_idle();
        // Completionを照会せず、保存済みの結果と回収した保持を確かめる。
        EXPECT_TRUE(source_weak.expired());
        EXPECT_EQ(destination.backend().owner().use_count(), destination_owners);
        EXPECT_EQ(result.data_->status, vsl::Completion::Status::COMPLETE);
        const auto bytes = mapping.read(4);
        EXPECT_EQ(bytes[0], std::byte{1});
        EXPECT_EQ(bytes[3], std::byte{4});
    }

    TEST_F(CopyBufferVulkanIntegrationTest, SubmissionOnAnotherSlotLeavesThePreviousResultAndRetention) {
        auto manager = make_manager().independent(2);
        // 2つの送信は別のBufferを使う。同じBufferへの記録は前の使用を観測するため、slotの独立性の検査に混ぜない。
        Native first_source(device, 4), second_source(device, 4), destination(device, 4), second_destination(device, 4);
        auto mapping = destination.data();
        mapping.write(std::array<std::byte, 4>{});
        auto second_mapping = second_destination.data();
        second_mapping.write(std::array<std::byte, 4>{});
        first_source.data().write(std::array<std::byte, 4>{std::byte{11}, std::byte{12}, std::byte{13}, std::byte{14}});
        second_source.data().write(std::array<std::byte, 4>{std::byte{21}, std::byte{22}, std::byte{23}, std::byte{24}});
        const auto first_owners = first_source.backend().owner().use_count();
        vsl::Completion first;
        std::uint32_t first_slot = 0;
        {
            auto phase = manager.start_phase<vsl::ComputePhase>();
            first_slot = phase.frame_slot;
            phase << vsl::command::CopyBuffer(&first_source, &destination, 4, 0, 0, true);
            first = phase.completion();
            ASSERT_EQ(phase.submit(), vsl::ComputePhase::SubmitResult::SUCCESS);
        }
        manager.get_buffer().next();
        {
            auto phase = manager.start_phase<vsl::ComputePhase>();
            ASSERT_NE(phase.frame_slot, first_slot);
            phase << vsl::command::CopyBuffer(&second_source, &second_destination, 4, 0, 0, true);
            ASSERT_EQ(phase.submit(), vsl::ComputePhase::SubmitResult::SUCCESS);
            ASSERT_TRUE(phase.completion().wait());
        }
        // 別slotの送信と観測は、前の送信の結果・Work・保持を置き換えない。
        EXPECT_EQ(first.data_->status, vsl::Completion::Status::SUBMITTED);
        EXPECT_EQ(manager.get_buffer().data_->submissions.at(first_slot), first.data_->work.lock());
        EXPECT_EQ(first_source.backend().owner().use_count(), first_owners + 1);
        ASSERT_TRUE(first.wait());
        EXPECT_EQ(first_source.backend().owner().use_count(), first_owners);
        EXPECT_EQ(mapping.read(4)[0], std::byte{11});
        EXPECT_EQ(second_mapping.read(4)[0], std::byte{21});
    }

    TEST_F(CopyBufferVulkanIntegrationTest, CancellationReleasesRetainedBuffersBeforeThePhaseIsDestroyed) {
        auto manager = make_manager();
        Native destination(device, 4);
        const auto destination_owners = destination.backend().owner().use_count();
        std::weak_ptr<vsl::impl::ResourceHeader> source_weak;
        auto phase = manager.start_phase<vsl::ComputePhase>();
        {
            Native source(device, 4);
            source_weak = source.backend().owner();
            phase << vsl::command::CopyBuffer(&source, &destination, 4);
        }
        ASSERT_FALSE(source_weak.expired());
        const auto result = phase.completion();
        phase.cancel();
        // 記録を無効化してから回収し、PhaseとCompletionが残っていても保持しない。
        EXPECT_EQ(result.status(), vsl::Completion::Status::CANCELLED);
        EXPECT_TRUE(source_weak.expired());
        EXPECT_EQ(destination.backend().owner().use_count(), destination_owners);
        auto next = manager.start_phase<vsl::ComputePhase>();
        EXPECT_EQ(next.submit(), vsl::ComputePhase::SubmitResult::SUCCESS);
        EXPECT_TRUE(next.completion().wait());
    }

    TEST_F(CopyBufferVulkanIntegrationTest, AliasesOfOneControlBlockAreRetainedOnce) {
        auto manager = make_manager();
        Native first(device, 4), second(device, 4);
        auto owner = std::make_shared<SharedOwner>(SharedOwner{first.backend(), second.backend()});
        auto first_alias = share_owner(owner, owner->first);
        auto second_alias = share_owner(owner, owner->second);
        const auto owners = owner.use_count();
        auto phase = manager.start_phase<vsl::ComputePhase>();
        phase << vsl::command::CopyBuffer(&first_alias, &second_alias, 4) << vsl::command::CopyBuffer(&second_alias, &first_alias, 4);
        const auto work = manager.get_buffer().data_->recording_submission;
        ASSERT_TRUE(work);
        EXPECT_EQ(work->completion_resources.size(), 1u);
        EXPECT_EQ(owner.use_count(), owners + 1);
        phase.cancel();
        EXPECT_EQ(owner.use_count(), owners);
    }

    TEST_F(CopyBufferVulkanIntegrationTest, ValidatesBothEndsBeforeRegisteringPhysicalAndLogicalUses) {
        auto manager = make_manager();
        auto buffer = manager.get_buffer();
        Native a(device, 4), b(device, 4);
        const vsl::command::CopyBuffer copy(&a, &b, 4);
        auto logical = std::make_shared<vsl::ResourceUseState>();
        const vsl::ResourceUse source{a.backend().use_state(), a.backend().owner(), logical};
        auto owner = std::make_shared<int>(42);
        const vsl::ResourceUse destination{b.backend().use_state(), std::shared_ptr<void>(owner, nullptr), {}};
        EXPECT_THROW(copy.record(buffer, manager, {}, destination), std::logic_error);

        auto phase = manager.start_phase<vsl::ComputePhase>();
        const vsl::BufferAccessor unowned(vsl::impl::BufferRef(*a.backend(), {}));
        EXPECT_THROW(vsl::command::CopyBuffer(&unowned, &b, 4).record(buffer, manager, source, destination), std::invalid_argument);
        auto invalid = manager;
        invalid.data_.reset();
        EXPECT_THROW(copy.record(buffer, invalid, source, destination), std::invalid_argument);
        EXPECT_FALSE(logical->busy());
        EXPECT_FALSE(source.state->busy());
        EXPECT_FALSE(destination.state->busy());
        const auto work = buffer.data_->recording_submission;
        EXPECT_TRUE(work->completion_resources.empty());
        copy.record(buffer, manager, source, destination);
        // nullptr を指す alias も所有者を持つ。送信元の同じ所有者は一度だけ登録する。
        EXPECT_EQ(work->completion_resources.size(), 3u);
        EXPECT_EQ(owner.use_count(), 3);
        EXPECT_TRUE(logical->busy());
        EXPECT_TRUE(source.state->busy());
        EXPECT_TRUE(destination.state->busy());
        phase.cancel();
        EXPECT_EQ(owner.use_count(), 2);
        EXPECT_FALSE(logical->busy());
        EXPECT_FALSE(source.state->busy());
        EXPECT_FALSE(destination.state->busy());
    }

    TEST_F(CopyBufferVulkanIntegrationTest, FailedRegistrationReleasesItsReferences) {
        auto manager = make_manager();
        Native a(device, 4), b(device, 4);
        const auto owners = a.backend().owner().use_count();
        auto phase = manager.start_phase<vsl::ComputePhase>();
        const auto buffer = manager.get_buffer();
        {
            vsl::impl::CompletionRetention retention(buffer, 1);
            retention.add(a.backend().owner());
            EXPECT_EQ(a.backend().owner().use_count(), owners + 1);
            EXPECT_THROW(retention.add(b.backend().owner()), std::logic_error);
        }
        // commitしなかった登録は、予約前の状態へ戻す。
        EXPECT_EQ(a.backend().owner().use_count(), owners);
        EXPECT_TRUE(buffer.data_->recording_submission->completion_resources.empty());
        phase.cancel();
    }
} // namespace
