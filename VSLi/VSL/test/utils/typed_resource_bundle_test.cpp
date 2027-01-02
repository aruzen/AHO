#include <VSL/utils/typed_resource_bundle.hpp>
#include <VSL/utils/typed_compute.hpp>
#include "support/vulkan_fixture.hpp"
#ifdef VSL_TEST_STATIC_BUFFERS
#include <VSL/storage/buffer_impl.hpp>
#include <VSL/utils/typed_static_buffers.hpp>
#include <VSL/vulkan/commands/copy_buffer.hpp>
#include <VSL/vulkan/commands/image_upload.hpp>
#include <VSL/vulkan/commands/image_readback.hpp>
#endif

namespace {
    namespace t = vsl::typed;
    using LocalSet = t::DescriptorSet<2, t::UniformBinding<0, std::uint32_t, vsl::ShaderFlag::COMPUTE>,
                                      t::UniformBinding<1, std::uint32_t, vsl::ShaderFlag::COMPUTE>,
                                      t::StorageBinding<3, std::uint32_t, vsl::ShaderFlag::COMPUTE>>;
    using SharedSet = t::DescriptorSet<5, t::UniformBinding<0, std::uint32_t, vsl::ShaderFlag::COMPUTE, 2>>;
    using Resources = t::ResourceSchema<LocalSet, SharedSet>;
    using Allocation = t::ResourceAllocationSchema<Resources, t::BufferAllocation<2, 0>,
                                                   t::BufferAllocation<2, 1, t::FixedElements<1>, t::ResourceScope::SHARED>,
                                                   t::BufferAllocation<2, 3, t::RuntimeElements>,
                                                   t::BufferAllocation<5, 0, t::FixedElements<1>, t::ResourceScope::SHARED>>;
    using HostCopy = vsl::Buffer<vsl::MemoryType::TRANSFER_SOURCE | vsl::MemoryType::TRANSFER_DESTINATION, vsl::MemoryProperty::HOST_VISIBLE>;

    // 生成要求は型から導出し、派生型と Typed の記録 Buffer も同じ関数を通る。
    using ConcurrentStaging = vsl::StagingBuffer<vsl::MemoryType::STORAGE_BUFFER, vsl::MemoryProperty::NONE, vsl::SharingMode::CONCURRENT>;
    constexpr auto CONCURRENT_REQUEST = vsl::impl::buffer_request<ConcurrentStaging>(12);
    static_assert(CONCURRENT_REQUEST.size == 12 && CONCURRENT_REQUEST.usage == (vsl::MemoryType::TRANSFER_SOURCE | vsl::MemoryType::STORAGE_BUFFER) &&
                  CONCURRENT_REQUEST.properties == (vsl::MemoryProperty::HOST_COHERENT | vsl::MemoryProperty::HOST_VISIBLE) &&
                  CONCURRENT_REQUEST.sharing == vsl::SharingMode::CONCURRENT);
    constexpr auto TYPED_REQUEST = t::TypedStorageBuffer<std::uint32_t>::Request(3);
    static_assert(TYPED_REQUEST.size == 12 && TYPED_REQUEST.usage == (vsl::MemoryType::STORAGE_BUFFER | vsl::MemoryType::TRANSFER_DESTINATION) &&
                  TYPED_REQUEST.properties == (vsl::MemoryProperty::HOST_VISIBLE | vsl::MemoryProperty::HOST_COHERENT) &&
                  TYPED_REQUEST.sharing == vsl::SharingMode::EXCLUSIVE);
    // 配置済みの実体から構築できない派生型は、型を持っていても対象にしない。
    struct SizedOnly : HostCopy {
        using HostCopy::HostCopy;
        explicit SizedOnly(vsl::impl::BufferRef) = delete;
    };
    static_assert(vsl::buffer_facade<ConcurrentStaging> && !vsl::buffer_facade<SizedOnly> && !vsl::buffer_facade<vsl::BufferAccessor> &&
                  !vsl::buffer_facade<t::TypedStorageBuffer<std::uint32_t>>);
#ifdef VSL_TEST_STATIC_BUFFERS
    namespace fixed = vsl::lifetime::detail;
    using MixedPlan = fixed::FixedPlan<fixed::BufferSlot, fixed::ImageSlot, fixed::SamplerSlot, fixed::BufferSlot>;
    using MixedBlock = fixed::FixedBlock<fixed::BufferSlot, fixed::ImageSlot, fixed::SamplerSlot, fixed::BufferSlot>;
    template<class Block>
    concept BorrowFirst = requires(Block&& block) { std::forward<Block>(block).template at<0>(); };
    static_assert(BorrowFirst<MixedBlock&> && !BorrowFirst<MixedBlock>);

    // 型付きの固定配置は1件以上の通常の Buffer だけを受け取り、生の生成要求を受け取らない。
    template<class... Buffers>
    concept TypedPlaceable = requires(const vsl::LogicalDeviceAccessor& device, const std::array<size_t, sizeof...(Buffers)>& bytes) {
        t::StaticBufferPlacement::Place<Buffers...>(device, bytes);
    };
    template<class Requests>
    concept RawPlaceable = requires(const vsl::LogicalDeviceAccessor& device, const Requests& requests) { t::StaticBufferPlacement::Place(device, requests); };
    static_assert(TypedPlaceable<HostCopy, ConcurrentStaging>);
    static_assert(!TypedPlaceable<> && !TypedPlaceable<HostCopy&> && !TypedPlaceable<SizedOnly> && !TypedPlaceable<vsl::BufferAccessor> &&
                  !TypedPlaceable<t::TypedStorageBuffer<std::uint32_t>>);
    static_assert(!RawPlaceable<std::array<vsl::impl::BufferRequest, 2>>);

    template<class Schema>
    using TestBundle = t::TypedResourceBundle<Schema, t::StaticBufferPlacement>;
#else
    template<class Schema>
    using TestBundle = t::TypedResourceBundle<Schema>;
#endif
    using Bundle = TestBundle<Allocation>;
    static_assert(t::detail::bundle_slot_count<t::ResourceScope::PER_FRAME, Allocation>() == 2);
    static_assert(t::detail::bundle_slot_count<t::ResourceScope::SHARED, Allocation>() == 3);
    class TypedBundleVulkanIntegrationTest : public vsl_test::VulkanIntegrationTest {
        bool validate_vulkan() const override { return true; }
    };
    class CountingManager : public vsl::GraphicResourceManager {
    public:
        using vsl::GraphicResourceManager::GraphicResourceManager;
        size_t allocations = 0, fail_after = std::numeric_limits<size_t>::max();
        std::vector<std::weak_ptr<vsl::impl::GraphicResourceImpl>> records;
        std::tuple<std::vector<vsl::graphic_resource::Pool>, std::vector<vsl::graphic_resource::Resource>> allocate(std::vector<vsl::graphic_resource::BindingLayout> layouts) override;
    };
    t::ResourceAllocationSizes<Allocation> sizes();
    void initialize_shared(Bundle& bundle);
    void host_read_barrier(vsl::CommandManager manager, std::uint32_t slot);

    auto CountingManager::allocate(std::vector<vsl::graphic_resource::BindingLayout> layouts)
        -> std::tuple<std::vector<vsl::graphic_resource::Pool>, std::vector<vsl::graphic_resource::Resource>> {
        if (allocations >= fail_after)
            throw std::runtime_error("Injected descriptor allocation failure");
        auto result = vsl::GraphicResourceManager::allocate(std::move(layouts));
        for (const auto& resource : std::get<1>(result)) {
            ++allocations;
            records.push_back(resource.data_);
        }
        return result;
    }
    t::ResourceAllocationSizes<Allocation> sizes() {
        t::ResourceAllocationSizes<Allocation> result;
        result.set<2, 3>(4);
        return result;
    }
    void initialize_shared(Bundle& bundle) {
        bundle.initialize_shared([](Bundle::Shared& shared) {
            const std::uint32_t bias = 10, first = 20, second = 30;
            shared.buffer<2, 1>().copy(std::span(&bias, 1));
            shared.buffer<5, 0, 0>().copy(std::span(&first, 1));
            shared.buffer<5, 0, 1>().copy(std::span(&second, 1));
        });
    }
    void host_read_barrier(vsl::CommandManager manager, std::uint32_t slot) {
        auto buffer = manager.get_buffer();
        vk::MemoryBarrier barrier{.srcAccessMask = vk::AccessFlagBits::eShaderWrite, .dstAccessMask = vk::AccessFlagBits::eHostRead};
        buffer.data_->command_buffers.at(slot).pipelineBarrier(vk::PipelineStageFlagBits::eComputeShader, vk::PipelineStageFlagBits::eHost, {}, barrier, {}, {});
    }

    TEST_F(TypedBundleVulkanIntegrationTest, MissingPlacementSlotsAreRejectedBeforeDescriptorAllocation) {
        struct EmptyPlacement {
            static auto Place(const vsl::LogicalDeviceAccessor&, std::span<const vsl::impl::BufferRequest>) { return std::array<vsl::impl::BufferRef, 0>{}; }
        };
        auto manager = make_manager();
        CountingManager descriptors(device);
        using Incomplete = t::TypedResourceBundle<Allocation, EmptyPlacement>;
        EXPECT_THROW(Incomplete(manager, descriptors, sizes()), std::logic_error);
        EXPECT_EQ(descriptors.allocations, 0u);
    }

    TEST_F(TypedBundleVulkanIntegrationTest, AutomaticDescriptorsShareOnlyTheirOwnLifetimeGroup) {
        using First = t::DescriptorSet<7, t::UniformBinding<3, std::uint32_t, vsl::ShaderFlag::COMPUTE, 2>>;
        using Second = t::DescriptorSet<1, t::StorageBinding<2, std::uint32_t, vsl::ShaderFlag::COMPUTE>>;
        using Schema = t::ResourceAllocationSchema<t::ResourceSchema<First, SharedSet, Second>,
                                                   t::BufferAllocation<1, 2>, t::BufferAllocation<7, 3>,
                                                   t::BufferAllocation<5, 0, t::FixedElements<1>, t::ResourceScope::SHARED>>;
        auto manager = make_manager().independent(2);
        std::array<std::weak_ptr<void>, 2> local;
        std::weak_ptr<void> shared;
        vsl::GraphicResource held;
        {
            TestBundle<Schema> bundle(manager);
            EXPECT_EQ(bundle.plan().totals().descriptor_sets, 5u);
            for (size_t slot = 0; slot < 2; ++slot) {
                auto phase = manager.start_phase<vsl::ComputePhase>();
                const auto& frame = bundle.get(phase);
                const auto& first = frame.set<7>().backend().data_;
                const auto& second = frame.set<1>().backend().data_;
                const auto& common = frame.set<5>().backend().data_;
                EXPECT_NE(first, second);
                EXPECT_EQ(first->pool, second->pool);
                EXPECT_NE(first->pool, common->pool);
                EXPECT_FALSE(first.owner_before(second) || second.owner_before(first));
                EXPECT_NO_THROW(frame.set<7>().require_complete());
                EXPECT_NO_THROW(frame.set<1>().require_complete());
                const auto& buffer = frame.buffer<7, 3, 1>().backend().backend();
#ifdef VSL_TEST_STATIC_BUFFERS
                EXPECT_EQ(frame.set<7>().resource_use()->fixed_block_count(), 1u);
                EXPECT_TRUE(first.owner_before(buffer.owner()) || buffer.owner().owner_before(first));
#else
                EXPECT_FALSE(first.owner_before(buffer.owner()) || buffer.owner().owner_before(first));
#endif
                local[slot] = first;
                if (slot == 0) {
                    held = frame.set<7>().backend();
                    shared = common;
                } else {
                    EXPECT_FALSE(shared.owner_before(common) || common.owner_before(shared));
                    EXPECT_TRUE(local[0].owner_before(first) || first.owner_before(local[0]));
                }
                phase.cancel();
                manager.get_buffer().next();
            }
        }
        EXPECT_FALSE(local[0].expired());
        EXPECT_TRUE(local[1].expired());
        EXPECT_TRUE(shared.expired());
        held = {};
        EXPECT_TRUE(local[0].expired());
    }

    TEST_F(TypedBundleVulkanIntegrationTest, DescriptorsSurviveBundleDestructionUntilCompletionOrCancel) {
        auto manager = make_manager().independent(1);
        vsl::Shader<vsl::ShaderType::COMPUTE> shader(device, vsl_test::shader_path("typed_bundle.comp.spv"));
        t::TypedComputePipeline<Resources> pipeline(device, vsl::pipeline_layout::ShaderGroup("placed descriptors", {shader}));
        CountingManager descriptors(device);
        for (bool automatic : {false, true}) {
            SCOPED_TRACE(automatic);
            for (bool cancel : {true, false}) {
                auto phase = manager.start_phase<vsl::ComputePhase>();
                std::weak_ptr<void> local, shared;
                std::weak_ptr<vsl::ResourceUseState> use;
                {
                    auto bundle = automatic ? Bundle(manager, sizes()) : Bundle(manager, descriptors, sizes());
                    initialize_shared(bundle);
                    const auto& frame = bundle.get(phase);
                    local = frame.set<2>().backend().data_;
                    shared = frame.set<5>().backend().data_;
                    use = frame.buffer<2, 3>().backend().backend().use_state();
                    phase << frame.bind_resources(pipeline).dispatch(4);
                    host_read_barrier(manager, phase.frame_slot);
                }
                ASSERT_FALSE(use.expired());
                EXPECT_TRUE(use.lock()->busy());
                EXPECT_FALSE(local.expired());
                EXPECT_FALSE(shared.expired());
                if (cancel)
                    phase.cancel();
                else {
                    ASSERT_EQ(phase.submit(), vsl::ComputePhase::SubmitResult::SUCCESS);
                    ASSERT_TRUE(phase.completion().wait());
                }
                EXPECT_TRUE(local.expired());
                EXPECT_TRUE(shared.expired());
                EXPECT_TRUE(use.expired());
            }
        }
    }

    TEST_F(TypedBundleVulkanIntegrationTest, AllocationPlanMatchesRealSetsAndIndependentBufferOwners) {
        auto manager = make_manager().independent(3);
        CountingManager descriptors(device);
        Bundle bundle(manager, descriptors, sizes());
        EXPECT_EQ(bundle.plan().totals().buffers, 9u);
        EXPECT_EQ(bundle.plan().totals().descriptor_sets, 4u);
        EXPECT_EQ(bundle.plan().totals().descriptors, 11u);
        EXPECT_EQ(bundle.plan().totals().payload_bytes, 72u);
        EXPECT_EQ(descriptors.allocations, bundle.plan().totals().descriptor_sets);
        std::array<vsl::impl::BufferRef, 3> local, shared;
        std::array<std::shared_ptr<vsl::impl::GraphicResourceImpl>, 3> local_sets, shared_sets;
        for (size_t slot = 0; slot < 3; ++slot) {
            auto phase = manager.start_phase<vsl::ComputePhase>();
            const auto& frame = bundle.get(phase);
            local[slot] = frame.buffer<2, 0>().backend().backend();
            shared[slot] = frame.buffer<2, 1>().backend().backend();
            local_sets[slot] = frame.set<2>().backend().data_;
            shared_sets[slot] = frame.set<5>().backend().data_;
            auto buffer = frame.buffer<2, 3>().backend();
            auto mapped = buffer.data();
            const auto* values = static_cast<const std::uint32_t*>(mapped.data);
            for (size_t i = 0; i < 4; ++i)
                EXPECT_EQ(values[i], 0u);
            EXPECT_NO_THROW(frame.set<2>().require_complete());
            EXPECT_NO_THROW(frame.set<5>().require_complete());
            phase.cancel();
            manager.get_buffer().next();
        }
        EXPECT_NE(local[0], local[1]);
        EXPECT_NE(local[1], local[2]);
        EXPECT_NE(local[0], local[2]);
        EXPECT_EQ(shared[0], shared[1]);
        EXPECT_EQ(shared[1], shared[2]);
        EXPECT_NE(local_sets[0], local_sets[1]);
        EXPECT_EQ(shared_sets[0], shared_sets[1]);
        EXPECT_EQ(shared_sets[1], shared_sets[2]);
    }

    TEST_F(TypedBundleVulkanIntegrationTest, BuffersOfOneScopeShareOneArenaOwner) {
        auto manager = make_manager().independent(2);
        CountingManager descriptors(device);
        Bundle bundle(manager, descriptors, sizes());
        initialize_shared(bundle);
        std::array<std::shared_ptr<vsl::impl::ResourceHeader>, 2> frames, shared;
        for (size_t slot = 0; slot < 2; ++slot) {
            auto phase = manager.start_phase<vsl::ComputePhase>();
            const auto& frame = bundle.get(phase);
            const auto& local = frame.buffer<2, 0>().backend().backend();
            const auto& runtime = frame.buffer<2, 3>().backend().backend();
            // フレームごとのBufferは別の実体で、同じフレームのarenaを共有する。
            EXPECT_NE(local.get(), runtime.get());
            EXPECT_EQ(local.owner(), runtime.owner());
            const auto& bias = frame.buffer<2, 1>().backend().backend();
            const auto& first = frame.buffer<5, 0, 0>().backend().backend();
            const auto& second = frame.buffer<5, 0, 1>().backend().backend();
            EXPECT_EQ(bias.owner(), first.owner());
            EXPECT_EQ(first.owner(), second.owner());
            EXPECT_NE(local.owner(), bias.owner());
            frames[slot] = local.owner();
            shared[slot] = bias.owner();
            phase.cancel();
            manager.get_buffer().next();
        }
        EXPECT_NE(frames[0], frames[1]);
        EXPECT_EQ(shared[0], shared[1]);
    }

#ifdef VSL_TEST_STATIC_BUFFERS
    // 低レベルの FixedBlock へ直接渡す要求も型から作る。
    constexpr auto COPY_REQUEST = vsl::impl::buffer_request<HostCopy>(4);

    TEST_F(TypedBundleVulkanIntegrationTest, MixedStaticBlockResolvesTypedOffsetsAndRollsBackInReverseOrder) {
        const vsl::impl::ImageRequest image{.usage = vsl::ImageType::SAMPLED, .properties = vsl::MemoryProperty::DEVICE_LOCAL, .width = 1, .height = 1, .format = vk::Format::eR8G8B8A8Unorm};
        const vsl::impl::SamplerRequest sampler{vsl::SamplingMode::NEAREST};
        const auto owners = device.data_.use_count();
        auto invalid = COPY_REQUEST;
        invalid.size = 0;
        EXPECT_THROW(MixedBlock({device.data_}, COPY_REQUEST, image, sampler, invalid), std::invalid_argument);
        EXPECT_EQ(device.data_.use_count(), owners);
        {
            MixedBlock block({device.data_}, COPY_REQUEST, image, sampler, COPY_REQUEST);
            const auto base = reinterpret_cast<std::uintptr_t>(&block.at<0>());
            EXPECT_EQ(base % MixedPlan::ALIGNMENT, 0u);
            EXPECT_EQ(reinterpret_cast<std::uintptr_t>(&block.at<1>()), base + MixedPlan::OFFSETS[1]);
            EXPECT_EQ(reinterpret_cast<std::uintptr_t>(&block.at<2>()), base + MixedPlan::OFFSETS[2]);
            EXPECT_EQ(reinterpret_cast<std::uintptr_t>(&block.at<3>()), base + MixedPlan::OFFSETS[3]);
            EXPECT_TRUE(block.at<1>().view);
            EXPECT_TRUE(block.at<2>().sampler);
        }
        EXPECT_EQ(device.data_.use_count(), owners);
    }

    TEST_F(TypedBundleVulkanIntegrationTest, MixedTransferKeepsOneBlockAndTracksEachBufferSeparately) {
        const vsl::impl::ImageRequest request{.usage = vsl::ImageType::SAMPLED | vsl::ImageType::TRANSFER_DST | vsl::ImageType::TRANSFER_SRC,
                                              .properties = vsl::MemoryProperty::DEVICE_LOCAL,
                                              .width = 1,
                                              .height = 1,
                                              .format = vk::Format::eR8G8B8A8Unorm};
        auto block = std::make_shared<MixedBlock>(vsl::impl::ResourceHeader{device.data_}, COPY_REQUEST, request, vsl::impl::SamplerRequest{vsl::SamplingMode::NEAREST}, COPY_REQUEST);
        const std::shared_ptr<vsl::impl::ResourceHeader> owner(block, &block->header());
        vsl::BufferAccessor source(vsl::impl::BufferRef(block->at<0>(), owner));
        vsl::BufferAccessor destination(vsl::impl::BufferRef(block->at<3>(), owner));
        vsl::ImageAccessor image;
        image.data_ = vsl::impl::ImageRef(block->at<1>(), owner);
        auto manager = make_manager();
        auto phase = manager.start_phase<vsl::ComputePhase>();
        const auto work = manager.get_buffer().data_->recording_submission;
        const auto legacy = work->resources.size();
        const auto owners = owner.use_count();
        ASSERT_TRUE(source.copy(19u));
        phase << vsl::command::ImageUpload(&source, image, vsl::ImageLayout::UNDEFINED);
        EXPECT_THROW(source.copy(0u), std::logic_error);
        EXPECT_TRUE(destination.copy(0u));
        phase << vsl::command::ImageReadback(&destination, image, vsl::ImageLayout::SHADER_READ_ONLY_OPTIMAL);
        EXPECT_THROW(destination.copy(0u), std::logic_error);
        EXPECT_EQ(work->resources.size(), legacy);
        EXPECT_EQ(work->completion_resources.size(), 1u);
        EXPECT_EQ(owner.use_count(), owners + 1);
        ASSERT_EQ(phase.submit(), vsl::ComputePhase::SubmitResult::SUCCESS);
        ASSERT_TRUE(phase.completion().wait());
        EXPECT_EQ(*static_cast<const std::uint32_t*>(destination.data().data), 19u);
        EXPECT_TRUE(source.copy(0u));
        EXPECT_TRUE(destination.copy(0u));
        EXPECT_EQ(owner.use_count(), owners);
    }

    TEST_F(TypedBundleVulkanIntegrationTest, StaticRecordingRetainsEachBlockOnceAndMarksOnlyBoundSlots) {
        auto manager = make_manager().independent(1);
        CountingManager descriptors(device);
        Bundle bundle(manager, descriptors, sizes());
        auto phase = manager.start_phase<vsl::ComputePhase>();
        const auto& frame = bundle.get(phase);
        const auto& local = frame.buffer<2, 0>().backend().backend();
        const auto& bias = frame.buffer<2, 1>().backend().backend();
        const auto& storage = frame.buffer<2, 3>().backend().backend();
        const auto& first = frame.buffer<5, 0, 0>().backend().backend();
        const auto& second = frame.buffer<5, 0, 1>().backend().backend();
        auto commands = manager.get_buffer();
        const auto work = commands.data_->recording_submission;
        const auto& retained = work->completion_resources;
        const auto before = retained.size();
        const auto& mixed = frame.set<2>().resource_use();
        ASSERT_EQ(mixed->fixed_block_count(), 2u);
        mixed->record(commands);
        EXPECT_TRUE(local.use_state()->busy());
        EXPECT_TRUE(storage.use_state()->busy());
        EXPECT_TRUE(bias.use_state()->busy());
        EXPECT_FALSE(first.use_state()->busy());
        EXPECT_FALSE(second.use_state()->busy());
        EXPECT_EQ(retained.size(), before + 3); // 2 blocks と set
        ASSERT_EQ(frame.set<5>().resource_use()->fixed_block_count(), 1u);
        frame.set<5>().resource_use()->record(commands);
        EXPECT_TRUE(first.use_state()->busy());
        EXPECT_TRUE(second.use_state()->busy());
        EXPECT_EQ(retained.size(), before + 4); // 同じ block と別の set
        phase.cancel();
        EXPECT_TRUE(retained.empty());
        EXPECT_FALSE(first.use_state()->busy());
        EXPECT_FALSE(local.use_state()->busy());
    }

    TEST_F(TypedBundleVulkanIntegrationTest, RewritingACopiedSetDiscardsTheStaticRecordingPlan) {
        auto manager = make_manager().independent(1);
        CountingManager descriptors(device);
        Bundle bundle(manager, descriptors, sizes());
        auto phase = manager.start_phase<vsl::ComputePhase>();
        const auto& frame = bundle.get(phase);
        auto alias = frame.set<2>();
        const auto& group = frame.set<2>().resource_use();
        ASSERT_EQ(group->fixed_block_count(), 2u);
        t::TypedUniformBuffer<std::uint32_t> replacement(device, 19u);
        alias.write<0>(replacement);
        EXPECT_EQ(group->fixed_block_count(), 0u);
        group->record(manager.get_buffer());
        EXPECT_TRUE(replacement.backend().backend().use_state()->busy());
        EXPECT_FALSE((frame.buffer<2, 0>().backend().backend().use_state()->busy()));
        EXPECT_TRUE((frame.buffer<2, 1>().backend().backend().use_state()->busy()));
        EXPECT_THROW(alias.write<0>(replacement), std::logic_error);
        phase.cancel();
        EXPECT_FALSE(replacement.backend().backend().use_state()->busy());
    }

    TEST_F(TypedBundleVulkanIntegrationTest, RawAliasUpdatesTheSparseBindingAndDiscardsOffsetsOnlyOnSuccess) {
        auto manager = make_manager().independent(1);
        CountingManager descriptors(device);
        Bundle bundle(manager, descriptors, sizes());
        auto phase = manager.start_phase<vsl::ComputePhase>();
        const auto& frame = bundle.get(phase);
        auto set = frame.set<2>();
        auto raw = set.backend();
        const auto& group = set.resource_use();
        t::TypedStorageBuffer<std::uint32_t> replacement(device, 19u);
        EXPECT_ANY_THROW(raw.update(&replacement.backend(), 99));
        EXPECT_THROW(raw.update(&replacement.backend(), 3, vsl::graphic_resource::Type::UNIFORM_BUFFER), std::invalid_argument);
        ASSERT_EQ(group->fixed_block_count(), 2u);
        raw.update(&replacement.backend(), 3);
        EXPECT_EQ(group->fixed_block_count(), 0u);
        group->record(manager.get_buffer());
        EXPECT_TRUE(replacement.backend().backend().use_state()->busy());
        EXPECT_FALSE((frame.buffer<2, 3>().backend().backend().use_state()->busy()));
        EXPECT_THROW(raw.update(&replacement.backend(), 3), std::logic_error);
        phase.cancel();
        EXPECT_NO_THROW(raw.update(&replacement.backend(), 3));
    }

    TEST_F(TypedBundleVulkanIntegrationTest, StaticSetStillObservesExternalUpdates) {
        using Mixed = t::ResourceAllocationSchema<Resources, t::ExternalAllocation<2, 0>, t::BufferAllocation<2, 1>,
                                                  t::BufferAllocation<2, 3>, t::BufferAllocation<5, 0>>;
        auto manager = make_manager().independent(1);
        CountingManager descriptors(device);
        t::TypedUniformBuffer<std::uint32_t> input(device, 7u);
        TestBundle<Mixed> bundle(manager, descriptors, t::external_resource<2, 0>(input));
        auto phase = manager.start_phase<vsl::ComputePhase>();
        const auto& frame = bundle.get(phase);
        const auto& group = frame.set<2>().resource_use();
        ASSERT_EQ(group->fixed_block_count(), 1u);
        group->record(manager.get_buffer());
        EXPECT_TRUE(input.backend().backend().use_state()->busy());
        EXPECT_TRUE((frame.buffer<2, 1>().backend().backend().use_state()->busy()));
        EXPECT_FALSE((frame.buffer<5, 0>().backend().backend().use_state()->busy()));
        phase.cancel();
        EXPECT_FALSE(input.backend().backend().use_state()->busy());
    }

    TEST_F(TypedBundleVulkanIntegrationTest, TypedPlacementSharesOneBlockAcrossBufferTypesAndCopiesThroughIt) {
        using Upload = vsl::StagingBuffer<vsl::MemoryType::TRANSFER_DESTINATION>;
        using Shared = vsl::Buffer<vsl::MemoryType::STORAGE_BUFFER | vsl::MemoryType::TRANSFER_SOURCE | vsl::MemoryType::TRANSFER_DESTINATION,
                                   vsl::MemoryProperty::HOST_VISIBLE, vsl::SharingMode::CONCURRENT>;
        HostCopy input(device, 4), output(device, 4);
        const std::uint32_t expected = 1234;
        input.data().write(std::as_bytes(std::span(&expected, 1)));
        auto manager = make_manager();
        auto phase = manager.start_phase<vsl::ComputePhase>();
        const auto work = manager.get_buffer().data_->recording_submission;
        const auto before = work->completion_resources.size();
        std::weak_ptr<void> block;
        {
            auto placed = t::StaticBufferPlacement::Place<Upload, Shared>(device, {4, 16});
            static_assert(std::same_as<decltype(placed), std::tuple<Upload, Shared>>);
            auto& [first, second] = placed;
            block = first.backend().owner();
            // 用途・サイズ・共有方式の異なる別々の実体が、1つの所有単位を共有する。
            EXPECT_EQ(first.backend().owner(), second.backend().owner());
            EXPECT_NE(first.backend().get(), second.backend().get());
            EXPECT_EQ(first.requested_size(), 4u);
            EXPECT_EQ(second.requested_size(), 16u);
            EXPECT_EQ(first.get_usage(), Upload::TYPE);
            EXPECT_EQ(second.get_usage(), Shared::TYPE);
            EXPECT_TRUE(vsl::contain(first.get_memory_properties(), Upload::PROPERTY));
            EXPECT_EQ(first.backend()->sharing, vsl::SharingMode::EXCLUSIVE);
            EXPECT_EQ(second.backend()->sharing, vsl::SharingMode::CONCURRENT);
            phase << vsl::command::CopyBuffer(&input, &first, 4)
                  << vsl::command::CopyBuffer(&first, &second, 4, 0, 12)
                  << vsl::command::CopyBuffer(&second, &output, 4, 12, 0, true);
        }
        EXPECT_EQ(work->completion_resources.size(), before + 3);
        EXPECT_FALSE(block.expired());
        ASSERT_EQ(phase.submit(), vsl::ComputePhase::SubmitResult::SUCCESS);
        ASSERT_TRUE(phase.completion().wait());
        EXPECT_TRUE(block.expired());
        auto mapped = output.data();
        EXPECT_EQ(*static_cast<const std::uint32_t*>(mapped.data), expected);
    }

    TEST_F(TypedBundleVulkanIntegrationTest, StaticSlotsAreContiguousAndSurviveUntilCompletionOrCancellation) {
        using Layout = vsl::storage::BufferLayout;
        auto manager = make_manager();
        for (bool cancel : {true, false}) {
            auto phase = manager.start_phase<vsl::ComputePhase>();
            std::weak_ptr<vsl::impl::ResourceHeader> owner;
            {
                auto command = [&] {
                    const auto [source, destination] = t::StaticBufferPlacement::Place<HostCopy, HostCopy>(device, {4, 4});
                    owner = source.backend().owner();
                    EXPECT_EQ(source.backend().owner(), destination.backend().owner());
                    const auto first = reinterpret_cast<std::uintptr_t>(source.backend().get());
                    EXPECT_EQ(first % Layout::ALIGNMENT, 0u);
                    EXPECT_EQ(reinterpret_cast<std::uintptr_t>(destination.backend().get()), first + Layout::SIZE);
                    return vsl::command::CopyBuffer(&source, &destination, 4);
                }();
                ASSERT_FALSE(owner.expired());
                phase << command;
            }
            ASSERT_FALSE(owner.expired());
            if (cancel)
                phase.cancel();
            else {
                auto completion = phase.completion();
                ASSERT_EQ(phase.submit(), vsl::ComputePhase::SubmitResult::SUCCESS);
                EXPECT_FALSE(owner.expired());
                ASSERT_TRUE(completion.wait());
            }
            EXPECT_TRUE(owner.expired());
        }
    }

    TEST_F(TypedBundleVulkanIntegrationTest, SynchronousCopyMovesDataBetweenSlotsOfOneStaticOwner) {
        auto [source, destination] = t::StaticBufferPlacement::Place<HostCopy, HostCopy>(device, {4, 4});
        ASSERT_EQ(source.backend().owner(), destination.backend().owner());
        const std::uint32_t expected = 4321, initial = 8765;
        source.data().write(std::as_bytes(std::span(&expected, 1)));
        destination.data().write(std::as_bytes(std::span(&initial, 1)));

        // 配置済みslotも通常のfacadeと同じ同期転送を通り、完了とhost readの可視化まで済ませて戻る。
        EXPECT_TRUE(destination.copy_by_buffer(make_manager(), &source));
        EXPECT_EQ(*reinterpret_cast<const std::uint32_t*>(destination.data().read(sizeof(expected)).data()), expected);
        EXPECT_EQ(*reinterpret_cast<const std::uint32_t*>(source.data().read(sizeof(expected)).data()), expected);
    }

    TEST_F(TypedBundleVulkanIntegrationTest, StaticBlockRollsBackBothCompletedAndPartiallyInitializedSlots) {
        using Lazy = vsl::Buffer<HostCopy::TYPE, vsl::MemoryProperty::HOST_VISIBLE | vsl::MemoryProperty::LAZILY_ALLOCATED>;
        const auto owners = device.data_.use_count();
        EXPECT_THROW((t::StaticBufferPlacement::Place<HostCopy, HostCopy>(device, {4, 0})), std::invalid_argument);
        EXPECT_EQ(device.data_.use_count(), owners);

        // 2 個目の vkCreateBuffer 成功後に memory type の選択で失敗させる。
        EXPECT_THROW((t::StaticBufferPlacement::Place<HostCopy, Lazy>(device, {4, 4})), vsl::exceptions::RuntimeException);
        EXPECT_EQ(device.data_.use_count(), owners);
        // 失敗後も同じ Device で作り直せる。
        EXPECT_NO_THROW((t::StaticBufferPlacement::Place<HostCopy, HostCopy>(device, {4, 4})));
    }
#endif

    TEST_F(TypedBundleVulkanIntegrationTest, OneResourceFeedsTwoSetsAndAnArrayElement) {
        using Bias = t::BufferResource<t::ResourceId{10}, t::FixedElements<1>, t::ResourceScope::SHARED>;
        using Extra = t::BufferResource<t::ResourceId{20}, t::FixedElements<1>, t::ResourceScope::SHARED>;
        using Schema = t::ResourceAllocationSchema<Resources, t::BufferAllocation<2, 0>, t::BindBuffers<2, 1, Bias>,
                                                   t::BufferAllocation<2, 3>, t::BindBuffers<5, 0, Extra, Bias>>;
        static_assert(Schema::Slot(Bias::ID) == Schema::Slot(t::BindingKey{5, 0, 1}));
        static_assert(Schema::Id({5, 0, 1}) == Bias::ID);
        static_assert(!Schema::Id({2, 0}));
        static_assert(Schema::Slot(Bias::ID) != Schema::Slot(Extra::ID));
        static_assert(t::detail::bundle_slot_count<t::ResourceScope::SHARED, Schema>() == 2);
        auto manager = make_manager().independent(1);
        TestBundle<Schema> bundle(manager);
        EXPECT_EQ(bundle.plan().totals().buffers, 4u);
        EXPECT_EQ(bundle.plan().totals().descriptors, 5u);
        EXPECT_EQ(bundle.plan().totals().payload_bytes, 16u);
        bundle.initialize_shared([](auto& shared) {
            const std::uint32_t bias = 11, extra = 7;
            shared.template buffer<2, 1>().copy(std::span(&bias, 1));
            shared.template buffer<5, 0, 0>().copy(std::span(&extra, 1));
        });
        vsl::Shader<vsl::ShaderType::COMPUTE> shader(device, vsl_test::shader_path("typed_bundle.comp.spv"));
        t::TypedComputePipeline<Resources> pipeline(device, vsl::pipeline_layout::ShaderGroup("shared buffer", {shader}));
        auto phase = manager.start_phase<vsl::ComputePhase>();
        const auto& frame = bundle.get(phase);
        EXPECT_EQ((&frame.buffer<2, 1>()), (&frame.buffer<5, 0, 1>()));
        phase << frame.bind_resources(pipeline).dispatch(1);
        host_read_barrier(manager, phase.frame_slot);
        ASSERT_EQ(phase.submit(), vsl::ComputePhase::SubmitResult::SUCCESS);
        ASSERT_TRUE(phase.completion().wait());
        auto output = frame.buffer<2, 3>().backend();
        auto mapped = output.data();
        EXPECT_EQ(*static_cast<const std::uint32_t*>(mapped.data), 29u);
    }

    TEST_F(TypedBundleVulkanIntegrationTest, AutomaticallyConnectedSparseSetsAndArraysReachTheShaderAcrossSlotReuse) {
        auto manager = make_manager().independent(3);
        CountingManager descriptors(device);
        Bundle bundle(manager, descriptors, sizes());
        initialize_shared(bundle);
        vsl::Shader<vsl::ShaderType::COMPUTE> shader(device, vsl_test::shader_path("typed_bundle.comp.spv"));
        t::TypedComputePipeline<Resources> pipeline(device, vsl::pipeline_layout::ShaderGroup("bundle", {shader}));
        std::array<std::uint32_t, 3> expected{};
        for (std::uint32_t iteration = 0; iteration < 12; ++iteration) {
            auto phase = manager.start_phase<vsl::ComputePhase>();
            const auto slot = phase.frame_slot;
            bundle.update(phase, [&](Bundle::Frame& frame) {
                auto mapped = frame.buffer<2, 3>().backend().data();
                const auto* output = static_cast<const std::uint32_t*>(mapped.data);
                for (size_t index = 0; index < 4; ++index)
                    EXPECT_EQ(output[index], expected[slot] ? expected[slot] + index : 0);
                const auto value = iteration + 100;
                frame.buffer<2, 0>().copy(std::span(&value, 1));
                expected[slot] = value + 60;
            });
            const auto& frame = bundle.get(phase);
            phase << frame.bind_resources(pipeline).dispatch(4);
            host_read_barrier(manager, slot);
            ASSERT_EQ(phase.submit(), vsl::ComputePhase::SubmitResult::SUCCESS);
            manager.get_buffer().next();
        }
        for (size_t slot = 0; slot < 3; ++slot) {
            auto phase = manager.start_phase<vsl::ComputePhase>();
            auto buffer = bundle.get(phase).buffer<2, 3>().backend();
            auto mapped = buffer.data();
            const auto* output = static_cast<const std::uint32_t*>(mapped.data);
            for (size_t index = 0; index < 4; ++index)
                EXPECT_EQ(output[index], expected[slot] + index);
            phase.cancel();
            manager.get_buffer().next();
        }
        EXPECT_EQ(descriptors.allocations, 4u);
    }

    TEST_F(TypedBundleVulkanIntegrationTest, SharedInitializationIsOnceBeforeAnyFrameAccess) {
        auto manager = make_manager();
        CountingManager descriptors(device);
        Bundle bundle(manager, descriptors, sizes());
        initialize_shared(bundle);
        EXPECT_THROW(initialize_shared(bundle), std::logic_error);
        Bundle initially_zero(manager, descriptors, sizes());
        auto phase = manager.start_phase<vsl::ComputePhase>();
        initially_zero.get(phase);
        EXPECT_THROW(initialize_shared(initially_zero), std::logic_error);
        bundle.update(phase, [](Bundle::Frame&) {});
        EXPECT_THROW(bundle.update(phase, [](Bundle::Frame&) {}), std::logic_error);
    }

    TEST_F(TypedBundleVulkanIntegrationTest, SharedInitializationFailureAndReentryCannotExposePartialState) {
        auto manager = make_manager();
        CountingManager descriptors(device);
        Bundle bundle(manager, descriptors, sizes());
        auto phase = manager.start_phase<vsl::ComputePhase>();
        const auto failed_initialize = [&](Bundle::Shared&) {
            EXPECT_THROW(bundle.get(phase), std::logic_error);
            EXPECT_THROW(initialize_shared(bundle), std::logic_error);
            throw std::runtime_error("Initialization failed");
        };
        EXPECT_THROW(bundle.initialize_shared(failed_initialize), std::runtime_error);
        EXPECT_THROW(bundle.get(phase), std::logic_error);
        EXPECT_THROW(bundle.update(phase, [](Bundle::Frame&) {}), std::logic_error);
        EXPECT_THROW(initialize_shared(bundle), std::logic_error);
    }

    TEST_F(TypedBundleVulkanIntegrationTest, InvalidSizesAndDeviceLimitsFailBeforeDescriptorAllocation) {
        auto manager = make_manager();
        CountingManager descriptors(device);
        EXPECT_THROW((Bundle(manager, descriptors)), std::invalid_argument);
        EXPECT_EQ(descriptors.allocations, 0u);
        using Limited = t::ResourceAllocationSchema<t::ResourceSchema<t::DescriptorSet<0, t::UniformBinding<0, std::uint32_t, vsl::ShaderFlag::COMPUTE>>>, t::BufferAllocation<0, 0, t::RuntimeElements>>;
        t::ResourceAllocationSizes<Limited> capacity;
        capacity.set<0, 0>(size_t(device.data_->parent_device->device.getProperties().limits.maxUniformBufferRange) / 4 + 1);
        EXPECT_THROW((TestBundle<Limited>(manager, descriptors, capacity)), std::out_of_range);
        EXPECT_EQ(descriptors.allocations, 0u);
        const auto identity = descriptors.data_;
        descriptors.data_.reset();
        EXPECT_THROW((Bundle(manager, descriptors, sizes())), std::invalid_argument);
        descriptors.data_ = identity;
    }

    TEST_F(TypedBundleVulkanIntegrationTest, PartialConstructionReleasesPreviouslyAllocatedSets) {
        auto manager = make_manager().independent(3);
        CountingManager descriptors(device);
        descriptors.fail_after = 2;
        EXPECT_THROW((Bundle(manager, descriptors, sizes())), std::runtime_error);
        EXPECT_EQ(descriptors.allocations, 2u);
        for (const auto& record : descriptors.records)
            EXPECT_TRUE(record.expired());
        descriptors.fail_after = std::numeric_limits<size_t>::max();
        Bundle next(manager, descriptors, sizes());
        auto phase = manager.start_phase<vsl::ComputePhase>();
        EXPECT_NO_THROW(next.get(phase));
    }

    TEST_F(TypedBundleVulkanIntegrationTest, ExternalTextureArraysAreConnectedOnceAndRetainImagesAndSamplers) {
        using Textures = t::ResourceSchema<t::DescriptorSet<1, t::TextureBinding<2, vsl::ShaderFlag::FRAGMENT, 2>>>;
        using External = t::ResourceAllocationSchema<Textures, t::ExternalAllocation<1, 2>>;
        auto manager = make_manager().independent(3);
        CountingManager descriptors(device);
        for (bool automatic : {false, true}) {
            SCOPED_TRACE(automatic);
            std::weak_ptr<vsl::impl::ResourceHeader> owner;
            auto bundle = [&] {
                vsl::Image<vsl::ImageType::SAMPLED> first(device, 1, 1, vsl::data_format::UNSIGNED_NORMALIZED8_RGBA);
                vsl::Image<vsl::ImageType::SAMPLED> second(device, 1, 1, vsl::data_format::UNSIGNED_NORMALIZED8_RGBA);
                vsl::Sampler sampler(device, vsl::SamplingMode::NEAREST, vsl::EdgeMode::CLAMP_TO_EDGE);
                owner = second.data_.owner();
                auto textures = t::external_resource<1, 2>(std::array{t::TypedTexture(first, sampler), t::TypedTexture(second, sampler)});
                return automatic ? TestBundle<External>(manager, textures) : TestBundle<External>(manager, descriptors, textures);
            }();
            EXPECT_FALSE(owner.expired());
            EXPECT_EQ(bundle.plan().totals().buffers, 0u);
            EXPECT_EQ(descriptors.allocations, 1u);
            auto phase = manager.start_phase<vsl::ComputePhase>();
            EXPECT_NO_THROW(bundle.get(phase).set<1>().require_complete());
        }
    }

    TEST_F(TypedBundleVulkanIntegrationTest, ExternalImagesStillValidateUsageBeforeDescriptorWrites) {
        using Textures = t::ResourceSchema<t::DescriptorSet<1, t::TextureBinding<2, vsl::ShaderFlag::FRAGMENT>>>;
        using External = t::ResourceAllocationSchema<Textures, t::ExternalAllocation<1, 2>>;
        auto manager = make_manager();
        CountingManager descriptors(device);
        vsl::Image<vsl::ImageType::COLOR_ATTACHMENT> image(device, 1, 1, vsl::data_format::UNSIGNED_NORMALIZED8_RGBA);
        vsl::Sampler sampler(device, vsl::SamplingMode::NEAREST, vsl::EdgeMode::CLAMP_TO_EDGE);
        EXPECT_THROW((TestBundle<External>(manager, descriptors, t::external_resource<1, 2>(t::TypedTexture(image, sampler)))), std::invalid_argument);
        EXPECT_THROW((TestBundle<External>(manager, t::external_resource<1, 2>(t::TypedTexture(image, sampler)))), std::invalid_argument);
        for (const auto& record : descriptors.records)
            EXPECT_TRUE(record.expired());
    }

    TEST_F(TypedBundleVulkanIntegrationTest, MoveAndContainerDestructionPreserveTheActiveFrameOwners) {
        auto manager = make_manager().independent(1);
        CountingManager descriptors(device);
        std::weak_ptr<vsl::impl::ResourceHeader> owner;
        {
            auto phase = manager.start_phase<vsl::ComputePhase>();
            {
                Bundle original(manager, descriptors, sizes());
                owner = original.get(phase).buffer<2, 0>().backend().backend().owner();
                auto moved = std::move(original);
                EXPECT_THROW(original.get(phase), std::logic_error);
                EXPECT_NO_THROW(moved.get(phase));
            }
            EXPECT_FALSE(owner.expired());
            ASSERT_EQ(phase.submit(), vsl::ComputePhase::SubmitResult::SUCCESS);
            ASSERT_TRUE(phase.completion().wait());
        }
        auto phase = manager.start_phase<vsl::ComputePhase>();
        ASSERT_EQ(phase.submit(), vsl::ComputePhase::SubmitResult::SUCCESS);
        ASSERT_TRUE(phase.completion().wait());
        EXPECT_TRUE(owner.expired());
    }
} // namespace
