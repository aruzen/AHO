#include "support/vulkan_fixture.hpp"
#include "../../src/vulkan/submission.hpp"
#include <limits>

namespace {
    using CommandVulkanIntegrationTest = vsl_test::VulkanIntegrationTest;
    class CommandRangeVulkanIntegrationTest : public vsl_test::VulkanIntegrationTest {
        bool validate_vulkan() const override { return true; }
    };
    TEST_F(CommandRangeVulkanIntegrationTest, OutOfRangeResetIsRejectedAndValidBuffersRemainUsable) {
        auto pool = make_pool();
        vsl::CommandBuffer buffers(pool, 2);
        const auto handles = buffers.data_->command_buffers;
        for (const auto index : {2u, std::numeric_limits<std::uint32_t>::max()})
            EXPECT_THROW(buffers.reset(index), std::out_of_range);
        EXPECT_EQ(buffers.data_->command_buffers, handles);
        EXPECT_EQ(buffers.get_current_buffer_idx(), 0u);
        EXPECT_NO_THROW(buffers.reset(0));
        EXPECT_NO_THROW(buffers.reset(1));
        EXPECT_NO_THROW(buffers.reset());
    }
    TEST_F(CommandRangeVulkanIntegrationTest, PublicResetRejectsRecordingAndUnfinishedSlotsBeforeResettingAny) {
        const auto native = device.data_->device;
        auto manager = make_manager().independent(2);
        auto ring = manager.get_buffer();
        // slot 1は投入の成否が不明な送信が使い得る状態にし、未signalのfenceで追跡する。
        const auto fence = std::make_shared<vk::UniqueFence>(native.createFenceUnique({}));
        auto work = vsl::impl::make_submission_work(device.data_);
        work->owned_fence = fence;
        work->fence = **fence;
        work->use = vsl::impl::SubmissionUse::UNKNOWN;
        work->result->status = vsl::Completion::Status::SUBMITTED;
        const vsl::Completion result{work->result};
        ring.data_->submissions.resize(2);
        ring.data_->submissions.at(1) = std::move(work);
        // slot 0を手動で記録中にする。確認より先にresetすると、続くend()を検証layerが拒否する。
        const auto first = ring.data_->command_buffers.at(0);
        first.begin(vk::CommandBufferBeginInfo{});
        EXPECT_THROW(ring.reset(1), std::logic_error);
        EXPECT_THROW(ring.reset(), std::logic_error);
        first.end();
        EXPECT_NO_THROW(ring.reset(0));
        EXPECT_EQ(result.status(), vsl::Completion::Status::SUBMITTED);
        // 終了を観測した送信は、結果を保存してからresetできる。
        native.getQueue(queue_family, 0).submit(vk::SubmitInfo{}, **fence);
        ASSERT_EQ(native.waitForFences(**fence, true, UINT64_MAX), vk::Result::eSuccess);
        EXPECT_NO_THROW(ring.reset(1));
        EXPECT_EQ(result.status(), vsl::Completion::Status::COMPLETE);
        EXPECT_NO_THROW(ring.reset());
        // Phaseが記録中のslotはresetせず、記録を保ったまま送信できる。
        {
            auto phase = manager.start_phase<vsl::ComputePhase>();
            EXPECT_THROW(ring.reset(phase.frame_slot), std::logic_error);
            EXPECT_THROW(ring.reset(), std::logic_error);
            EXPECT_EQ(phase.submit(), vsl::ComputePhase::SubmitResult::SUCCESS);
            EXPECT_TRUE(phase.completion().wait());
        }
        EXPECT_NO_THROW(ring.reset());
    }
    TEST_F(CommandRangeVulkanIntegrationTest, ExclusiveBufferCountCannotBeTruncatedToOne) {
        if constexpr (sizeof(std::size_t) <= sizeof(std::uint32_t)) {
            GTEST_SKIP() << "size_t has no values above uint32_t";
        } else {
            auto manager = make_manager();
            const auto count = std::size_t{std::numeric_limits<std::uint32_t>::max()} + 2;
            EXPECT_THROW(manager.make_exclusive_buffer(count), std::length_error);
            auto valid = manager.make_exclusive_buffer(1);
            EXPECT_EQ(valid.get_size(), 1u);
            EXPECT_NO_THROW(valid.reset(0));
        }
    }
    TEST_F(CommandVulkanIntegrationTest, DefaultBufferCountAgreesAcrossTheCallerAndLibrary) {
        struct RestoreCount {
            std::uint32_t previous = vsl::DEFAULT_BUFFER_SIZE;
            ~RestoreCount() { vsl::DEFAULT_BUFFER_SIZE = previous; }
        } restore;
        auto pool = make_pool();
        for (const auto count : {1u, 2u}) {
            vsl::DEFAULT_BUFFER_SIZE = count;
            vsl::CommandBuffer direct(pool);
            auto manager = make_manager();
            EXPECT_EQ(direct.get_size(), count);
            EXPECT_EQ(manager.get_buffer().get_size(), count);
            vsl::CommandBuffer explicit_count(pool, 4);
            EXPECT_EQ(explicit_count.get_size(), 4u);
        }
    }
    TEST_F(CommandVulkanIntegrationTest, PoolAndBuffersShareExpectedOwnerAndCanReset) {
        auto pool = make_pool();
        vsl::CommandPool borrowed(pool.data_);
        EXPECT_EQ(borrowed.data_, pool.data_);
        vsl::CommandBuffer buffers(pool, 2);
        EXPECT_EQ(buffers.get_size(), 2u);
        EXPECT_EQ(buffers.get_current_buffer_idx(), 0u);
        EXPECT_EQ(buffers.data_->command_pool, pool.data_);
        vsl::CommandBuffer shared(buffers.data_);
        EXPECT_EQ(shared.data_, buffers.data_);
        buffers.reset(0);
        buffers.reset();
        EXPECT_EQ(shared.get_current_buffer_idx(), 0u);
    }
    TEST_F(CommandVulkanIntegrationTest, NextCyclesThroughEveryBufferAndSharedViewsObserveTheSameIndex) {
        auto pool = make_pool();
        vsl::CommandBuffer buffers(pool, 3);
        vsl::CommandBuffer shared(buffers.data_);
        for (const auto expected : {1u, 2u, 0u, 1u}) {
            buffers.next();
            EXPECT_EQ(buffers.get_current_buffer_idx(), expected);
            EXPECT_EQ(shared.get_current_buffer_idx(), expected);
            EXPECT_EQ(buffers.get_size(), 3u);
        }
    }
    TEST_F(CommandVulkanIntegrationTest, NextOnASingleBufferAndManagerViewsPreservesOwnership) {
        auto manager = make_manager();
        auto single = manager.make_exclusive_buffer();
        single.next();
        single.next();
        EXPECT_EQ(single.get_current_buffer_idx(), 0u);
        auto current = manager.get_buffer();
        current.next();
        EXPECT_EQ(manager.get_current_buffer_idx(), 1u);
        EXPECT_EQ(manager.get_buffer().data_, current.data_);
    }
    TEST_F(CommandVulkanIntegrationTest, ManagerAccessorsAndExclusiveBuffersPreserveOwnership) {
        auto manager = make_manager();
        vsl::CommandManager shared(manager.data_);
        EXPECT_EQ(shared.data_, manager.data_);
        EXPECT_EQ(manager.get_pool().data_, manager.data_->command_pool);
        EXPECT_EQ(manager.get_buffer().data_, manager.data_->command_buffer);
        EXPECT_EQ(manager.get_current_buffer_idx(), manager.get_buffer().get_current_buffer_idx());
        auto exclusive = manager.make_exclusive_buffer(2);
        EXPECT_EQ(exclusive.get_size(), 2u);
        EXPECT_NE(exclusive.data_, manager.get_buffer().data_);
        EXPECT_EQ(exclusive.data_->command_pool, manager.get_pool().data_);
        EXPECT_NE(exclusive.data_->command_buffers[0], manager.get_buffer().data_->command_buffers[0]);
    }
    struct CommandShape {
        void invoke(vsl::CommandPool, vsl::CommandBuffer, vsl::CommandManager);
    };
    struct DelegateShape {
        void invoke(vsl::DefaultPhaseStream&, vsl::CommandPool, vsl::CommandBuffer, vsl::CommandManager);
    };
    static_assert(vsl::command::is_command<CommandShape>);
    static_assert(!vsl::command::is_command<DelegateShape>);
    static_assert(vsl::command::is_delegate_command<DelegateShape>);
    static_assert(!vsl::command::is_delegate_command<int>);
} // namespace

namespace {
    struct DestructionProbe : vsl::command::Command, vsl::command::DelegateCommand, vsl::command::PipelineHolder, vsl::command::PipelineRequire, vsl::command::VertexSizeHolder, vsl::command::VertexSizeRequire {
        int& destroyed;
        explicit DestructionProbe(int& destroyed) : destroyed(destroyed) {}
        ~DestructionProbe() { ++destroyed; }
        void invoke(vsl::CommandPool, vsl::CommandBuffer, vsl::CommandManager) override {}
        void invoke(vsl::DefaultPhaseStream&, vsl::CommandPool, vsl::CommandBuffer,
                    vsl::CommandManager) override {}
        vsl::PipelineAccessor get_pipeline() override { return {}; }
        void set_pipeline(std::optional<vsl::PipelineAccessor>) override {}
        std::size_t get_vertex_size() override { return 0; }
        void set_vertex_size(std::optional<std::size_t>) override {}
    };
    template<class T>
    class CommandInterfaceLifetimeTest : public testing::Test {};
    using CommandInterfaces = testing::Types<vsl::command::Command, vsl::command::DelegateCommand,
                                             vsl::command::PipelineHolder, vsl::command::PipelineRequire,
                                             vsl::command::VertexSizeHolder, vsl::command::VertexSizeRequire>;
    TYPED_TEST_SUITE(CommandInterfaceLifetimeTest, CommandInterfaces);
    TYPED_TEST(CommandInterfaceLifetimeTest, UniqueOwnershipThroughTheBaseDestroysTheCompleteCommandOnce) {
        static_assert(std::has_virtual_destructor_v<TypeParam>);
        static_assert(std::is_copy_constructible_v<DestructionProbe>);
        static_assert(std::is_move_constructible_v<DestructionProbe>);
        int destroyed = 0;
        {
            std::unique_ptr<TypeParam> base = std::make_unique<DestructionProbe>(destroyed);
            EXPECT_EQ(destroyed, 0);
        }
        EXPECT_EQ(destroyed, 1);
    }
} // namespace

namespace {
    using CommandResourceVulkanIntegrationTest = vsl_test::VulkanIntegrationTest;
    TEST_F(CommandResourceVulkanIntegrationTest, RepeatedVertexAndIndexBindingsShareOneCompletionOwner) {
        using Shared = vsl::StagingBuffer<vsl::MemoryType::VERTEX_BUFFER | vsl::MemoryType::INDEX_BUFFER>;
        auto manager = make_manager();
        auto phase = manager.start_phase<vsl::ComputePhase>();
        const auto commands = manager.get_buffer();
        const auto work = commands.data_->recording_submission;
        const auto before = work->completion_resources.size();
        const auto legacy = work->resources.size();
        std::weak_ptr<vsl::impl::ResourceHeader> owner;
        {
            Shared source(device, 16);
            owner = source.backend().owner();
            phase << vsl::command::BindVertexBuffer(source, source);
            EXPECT_THROW(source.copy(7u), std::logic_error);
            phase << vsl::command::BindIndexBuffer(source);
            phase << vsl::command::BindVertexBufferAt(0, source)
                  << vsl::command::BindIndexBufferAt(source, vsl::command::IndexType::UINT32);
            EXPECT_EQ(work->completion_resources.size(), before + 1);
            EXPECT_EQ(work->resources.size(), legacy);
        }
        ASSERT_FALSE(owner.expired());
        ASSERT_EQ(phase.submit(), vsl::ComputePhase::SubmitResult::SUCCESS);
        ASSERT_TRUE(phase.completion().wait());
        EXPECT_TRUE(owner.expired());
    }
    TEST_F(CommandResourceVulkanIntegrationTest, SkippedIndexBindTracksBothPhysicalAndExternalUseUntilCancellation) {
        auto manager = make_manager();
        auto phase = manager.start_phase<vsl::ComputePhase>();
        vsl::StagingBuffer<vsl::MemoryType::INDEX_BUFFER> indices(device, 16);
        auto external = std::make_shared<vsl::ResourceUseState>();
        std::weak_ptr<int> owner;
        {
            auto token = std::make_shared<int>(7);
            owner = token;
            vsl::command::BindIndexBufferAt command(indices, vsl::command::IndexType::UINT32, 0, {external, token});
            command.track(manager.get_buffer());
        }
        EXPECT_FALSE(owner.expired());
        EXPECT_TRUE(external->busy());
        EXPECT_THROW(indices.copy(7u), std::logic_error);
        phase.cancel();
        EXPECT_TRUE(owner.expired());
        EXPECT_FALSE(external->busy());
        EXPECT_TRUE(indices.copy(7u));
    }
    TEST_F(CommandResourceVulkanIntegrationTest, VertexBindingAddsAnOwnerToTheRecordingSubmission) {
        auto manager = make_manager();
        vsl::StagingBuffer<vsl::MemoryType::VERTEX_BUFFER> vertex(device, 32);
        const auto owners = vertex.backend().owner().use_count();
        auto phase = manager.start_phase<vsl::ComputePhase>();
        phase << vsl::command::BindVertexBuffer(vertex);
        EXPECT_GT(vertex.backend().owner().use_count(), owners);
        phase.cancel();
    }
    TEST_F(CommandResourceVulkanIntegrationTest, IndexBindingAddsAnOwnerToTheRecordingSubmission) {
        auto manager = make_manager();
        vsl::StagingBuffer<vsl::MemoryType::INDEX_BUFFER> indices(device, 12);
        const auto owners = indices.backend().owner().use_count();
        auto phase = manager.start_phase<vsl::ComputePhase>();
        phase << vsl::command::BindIndexBuffer(indices);
        EXPECT_GT(indices.backend().owner().use_count(), owners);
        phase.cancel();
    }
} // namespace

namespace {
    class CommandAllocationVulkanIntegrationTest : public vsl_test::VulkanIntegrationTest {
        bool validate_vulkan() const override;
    };

    bool CommandAllocationVulkanIntegrationTest::validate_vulkan() const {
        return true;
    }

    TEST_F(CommandAllocationVulkanIntegrationTest, RejectsZeroBufferCountsBeforeCallingVulkan) {
        // 検証エラーはテストを失敗させ、不正な割当・解放をdriverへ渡さない。
        expect_validation_abort("");
        auto pool = make_pool();
        EXPECT_THROW((vsl::CommandBuffer(pool, 0)), std::invalid_argument);
        struct RestoreCount {
            std::uint32_t previous = vsl::DEFAULT_BUFFER_SIZE;
            ~RestoreCount() { vsl::DEFAULT_BUFFER_SIZE = previous; }
        } restore;
        vsl::DEFAULT_BUFFER_SIZE = 0;
        EXPECT_THROW((vsl::CommandBuffer(pool)), std::invalid_argument);
    }

    TEST_F(CommandAllocationVulkanIntegrationTest, UnallocatedStorageCanUnwindWithoutFreeingNativeBuffers) {
        expect_validation_abort("");
        auto pool = make_pool();
        {
            // 割当が失敗したconstructorの後処理と同じ、poolだけを保持した状態。
            auto storage = std::make_shared<vsl::impl::CommandBufferImpl>();
            storage->command_pool = pool.data_;
        }
    }
} // namespace

namespace {
    TEST_F(CommandResourceVulkanIntegrationTest, CancellationReleasesVertexStorageEvenWhileThePhaseIsAlive) {
        auto manager = make_manager();
        std::weak_ptr<vsl::impl::ResourceHeader> weak;
        vsl::Completion cancelled;
        {
            auto phase = manager.start_phase<vsl::ComputePhase>();
            cancelled = phase.completion();
            {
                vsl::StagingBuffer<vsl::MemoryType::VERTEX_BUFFER> vertex(device, 32);
                weak = vertex.backend().owner();
                phase << vsl::command::BindVertexBuffer(vertex);
            }
            EXPECT_FALSE(weak.expired());
            phase.cancel();
            EXPECT_TRUE(weak.expired());
        }
        // 結果だけでは送信のWorkと資源を延命しない。
        EXPECT_EQ(cancelled.status(), vsl::Completion::Status::CANCELLED);
        EXPECT_TRUE(weak.expired());
        EXPECT_TRUE(cancelled.data_->work.expired());
    }
    TEST_F(CommandResourceVulkanIntegrationTest, ExplicitRetentionWinsInEitherOrderForAliasedOwners) {
        for (const bool explicit_first : {false, true}) {
            SCOPED_TRACE(explicit_first);
            auto manager = make_manager().independent(1);
            std::weak_ptr<vsl::impl::ResourceHeader> weak;
            {
                auto phase = manager.start_phase<vsl::ComputePhase>();
                auto buffer = manager.get_buffer();
                const auto work = buffer.data_->recording_submission;
                {
                    vsl::StagingBuffer<vsl::MemoryType::VERTEX_BUFFER> vertex(device, 32);
                    weak = vertex.backend().owner();
                    const std::shared_ptr<void> alias(vertex.backend().owner(), vertex.backend().get());
                    if (explicit_first)
                        buffer.retain(alias);
                    phase << vsl::command::BindVertexBuffer(vertex);
                    if (!explicit_first)
                        phase.completion().retain(alias);
                    EXPECT_EQ(work->resources.size(), 1u);
                    EXPECT_TRUE(work->completion_resources.empty());
                }
                ASSERT_EQ(phase.submit(), vsl::ComputePhase::SubmitResult::SUCCESS);
                ASSERT_TRUE(phase.completion().wait());
            }
            EXPECT_FALSE(weak.expired());
            auto next = manager.start_phase<vsl::ComputePhase>();
            ASSERT_EQ(next.submit(), vsl::ComputePhase::SubmitResult::SUCCESS);
            EXPECT_TRUE(weak.expired());
        }
    }

    TEST_F(CommandResourceVulkanIntegrationTest, CustomCommandsCanRetainOwnersUntilFrameSlotReuse) {
        auto manager = make_manager();
        std::weak_ptr<int> weak;
        {
            auto phase = manager.start_phase<vsl::ComputePhase>();
            auto owner = std::make_shared<int>(42);
            weak = owner;
            manager.get_buffer().retain(owner);
            EXPECT_EQ(phase.submit(), vsl::ComputePhase::SubmitResult::SUCCESS);
            ASSERT_TRUE(phase.completion().wait());
        }
        EXPECT_FALSE(weak.expired());
        {
            auto phase = manager.start_phase<vsl::ComputePhase>();
            EXPECT_EQ(phase.submit(), vsl::ComputePhase::SubmitResult::SUCCESS);
            ASSERT_TRUE(phase.completion().wait());
        }
        EXPECT_TRUE(weak.expired());
    }

    TEST_F(CommandVulkanIntegrationTest, PlacedCommandPoolsRequireAnOwnerDeviceAndNativePool) {
        auto pool = make_pool();
        // 通常のpoolから得た参照はそのまま使え、command bufferを確保して記録できる。
        const vsl::CommandPool placed(pool.data_);
        vsl::CommandBuffer buffer(placed, 1);
        auto native = buffer.data_->command_buffers.front();
        native.begin(vk::CommandBufferBeginInfo{});
        native.end();
        // 実体とhandleが有効でも、ownerがなければDeviceを解決できないため拒否する。
        EXPECT_THROW((vsl::CommandPool(vsl::impl::CommandPoolRef(*pool.data_, {}))), std::invalid_argument);
        EXPECT_THROW((vsl::CommandPool(vsl::impl::CommandPoolRef(*pool.data_, std::make_shared<vsl::impl::ResourceHeader>()))), std::invalid_argument);
        EXPECT_THROW((vsl::CommandPool(vsl::impl::CommandPoolRef{})), std::invalid_argument);
        // native poolを持たない実体も、確保に使えないため拒否する。
        vsl::impl::CommandPoolImpl empty;
        EXPECT_THROW((vsl::CommandPool(vsl::impl::CommandPoolRef(empty, pool.data_.owner()))), std::invalid_argument);
    }
} // namespace
