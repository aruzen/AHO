#include "support/vulkan_fixture.hpp"
#include "../../src/vulkan/submission.hpp"
#include <VSL/lifetime/resource_placement.hpp>
#include <VSL/operation/buffer_ops.hpp>
#include <VSL/storage/layout.hpp>
#include <VSL/vulkan/commands/copy_buffer.hpp>

#include <array>
#include <cstddef>
#include <optional>
#include <utility>

namespace {
    namespace lifetime = vsl::lifetime;
    namespace storage = vsl::storage;

    template<class Arena>
    concept BorrowBlock = requires(Arena&& arena, std::span<const storage::Slot> plan) { std::forward<Arena>(arena).block(plan); };
    template<class Arena>
    concept BorrowBuffer = requires(Arena&& arena, lifetime::SlotKey<vsl::impl::BufferImpl> key) { std::forward<Arena>(arena).find(key); };
    template<class Arena>
    concept BorrowHeader = requires(Arena&& arena) { std::forward<Arena>(arena).header(); };
    template<class T>
    concept ExportBuffer = requires(const lifetime::PublishedArena& arena, T& value) { lifetime::resource_ref<vsl::impl::BufferRef>(arena, value); };

    static_assert(BorrowBlock<const lifetime::PublishedArena&> && !BorrowBlock<lifetime::PublishedArena>);
    static_assert(BorrowBuffer<const lifetime::PublishedArena&> && !BorrowBuffer<lifetime::PublishedArena>);
    static_assert(!BorrowHeader<lifetime::ArenaBuilder> && !BorrowHeader<lifetime::PublishedArena>);
    static_assert(ExportBuffer<lifetime::SlotKey<vsl::impl::BufferImpl>> && !ExportBuffer<vsl::impl::BufferImpl>);

    // recipe は生成入力の型を入れ子で公開しなくてよい。入力は検査と構築ができる型で決まる。
    template<class R>
    concept NestedRequest = requires { typename R::Request; };
    static_assert(!NestedRequest<vsl::operation::BufferRecipe>);
    static_assert(lifetime::ResourceRecipe<vsl::operation::BufferRecipe, vsl::impl::BufferRequest>);
    static_assert(!lifetime::ResourceRecipe<vsl::operation::BufferRecipe, vsl::impl::ImageRequest>);

    class BufferArenaVulkanIntegrationTest : public vsl_test::VulkanIntegrationTest {
        bool validate_vulkan() const override;
    };

    using Native = vsl::Buffer<vsl::MemoryType::TRANSFER_SOURCE | vsl::MemoryType::TRANSFER_DESTINATION, vsl::MemoryProperty::HOST_VISIBLE>;

    // 同じ型の2つのslotを並べた手書きの計画。
    struct TwoBuffers {
        std::array<storage::Slot, 2> slots;
        lifetime::PublishedArena arena;
        std::optional<lifetime::SlotKey<vsl::impl::BufferImpl>> first, second;
    };

    constexpr auto REQUEST = vsl::impl::buffer_request<Native>(4);

    std::array<storage::Slot, 2> two_buffer_plan();
    TwoBuffers make_two_buffers(const vsl::LogicalDeviceAccessor& device);
    void write_bytes(vsl::BufferAccessor& buffer, std::array<std::byte, 4> bytes);
    std::size_t retained(vsl::CommandManager& manager);

    bool BufferArenaVulkanIntegrationTest::validate_vulkan() const {
        return true;
    }

    std::array<storage::Slot, 2> two_buffer_plan() {
        const auto layout = storage::plan_layout(std::array{storage::footprint_of<vsl::impl::BufferImpl>(), storage::footprint_of<vsl::impl::BufferImpl>()});
        if (!layout)
            throw std::logic_error("Buffer plan failed");
        return layout->slots;
    }

    TwoBuffers make_two_buffers(const vsl::LogicalDeviceAccessor& device) {
        TwoBuffers result{.slots = two_buffer_plan()};
        auto builder = lifetime::ArenaBuilder::Create(device.data_, result.slots);
        if (!builder)
            throw std::logic_error("Buffer arena reservation failed");
        const auto first = lifetime::emplace_resource<vsl::operation::BufferRecipe>(*builder, 0, REQUEST);
        const auto second = lifetime::emplace_resource<vsl::operation::BufferRecipe>(*builder, 1, REQUEST);
        if (!first || !second)
            throw std::logic_error("Buffer arena construction failed");
        auto published = std::move(*builder).publish();
        if (!published)
            throw std::logic_error("Buffer arena publication failed");
        result.arena = std::move(*published);
        result.first = *first;
        result.second = *second;
        return result;
    }

    void write_bytes(vsl::BufferAccessor& buffer, std::array<std::byte, 4> bytes) {
        buffer.data().write(bytes);
    }

    std::size_t retained(vsl::CommandManager& manager) {
        const auto work = manager.get_buffer().data_->recording_submission;
        return work ? work->completion_resources.size() : 0;
    }

    TEST_F(BufferArenaVulkanIntegrationTest, SlotsOfOnePlanAreDistinctBuffersSharingOneOwner) {
        auto buffers = make_two_buffers(device);
        const auto first = lifetime::resource_ref<vsl::impl::BufferRef>(buffers.arena, *buffers.first);
        const auto second = lifetime::resource_ref<vsl::impl::BufferRef>(buffers.arena, *buffers.second);
        ASSERT_TRUE(first && second);
        EXPECT_NE(first.get(), second.get());
        EXPECT_NE(first->buffer, second->buffer);
        EXPECT_EQ(first.owner(), second.owner());
        EXPECT_NE(first.use_state(), second.use_state());

        const vsl::BufferAccessor accessor(first);
        EXPECT_EQ(accessor.get_device().data_, device.data_);
        EXPECT_EQ(accessor.requested_size(), REQUEST.size);
        // 空のarenaでは解決しない。
        EXPECT_FALSE(lifetime::resource_ref<vsl::impl::BufferRef>(lifetime::PublishedArena{}, *buffers.first));
    }

    TEST_F(BufferArenaVulkanIntegrationTest, StaticBlockBorrowsTheSameEntitiesAsTheDynamicKeys) {
        auto buffers = make_two_buffers(device);
        const auto block = buffers.arena.block(buffers.slots);
        ASSERT_TRUE(block);
        auto& first = block->at<vsl::impl::BufferImpl>(buffers.slots[0].offset);
        auto& second = block->at<vsl::impl::BufferImpl>(buffers.slots[1].offset);
        EXPECT_EQ(&first, lifetime::resource_ref<vsl::impl::BufferRef>(buffers.arena, *buffers.first).get());
        EXPECT_EQ(&second, lifetime::resource_ref<vsl::impl::BufferRef>(buffers.arena, *buffers.second).get());

        auto other = buffers.slots;
        other[1].offset += other[1].alignment;
        EXPECT_EQ(buffers.arena.block(other).error(), lifetime::LifetimeError::PLAN_MISMATCH);
    }

    TEST_F(BufferArenaVulkanIntegrationTest, ExportedReferenceAlwaysOwnsTheArenaItResolvesFrom) {
        auto left = make_two_buffers(device);
        auto right = make_two_buffers(device);
        auto* expected = right.arena.find(*right.first);
        const std::weak_ptr<vsl::impl::ResourceHeader> owner = right.arena.owner();
        // 同じ計画のkeyは使い回せるが、実体と所有は必ず取得先のarenaに揃う。
        auto ref = lifetime::resource_ref<vsl::impl::BufferRef>(std::exchange(right.arena, {}), *left.first);
        EXPECT_EQ(ref.get(), expected);
        EXPECT_EQ(ref.owner(), owner.lock());
        EXPECT_NE(ref.owner(), left.arena.owner());
        ref = {};
        EXPECT_TRUE(owner.expired());
    }

    TEST_F(BufferArenaVulkanIntegrationTest, InvalidPlanIsRejectedBeforeAllocatingItsRegion) {
        constexpr std::array plan{storage::Slot{1, SIZE_MAX - 1, 8}};
        const auto result = lifetime::ArenaBuilder::Create(device.data_, plan);
        ASSERT_FALSE(result);
        EXPECT_EQ(result.error(), storage::LayoutError::MISALIGNED_OFFSET);
    }

    TEST_F(BufferArenaVulkanIntegrationTest, CopiesAcrossPlacementsRetainTheArenaOnce) {
        auto manager = make_manager();
        auto buffers = make_two_buffers(device);
        vsl::BufferAccessor slot_a(lifetime::resource_ref<vsl::impl::BufferRef>(buffers.arena, *buffers.first));
        vsl::BufferAccessor slot_b(lifetime::resource_ref<vsl::impl::BufferRef>(buffers.arena, *buffers.second));
        Native source(device, 4), destination(device, 4);
        write_bytes(source, {std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}});
        write_bytes(destination, {});
        vsl::Completion result;
        {
            auto phase = manager.start_phase<vsl::ComputePhase>();
            phase << vsl::command::CopyBuffer(&source, &slot_a, 4, 0, 0, true) << vsl::command::CopyBuffer(&slot_a, &slot_b, 4, 0, 0, true)
                  << vsl::command::CopyBuffer(&slot_b, &destination, 4, 0, 0, true);
            // 単独配置2つとarena 1つ。同じarenaの2つのslotは保持を共有する。
            EXPECT_EQ(retained(manager), 3u);
            EXPECT_TRUE(slot_a.backend().use_state()->busy());
            EXPECT_TRUE(slot_b.backend().use_state()->busy());
            result = phase.completion();
            ASSERT_EQ(phase.submit(), vsl::ComputePhase::SubmitResult::SUCCESS);
        }
        ASSERT_TRUE(result.wait());
        const auto bytes = destination.data().read(4);
        EXPECT_EQ(bytes[0], std::byte{1});
        EXPECT_EQ(bytes[3], std::byte{4});
        EXPECT_FALSE(slot_a.backend().use_state()->busy());
    }

    TEST_F(BufferArenaVulkanIntegrationTest, RecordedCommandsKeepTheArenaOnlyUntilGpuCompletion) {
        auto manager = make_manager();
        std::weak_ptr<vsl::impl::ResourceHeader> owner;
        vsl::Completion result;
        {
            auto phase = manager.start_phase<vsl::ComputePhase>();
            {
                auto buffers = make_two_buffers(device);
                owner = buffers.arena.owner();
                vsl::BufferAccessor slot_a(lifetime::resource_ref<vsl::impl::BufferRef>(buffers.arena, *buffers.first));
                vsl::BufferAccessor slot_b(lifetime::resource_ref<vsl::impl::BufferRef>(buffers.arena, *buffers.second));
                phase << vsl::command::CopyBuffer(&slot_a, &slot_b, 4);
            }
            // arenaとAccessorを手放しても、記録中のWorkが保持する。
            EXPECT_FALSE(owner.expired());
            result = phase.completion();
            ASSERT_EQ(phase.submit(), vsl::ComputePhase::SubmitResult::SUCCESS);
        }
        EXPECT_FALSE(owner.expired());
        ASSERT_TRUE(result.wait());
        // 結果を持ち続けても、GPUの使用を終えたarenaは回収する。
        EXPECT_TRUE(owner.expired());
    }

    TEST_F(BufferArenaVulkanIntegrationTest, CancelledRecordingReleasesTheArena) {
        auto manager = make_manager();
        std::weak_ptr<vsl::impl::ResourceHeader> owner;
        auto phase = manager.start_phase<vsl::ComputePhase>();
        {
            auto buffers = make_two_buffers(device);
            owner = buffers.arena.owner();
            vsl::BufferAccessor slot_a(lifetime::resource_ref<vsl::impl::BufferRef>(buffers.arena, *buffers.first));
            vsl::BufferAccessor slot_b(lifetime::resource_ref<vsl::impl::BufferRef>(buffers.arena, *buffers.second));
            phase << vsl::command::CopyBuffer(&slot_a, &slot_b, 4);
        }
        ASSERT_FALSE(owner.expired());
        phase.cancel();
        EXPECT_TRUE(owner.expired());
    }

    TEST_F(BufferArenaVulkanIntegrationTest, FailedConstructionRollsBackAndTheRegionCanBeRebuilt) {
        const auto slots = two_buffer_plan();
        auto builder = lifetime::ArenaBuilder::Create(device.data_, slots);
        ASSERT_TRUE(builder);
        ASSERT_TRUE(lifetime::emplace_resource<vsl::operation::BufferRecipe>(*builder, 0, REQUEST));
        // 不正な要求は構築前に拒否し、構築済みのslotは残る。
        EXPECT_THROW(lifetime::emplace_resource<vsl::operation::BufferRecipe>(*builder, 1, vsl::impl::BufferRequest{.size = 0, .usage = REQUEST.usage}), std::invalid_argument);
        EXPECT_EQ(builder->constructed(), 1u);
        EXPECT_EQ(lifetime::emplace_resource<vsl::operation::BufferRecipe>(*builder, 0, REQUEST).error(), lifetime::LifetimeError::ALREADY_CONSTRUCTED);
        EXPECT_EQ(std::move(*builder).publish().error(), lifetime::LifetimeError::INCOMPLETE);
        // 巻き戻すと同じ領域へ最初から構築できる。
        ASSERT_TRUE(builder->rollback());
        EXPECT_EQ(builder->constructed(), 0u);
        ASSERT_TRUE(lifetime::emplace_resource<vsl::operation::BufferRecipe>(*builder, 0, REQUEST));
        const auto second = lifetime::emplace_resource<vsl::operation::BufferRecipe>(*builder, 1, REQUEST);
        ASSERT_TRUE(second);
        auto arena = std::move(*builder).publish();
        ASSERT_TRUE(arena);
        EXPECT_TRUE(lifetime::resource_ref<vsl::impl::BufferRef>(*arena, *second));
    }

    TEST_F(BufferArenaVulkanIntegrationTest, ArenaRequiresADevice) {
        const auto slots = two_buffer_plan();
        EXPECT_THROW(lifetime::ArenaBuilder::Create({}, slots), std::invalid_argument);
    }

    TEST_F(BufferArenaVulkanIntegrationTest, PlacedBuffersRequireAnOwnerWithADevice) {
        auto buffers = make_two_buffers(device);
        const auto placed = lifetime::resource_ref<vsl::impl::BufferRef>(buffers.arena, *buffers.first);
        EXPECT_NO_THROW((Native(placed)));
        // 実体とhandleが有効でも、ownerがなければDeviceを解決できないため拒否する。
        EXPECT_THROW((Native(vsl::impl::BufferRef(*placed, {}))), std::invalid_argument);
        EXPECT_THROW((Native(vsl::impl::BufferRef(*placed, std::make_shared<vsl::impl::ResourceHeader>()))), std::invalid_argument);
        EXPECT_THROW((Native(vsl::impl::BufferRef{})), std::invalid_argument);
    }
} // namespace
