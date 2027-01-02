#include "support/compute_fixture.hpp"
#include "support/scoped_environment.hpp"
#include <VSL/lifetime/resource_placement.hpp>
#include <VSL/lifetime/descriptor_placement.hpp>
#include <VSL/operation/buffer_ops.hpp>
#include <VSL/operation/descriptor_ops.hpp>
#include <VSL/operation/image_ops.hpp>
#include <VSL/storage/layout.hpp>
#include <VSL/utils/typed_safe_resource.hpp>
#include <array>
#include <span>
namespace {
    enum class ImageReadBarrierMode {
        AUTOMATIC,
        COMPUTE,
        TYPED,
        MULTI_STAGE,
        ALL_GRAPHICS_COMPUTE
    };
    using SampledTexture = vsl::typed::ResourceBindingPoint<2, vsl::graphic_resource::Type::COMBINED_IMAGE_SAMPLER, vsl::ShaderFlag::COMPUTE>;
    using SampledImage = vsl::Image<vsl::ImageType::SAMPLED | vsl::ImageType::TRANSFER_DST>;
    vsl::command::ChangeImageBarrier make_shader_read_barrier(ImageReadBarrierMode mode, const SampledImage& image);

    using DescriptorVulkanIntegrationTest = vsl_test::ComputeVulkanIntegrationTest;
    constexpr std::array<std::uint8_t, 4> TEXEL{37, 83, 131, 255};

    class DescriptorImageReadVulkanIntegrationTest : public vsl_test::ComputeVulkanIntegrationTest {
        vsl_test::ScopedEnvironment _synchronization{"VK_LAYER_VALIDATE_SYNC", "1"};
        vsl_test::ScopedEnvironment _shader_accesses{"VK_LAYER_SYNCVAL_SHADER_ACCESSES_HEURISTIC", "1"};
        bool validate_vulkan() const override;

    protected:
        // uploadの内容をstorage imageとsampled imageへ転送し、compute shaderが両方から読んだ値を確認する。
        void expect_images_read(vsl::ImageAccessor storage, vsl::ImageAccessor sampled, vsl::SamplerAccessor sampler,
                                vsl::BufferAccessor& upload, vsl::command::ChangeImageBarrier shader_read);
    };

    class DescriptorImageBarrierVulkanIntegrationTest : public DescriptorImageReadVulkanIntegrationTest,
                                                        public testing::WithParamInterface<ImageReadBarrierMode> {};

    class DescriptorOwnershipVulkanIntegrationTest : public vsl_test::VulkanIntegrationTest {
        bool validate_vulkan() const override;
    };

    using Placement = vsl::lifetime::DescriptorPlacement;
    using OutputBuffer = vsl::StagingBuffer<vsl::MemoryType::STORAGE_BUFFER>;
    struct DescriptorBlock {
        vsl::GraphicResource first, second;
        OutputBuffer buffer;
    };

    DescriptorBlock place_descriptors(const vsl::LogicalDeviceAccessor& device, size_t bytes) {
        namespace lifetime = vsl::lifetime;
        namespace storage = vsl::storage;
        constexpr auto plan = storage::plan_layout(std::array{
            storage::footprint_of<vsl::impl::BufferImpl>(), storage::footprint_of<Placement::Layout>(),
            storage::footprint_of<Placement::Pool>(), storage::footprint_of<Placement::Set>(), storage::footprint_of<Placement::Set>()});
        static_assert(plan);
        auto builder = lifetime::ArenaBuilder::Create(device.data_, plan->slots).value();
        const auto output = lifetime::emplace_resource<vsl::operation::BufferRecipe>(builder, 0, vsl::impl::buffer_request<OutputBuffer>(bytes)).value();
        std::vector<vk::DescriptorSetLayoutBinding> schema{
            {.binding = 0, .descriptorType = vk::DescriptorType::eStorageBuffer, .descriptorCount = 1, .stageFlags = vk::ShaderStageFlagBits::eCompute}};
        const auto layout = builder.emplace<Placement::Layout, vsl::operation::BindingLayoutRecipe>(1, std::move(schema)).value();
        const std::array sizes{vk::DescriptorPoolSize{vk::DescriptorType::eStorageBuffer, 2}};
        const auto pool = Placement::EmplacePool(builder, 2, sizes).value();
        const auto first = Placement::EmplaceSet(builder, 3, pool, layout).value();
        const auto second = Placement::EmplaceSet(builder, 4, pool, layout).value();
        auto arena = std::move(builder).publish().value();
        return {{arena.share(first)}, {arena.share(second)}, OutputBuffer(lifetime::resource_ref<vsl::impl::BufferRef>(arena, output))};
    }

    TEST_F(DescriptorVulkanIntegrationTest, PlacedSetsBorrowTheirPoolLayoutAndOutputUntilCompletion) {
        std::weak_ptr<void> owner;
        auto commands = make_manager();
        auto phase = commands.start_phase<vsl::ComputePhase>();
        {
            auto block = place_descriptors(device, COUNT * sizeof(uint32_t));
            owner = block.buffer.backend().owner();
            auto parent = block.first.get_pool();
            EXPECT_EQ(parent.data_, block.second.get_pool().data_);
            EXPECT_NE(block.first.data_, block.second.data_);
            EXPECT_FALSE(owner.owner_before(parent.data_) || parent.data_.owner_before(owner));
            block.first.update(&block.buffer);
            block.second.update(&block.buffer);
            resource = block.first;
            output = block.buffer;
            ExpectSequence(execute(67), 67);
            resource = {};
            output.reset();
            phase << *pipeline << vsl::command::BindGraphicResource(block.second, vsl::graphic_resource::BindingDestination::COMPUTE);
            EXPECT_TRUE(block.buffer.backend().use_state()->busy());
            EXPECT_THROW(block.second.update(&block.buffer), std::logic_error);
        }
        EXPECT_FALSE(owner.expired());
        ASSERT_EQ(phase.submit(), vsl::ComputePhase::SubmitResult::SUCCESS);
        ASSERT_TRUE(phase.completion().wait());
        EXPECT_TRUE(owner.expired());
    }

    TEST_F(DescriptorVulkanIntegrationTest, IndirectCycleAcrossArenaAliasesPreservesThePreviousNativeBinding) {
        std::weak_ptr<void> last;
        {
            auto a = place_descriptors(device, COUNT * sizeof(uint32_t));
            auto b = place_descriptors(device, COUNT * sizeof(uint32_t));
            auto c = place_descriptors(device, COUNT * sizeof(uint32_t));
            last = c.first.data_;
            a.first.update(&b.buffer);
            a.second.update(&b.buffer);
            b.second.update(&c.buffer);
            c.first.update(&*output);
            a.first.update(&a.buffer);
            // a.second は引き続き b を所有する。c → a で循環させてはならない。
            EXPECT_THROW(c.first.update(&a.buffer), std::invalid_argument);
            resource = c.first;
            ExpectSequence(execute(139), 139);
            resource = {};
            a.second.update(&a.buffer);
            EXPECT_NO_THROW(c.first.update(&a.buffer));
            auto commands = make_manager();
            auto phase = commands.start_phase<vsl::ComputePhase>();
            c.first.resource_use()->record(commands.get_buffer());
            EXPECT_TRUE(a.buffer.backend().use_state()->busy());
            phase.cancel();
            EXPECT_FALSE(a.buffer.backend().use_state()->busy());
        }
        EXPECT_TRUE(last.expired());
    }

    TEST_F(DescriptorVulkanIntegrationTest, ExternalBindingKeepsItsBlockUntilCancelledRecordingReleasesTheSet) {
        auto commands = make_manager();
        auto phase = commands.start_phase<vsl::ComputePhase>();
        std::weak_ptr<void> external;
        {
            auto a = place_descriptors(device, COUNT * sizeof(uint32_t));
            {
                auto b = place_descriptors(device, COUNT * sizeof(uint32_t));
                external = b.first.data_;
                a.first.update(&b.buffer);
            }
            ASSERT_FALSE(external.expired());
            a.first.resource_use()->record(commands.get_buffer());
        }
        EXPECT_FALSE(external.expired());
        phase.cancel();
        EXPECT_TRUE(external.expired());
    }

    TEST_F(DescriptorOwnershipVulkanIntegrationTest, RolledBackParentsCannotBeBorrowedUntilReconstructed) {
        namespace storage = vsl::storage;
        constexpr auto plan = storage::plan_layout(std::array{storage::footprint_of<Placement::Layout>(),
                                                              storage::footprint_of<Placement::Pool>(), storage::footprint_of<Placement::Set>()});
        auto builder = vsl::lifetime::ArenaBuilder::Create(device.data_, plan->slots).value();
        const std::vector<vk::DescriptorSetLayoutBinding> schema{
            {.binding = 0, .descriptorType = vk::DescriptorType::eStorageBuffer, .descriptorCount = 1, .stageFlags = vk::ShaderStageFlagBits::eCompute}};
        const std::array sizes{vk::DescriptorPoolSize{vk::DescriptorType::eStorageBuffer, 1}};
        const auto layout = builder.emplace<Placement::Layout, vsl::operation::BindingLayoutRecipe>(0, schema).value();
        const auto pool = Placement::EmplacePool(builder, 1, sizes).value();
        ASSERT_TRUE(Placement::EmplaceSet(builder, 2, pool, layout));
        ASSERT_TRUE(builder.rollback());
        EXPECT_EQ(Placement::EmplaceSet(builder, 2, pool, layout).error(), vsl::lifetime::LifetimeError::PLAN_MISMATCH);
        EXPECT_EQ(builder.constructed(), 0u);
        ASSERT_TRUE((builder.emplace<Placement::Layout, vsl::operation::BindingLayoutRecipe>(0, schema)));
        ASSERT_TRUE(Placement::EmplacePool(builder, 1, sizes));
        ASSERT_TRUE(Placement::EmplaceSet(builder, 2, pool, layout));
        EXPECT_TRUE(std::move(builder).publish());
    }

    vsl::command::ChangeImageBarrier make_shader_read_barrier(ImageReadBarrierMode mode, const SampledImage& image) {
        using namespace vsl;
        constexpr auto old_layout = ImageLayout::TRANSFER_DST_OPTIMAL;
        constexpr auto new_layout = ImageLayout::SHADER_READ_ONLY_OPTIMAL;
        switch (mode) {
            case ImageReadBarrierMode::AUTOMATIC:
                return {image, old_layout, new_layout};
            case ImageReadBarrierMode::COMPUTE:
                return {image, old_layout, new_layout, ShaderFlag::COMPUTE};
            case ImageReadBarrierMode::TYPED:
                return SampledTexture::MakeShaderReadBarrier(image);
            case ImageReadBarrierMode::MULTI_STAGE:
                return {image, old_layout, new_layout, ShaderFlag::VERTEX | ShaderFlag::COMPUTE};
            case ImageReadBarrierMode::ALL_GRAPHICS_COMPUTE:
                return {image, old_layout, new_layout, ShaderFlag::ALL_GRAPHICS | ShaderFlag::COMPUTE};
        }
        throw std::logic_error("Unknown shader read barrier mode");
    }

    bool DescriptorImageReadVulkanIntegrationTest::validate_vulkan() const {
        return true;
    }

    bool DescriptorOwnershipVulkanIntegrationTest::validate_vulkan() const {
        return true;
    }
    TEST_F(DescriptorOwnershipVulkanIntegrationTest, OrdinaryScopeExitReleasesPoolAndResourceWithoutDestroy) {
        std::weak_ptr<vsl::impl::GraphicResourcePoolImpl> weak_pool;
        std::weak_ptr<vsl::impl::GraphicResourceImpl> weak_resource;
        {
            vsl::GraphicResourceManager manager(device);
            vsl::graphic_resource::BindingLayout layout(device, vsl::graphic_resource::Type::STORAGE_BUFFER, vsl::ShaderFlag::COMPUTE);
            auto [pool, allocated] = manager.make(std::vector{layout});
            weak_pool = pool.data_;
            weak_resource = allocated.front().data_;
        }
        EXPECT_TRUE(weak_resource.expired());
        EXPECT_TRUE(weak_pool.expired());
    }
    TEST_F(DescriptorOwnershipVulkanIntegrationTest, ResourceKeepsItsLayoutUntilTheLastAliasIsReleased) {
        vsl::GraphicResourceManager manager(device);
        vsl::GraphicResource retained;
        std::weak_ptr<vsl::impl::ResourceHeader> weak_layout;
        {
            vsl::graphic_resource::BindingLayout layout(device, vsl::graphic_resource::Type::STORAGE_BUFFER, vsl::ShaderFlag::COMPUTE);
            weak_layout = layout.data_.owner();
            auto [pool, allocated] = manager.make(std::vector{layout});
            retained = allocated.front();
        }
        EXPECT_FALSE(weak_layout.expired());
        retained = {};
        EXPECT_TRUE(weak_layout.expired());
    }
    TEST(BindingPointTest, ComparisonIncludesBindingTypeStageAndAmount) {
        using namespace vsl::graphic_resource;
        BindingPoint first{2, Type::STORAGE_BUFFER, vsl::ShaderFlag::COMPUTE, 1};
        EXPECT_EQ(first, (BindingPoint{2, Type::STORAGE_BUFFER, vsl::ShaderFlag::COMPUTE, 1}));
        EXPECT_NE(first, (BindingPoint{3, Type::STORAGE_BUFFER, vsl::ShaderFlag::COMPUTE, 1}));
        EXPECT_EQ(static_cast<unsigned>(Type::STORAGE_BUFFER),
                  static_cast<unsigned>(vk::DescriptorType::eStorageBuffer));
        EXPECT_EQ(static_cast<unsigned>(BindingDestination::COMPUTE),
                  static_cast<unsigned>(vk::PipelineBindPoint::eCompute));
    }
    TEST_F(DescriptorVulkanIntegrationTest, VectorAndInitializerLayoutsPreservePointsAndAutomaticNumbers) {
        using namespace vsl::graphic_resource;
        const std::vector<BindingPoint> points{{7, Type::UNIFORM_BUFFER, vsl::ShaderFlag::VERTEX, 2},
                                               {UINT32_MAX, Type::STORAGE_BUFFER, vsl::ShaderFlag::COMPUTE, 1}};
        BindingLayout layout(device, points);
        auto expected = points;
        expected[1].binding = 1;
        EXPECT_EQ(layout.get_binding_points(), expected);
        EXPECT_EQ(binding->get_binding_points(),
                  (std::vector<BindingPoint>{{0, Type::STORAGE_BUFFER, vsl::ShaderFlag::COMPUTE, 1}}));
    }
    TEST_F(DescriptorVulkanIntegrationTest, ResourcePoolAndManagerIdentityArePreserved) {
        EXPECT_EQ(pool.get_manager(), &*resources);
        EXPECT_EQ(resource.get_pool().data_, pool.data_);
        ExpectSequence(execute(17), 17);
    }
    TEST_F(DescriptorVulkanIntegrationTest, BindsSingleAndRepeatedLayoutsWithExplicitTypeUpdates) {
        using namespace vsl::graphic_resource;
        auto [single_ok, single] = pool.bind(*binding);
        ASSERT_TRUE(single_ok);
        ASSERT_TRUE(single.data_);
        single.update(&*output, 0, Type::STORAGE_BUFFER, 0, COUNT * sizeof(std::uint32_t));
        auto [many_ok, many] = pool.bind(2, *binding);
        ASSERT_TRUE(many_ok);
        ASSERT_EQ(many.size(), 2u);
        EXPECT_NE(many[0].data_->descriptor_set, many[1].data_->descriptor_set);
        EXPECT_EQ(many[0].get_pool().data_, pool.data_);
        EXPECT_EQ(single.data_->layout, binding->data_.get());
        EXPECT_NO_THROW(single.update(&*output));
        for (auto& entry : many) {
            EXPECT_EQ(entry.data_->layout, binding->data_.get());
            EXPECT_NO_THROW(entry.update(&*output));
        }
        resource = single;
        ExpectSequence(execute(23), 23);
    }
    TEST_F(DescriptorVulkanIntegrationTest, ValueUpdatePreservesBufferDataAndRange) {
        resource.update(*output, 0, vsl::graphic_resource::Type::STORAGE_BUFFER, 0, COUNT * sizeof(std::uint32_t));
        ExpectSequence(execute(31), 31);
    }
    TEST_F(DescriptorVulkanIntegrationTest, SingleBindingConstructorsRetainDeviceOwner) {
        using namespace vsl::graphic_resource;
        BindingLayout explicit_binding(device, 2, Type::UNIFORM_BUFFER, vsl::ShaderFlag::VERTEX, 1);
        // 親Deviceは所有単位のheaderが保持する。
        EXPECT_EQ(explicit_binding.data_.owner()->device, device.data_);
        EXPECT_EQ(explicit_binding.get_binding_points(),
                  (std::vector<BindingPoint>{{2, Type::UNIFORM_BUFFER, vsl::ShaderFlag::VERTEX, 1}}));
        BindingLayout automatic(device, Type::UNIFORM_BUFFER, vsl::ShaderFlag::VERTEX);
        EXPECT_EQ(automatic.data_.owner()->device, device.data_);
        EXPECT_EQ(automatic.get_binding_points().front().binding, 0u);
        EXPECT_EQ(automatic.data_->layout_bindings.front().binding, 0u);
    }
    TEST_F(DescriptorVulkanIntegrationTest, ExplicitSentinelsUseTheSameAutomaticBindingAsTheVectorConstructor) {
        using namespace vsl::graphic_resource;
        for (const auto sentinel : {std::size_t{UINT32_MAX}, std::size_t(-1)}) {
            BindingLayout automatic(device, sentinel, Type::STORAGE_BUFFER, vsl::ShaderFlag::COMPUTE, 3);
            EXPECT_EQ(automatic.data_.owner()->device, device.data_);
            ASSERT_EQ(automatic.data_->layout_bindings.size(), 1u);
            EXPECT_EQ(automatic.data_->layout_bindings[0].binding, 0u);
            EXPECT_EQ(automatic.get_binding_points(),
                      (std::vector<BindingPoint>{{0, Type::STORAGE_BUFFER, vsl::ShaderFlag::COMPUTE, 3}}));
        }
    }
} // namespace
#include "support/image_transfer_fixture.hpp"
namespace {
    void DescriptorImageReadVulkanIntegrationTest::expect_images_read(vsl::ImageAccessor storage, vsl::ImageAccessor sampled, vsl::SamplerAccessor sampler,
                                                                      vsl::BufferAccessor& upload, vsl::command::ChangeImageBarrier shader_read) {
        using namespace vsl::graphic_resource;
        pipeline.reset();
        layout.reset();
        binding.emplace(device, std::initializer_list<BindingPoint>{
                                    {0, Type::STORAGE_BUFFER, vsl::ShaderFlag::COMPUTE, 1},
                                    {1, Type::STORAGE_IMAGE, vsl::ShaderFlag::COMPUTE, 1},
                                    SampledTexture::VALUE});
        auto [image_pool, allocated] = resources->make(std::vector{*binding});
        struct ReclaimCycle {
            vsl::GraphicResourcePool pool;
            ~ReclaimCycle() {
                pool.data_->resources.clear();
            }
        } reclaim{image_pool};
        ASSERT_EQ(allocated.size(), 1u);
        resource = allocated.front();
        shader.emplace(device, vsl_test::shader_path("images.comp.spv"));
        layout.emplace(device, vsl::pipeline_layout::ShaderGroup("images", {*shader}),
                       vsl::pipeline_layout::ResourceBinding{{*binding}});
        pipeline.emplace(*layout);
        resource.update(&*output);
        resource.update(storage, 1);
        resource.update(sampled, sampler, 2, Type::COMBINED_IMAGE_SAMPLER);
        auto manager = make_manager();
        {
            auto phase = manager.start_phase<vsl::ComputePhase>();
            auto change = [&](vsl::ImageAccessor image, vk::ImageLayout old_layout, vk::ImageLayout new_layout,
                              vk::AccessFlags source, vk::AccessFlags destination) {
                vk::ImageMemoryBarrier barrier{};
                barrier.oldLayout = old_layout;
                barrier.newLayout = new_layout;
                barrier.srcAccessMask = source;
                barrier.dstAccessMask = destination;
                barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                barrier.image = image.data_->image;
                barrier.subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
                auto buffer = manager.get_buffer();
                buffer.data_->command_buffers[buffer.get_current_buffer_idx()].pipelineBarrier(
                    vk::PipelineStageFlagBits::eAllCommands, vk::PipelineStageFlagBits::eAllCommands, {}, {}, {},
                    barrier);
            };
            change(storage, vk::ImageLayout::eUndefined, vk::ImageLayout::eGeneral, {},
                   vk::AccessFlagBits::eTransferWrite);
            phase << vsl::command::CopyBufferToImage(storage, &upload, vsl::ImageLayout::GENERAL);
            change(storage, vk::ImageLayout::eGeneral, vk::ImageLayout::eGeneral,
                   vk::AccessFlagBits::eTransferWrite, vk::AccessFlagBits::eShaderRead);
            change(sampled, vk::ImageLayout::eUndefined, vk::ImageLayout::eTransferDstOptimal, {},
                   vk::AccessFlagBits::eTransferWrite);
            phase << vsl::command::CopyBufferToImage(sampled, &upload, vsl::ImageLayout::TRANSFER_DST_OPTIMAL);
            phase << shader_read;
            phase << *pipeline << vsl::command::BindGraphicResource(resource, BindingDestination::COMPUTE)
                  << vsl::command::Dispatch(1, 1, 1);
            vk::MemoryBarrier barrier{};
            barrier.srcAccessMask = vk::AccessFlagBits::eShaderWrite;
            barrier.dstAccessMask = vk::AccessFlagBits::eHostRead;
            auto buffer = manager.get_buffer();
            buffer.data_->command_buffers[buffer.get_current_buffer_idx()].pipelineBarrier(
                vk::PipelineStageFlagBits::eComputeShader, vk::PipelineStageFlagBits::eHost, {}, barrier, {}, {});
        }
        device.data_->device.waitIdle();
        auto mapped = output->data(2 * sizeof(std::uint32_t));
        std::array<std::uint32_t, 2> actual{};
        std::memcpy(actual.data(), mapped.data, sizeof(actual));
        EXPECT_EQ(actual, (std::array<std::uint32_t, 2>{TEXEL[0], TEXEL[1]}));
    }

    TEST_P(DescriptorImageBarrierVulkanIntegrationTest, ImageAndCombinedSamplerUpdatesReachComputeShader) {
        using StorageImage = vsl::Image<vsl::ImageType::STORAGE | vsl::ImageType::TRANSFER_DST>;
        StorageImage storage(device, 1, 1, vsl::data_format::UNSIGNED_NORMALIZED8_RGBA);
        SampledImage sampled(device, 1, 1, vsl::data_format::UNSIGNED_NORMALIZED8_RGBA);
        vsl::Sampler sampler(device, vsl::SamplingMode::NEAREST, vsl::EdgeMode::CLAMP_TO_EDGE);
        vsl::StagingBuffer<vsl::MemoryType::TRANSFER_SOURCE> upload(device, TEXEL);
        expect_images_read(storage, sampled, sampler, upload, make_shader_read_barrier(GetParam(), sampled));
    }

    // 型の異なる資源を一つのarenaへ置き、単独生成と同じ転送・barrier・descriptor経路で使う。
    TEST_F(DescriptorImageReadVulkanIntegrationTest, MixedArenaResourcesReachComputeShader) {
        namespace lifetime = vsl::lifetime;
        namespace operation = vsl::operation;
        namespace storage = vsl::storage;
        using enum vsl::ImageType;
        constexpr auto plan = storage::plan_layout(std::array{storage::footprint_of<vsl::impl::BufferImpl>(), storage::footprint_of<vsl::impl::ImageImpl>(),
                                                              storage::footprint_of<vsl::impl::ImageImpl>(), storage::footprint_of<vsl::impl::SamplerImpl>()});
        static_assert(plan);
        auto builder = lifetime::ArenaBuilder::Create(device.data_, plan->slots);
        ASSERT_TRUE(builder);
        const auto image_request = [](vsl::ImageType usage) {
            return vsl::impl::ImageRequest{.usage = usage, .properties = vsl::MemoryProperty::DEVICE_LOCAL, .width = 1, .height = 1, .format = vk::Format::eR8G8B8A8Unorm};
        };
        const auto upload_key = lifetime::emplace_resource<operation::BufferRecipe>(*builder, 0, vsl::impl::BufferRequest{.size = sizeof(TEXEL), .usage = vsl::MemoryType::TRANSFER_SOURCE, .properties = vsl::MemoryProperty::HOST_VISIBLE});
        ASSERT_TRUE(upload_key);
        const auto stored_key = lifetime::emplace_resource<operation::ImageRecipe>(*builder, 1, image_request(STORAGE | TRANSFER_DST));
        ASSERT_TRUE(stored_key);
        // 単独生成と同じ検査で構築前に拒否し、構築済みのslotは変えない。
        EXPECT_THROW(lifetime::emplace_resource<operation::ImageRecipe>(*builder, 2, vsl::impl::ImageRequest{}), std::invalid_argument);
        EXPECT_EQ(builder->constructed(), 2u);
        const auto sampled_key = lifetime::emplace_resource<operation::ImageRecipe>(*builder, 2, image_request(SAMPLED | TRANSFER_DST));
        ASSERT_TRUE(sampled_key);
        EXPECT_THROW(lifetime::emplace_resource<operation::SamplerRecipe>(*builder, 3, vsl::impl::SamplerRequest{static_cast<vsl::SamplingMode>(-1)}), std::invalid_argument);
        const auto sampler_key = lifetime::emplace_resource<operation::SamplerRecipe>(*builder, 3, vsl::impl::SamplerRequest{vsl::SamplingMode::NEAREST, vsl::EdgeMode::CLAMP_TO_EDGE});
        ASSERT_TRUE(sampler_key);
        auto arena = std::move(*builder).publish();
        ASSERT_TRUE(arena);
        vsl::BufferAccessor upload(lifetime::resource_ref<vsl::impl::BufferRef>(*arena, *upload_key));
        upload.data().write(std::as_bytes(std::span(TEXEL)));
        const vsl::ImageAccessor stored{lifetime::resource_ref<vsl::impl::ImageRef>(*arena, *stored_key)};
        const vsl::ImageAccessor sampled{lifetime::resource_ref<vsl::impl::ImageRef>(*arena, *sampled_key)};
        const vsl::SamplerAccessor sampler{lifetime::resource_ref<vsl::impl::SamplerRef>(*arena, *sampler_key)};
        EXPECT_NE(stored.data_, sampled.data_);
        EXPECT_EQ(stored.data_.owner(), upload.backend().owner());
        expect_images_read(stored, sampled, sampler, upload,
                           vsl::command::ChangeImageBarrier(sampled, vsl::ImageLayout::TRANSFER_DST_OPTIMAL, vsl::ImageLayout::SHADER_READ_ONLY_OPTIMAL, vsl::ShaderFlag::COMPUTE));
    }

    INSTANTIATE_TEST_SUITE_P(ShaderReadStages, DescriptorImageBarrierVulkanIntegrationTest,
                             testing::Values(ImageReadBarrierMode::AUTOMATIC, ImageReadBarrierMode::COMPUTE,
                                             ImageReadBarrierMode::TYPED, ImageReadBarrierMode::MULTI_STAGE,
                                             ImageReadBarrierMode::ALL_GRAPHICS_COMPUTE));
} // namespace

namespace {
    TEST_F(DescriptorVulkanIntegrationTest, HolderValueUpdateUsesItsOffsetAndSizeForTheComputeOutput) {
        const std::size_t offset = std::max<std::size_t>(16, physical.data_->props->limits.minStorageBufferOffsetAlignment);
        std::vector<std::uint32_t> initial(offset / sizeof(std::uint32_t) + COUNT, 0xa5a5a5a5u);
        StorageBuffer buffer(device, initial.data(), initial.size());
        {
            auto mapped = buffer.data(COUNT * sizeof(std::uint32_t), offset);
            resource.update(buffer, std::move(mapped), 0, vsl::graphic_resource::Type::STORAGE_BUFFER);
        }
        std::uint32_t base = 113;
        auto manager = make_manager();
        {
            auto phase = manager.start_phase<vsl::ComputePhase>();
            auto stream = phase << *pipeline;
            stream << vsl::command::BindGraphicResource(resource, vsl::graphic_resource::BindingDestination::COMPUTE)
                   << vsl::command::PushConstant(*layout, vsl::ShaderFlag::COMPUTE, base)
                   << vsl::command::Dispatch(COUNT, 1, 1);
            vk::MemoryBarrier barrier{};
            barrier.srcAccessMask = vk::AccessFlagBits::eShaderWrite;
            barrier.dstAccessMask = vk::AccessFlagBits::eHostRead;
            auto commands = manager.get_buffer();
            commands.data_->command_buffers[commands.get_current_buffer_idx()].pipelineBarrier(
                vk::PipelineStageFlagBits::eComputeShader, vk::PipelineStageFlagBits::eHost, {}, barrier, {}, {});
        }
        device.data_->device.waitIdle();
        auto mapped = buffer.data(initial.size() * sizeof(std::uint32_t));
        const auto* actual = static_cast<const std::uint32_t*>(mapped.data);
        for (std::size_t i = 0; i < offset / sizeof(std::uint32_t); ++i)
            EXPECT_EQ(actual[i], 0xa5a5a5a5u);
        for (std::size_t i = 0; i < COUNT; ++i)
            EXPECT_EQ(actual[offset / sizeof(std::uint32_t) + i], base + i);
    }
} // namespace

namespace {
    TEST_F(DescriptorVulkanIntegrationTest, BufferUpdatesRejectEmptyAndOutOfBoundsRangesBeforeCallingVulkan) {
        const auto bytes = COUNT * sizeof(std::uint32_t);
        EXPECT_THROW(resource.update(&*output, 0, std::nullopt, bytes), vsl::exceptions::RuntimeException);
        EXPECT_THROW(resource.update(&*output, 0, std::nullopt, bytes + 1), vsl::exceptions::RuntimeException);
        EXPECT_THROW(resource.update(&*output, 0, std::nullopt, 0, 0), vsl::exceptions::RuntimeException);
        EXPECT_THROW(resource.update(&*output, 0, std::nullopt, 0, bytes + 1), vsl::exceptions::RuntimeException);
    }
    TEST_F(DescriptorVulkanIntegrationTest, DefaultBufferRangeAtAnOffsetDoesNotExceedTheRequestedStorage) {
        const auto offset = std::max<std::size_t>(16, physical.data_->props->limits.minStorageBufferOffsetAlignment);
        StorageBuffer buffer(device, std::size_t{offset + COUNT * sizeof(std::uint32_t)});
        resource.update(&buffer, 0, std::nullopt, offset);
    }
    TEST_F(DescriptorVulkanIntegrationTest, DefaultExplicitAndWholeBufferRangesWriteOnlyTheSelectedTailOnGPU) {
        const auto offset = std::max<std::size_t>(16, physical.data_->props->limits.minStorageBufferOffsetAlignment);
        const std::vector<std::uint32_t> initial(offset / sizeof(std::uint32_t) + COUNT, 0xa5a5a5a5u);
        StorageBuffer buffer(device, initial.data(), initial.size());
        std::vector<std::optional<std::size_t>> ranges{std::nullopt, COUNT * sizeof(std::uint32_t)};
        if constexpr (sizeof(std::size_t) >= sizeof(vk::DeviceSize))
            ranges.emplace_back(static_cast<std::size_t>(VK_WHOLE_SIZE));
        for (auto range : ranges) {
            ASSERT_TRUE(buffer.copy(initial.data(), initial.size()));
            resource.update(&buffer, 0, std::nullopt, offset, range);
            const std::uint32_t base = 137;
            auto manager = make_manager();
            {
                auto phase = manager.start_phase<vsl::ComputePhase>();
                auto stream = phase << *pipeline;
                stream << vsl::command::BindGraphicResource(resource, vsl::graphic_resource::BindingDestination::COMPUTE)
                       << vsl::command::PushConstant(*layout, vsl::ShaderFlag::COMPUTE, base)
                       << vsl::command::Dispatch(COUNT, 1, 1);
                vk::MemoryBarrier barrier{};
                barrier.srcAccessMask = vk::AccessFlagBits::eShaderWrite;
                barrier.dstAccessMask = vk::AccessFlagBits::eHostRead;
                auto commands = manager.get_buffer();
                commands.data_->command_buffers[commands.get_current_buffer_idx()].pipelineBarrier(
                    vk::PipelineStageFlagBits::eComputeShader, vk::PipelineStageFlagBits::eHost, {}, barrier, {}, {});
            }
            device.data_->device.waitIdle();
            auto mapped = buffer.data(initial.size() * sizeof(std::uint32_t));
            const auto* actual = static_cast<const std::uint32_t*>(mapped.data);
            for (std::size_t i = 0; i < offset / sizeof(std::uint32_t); ++i)
                EXPECT_EQ(actual[i], initial[i]);
            for (std::size_t i = 0; i < COUNT; ++i)
                EXPECT_EQ(actual[offset / sizeof(std::uint32_t) + i], base + i);
        }
    }
} // namespace

namespace {
    TEST_F(DescriptorOwnershipVulkanIntegrationTest, PoolAndResourceRemainUsableAfterManagerMoveAndDestruction) {
        using namespace vsl::graphic_resource;
        BindingLayout layout(device, Type::STORAGE_BUFFER, vsl::ShaderFlag::COMPUTE);
        vsl::StagingBuffer<vsl::MemoryType::STORAGE_BUFFER> buffer(device, 16);
        Pool pool;
        Resource retained;
        {
            vsl::GraphicResourceManager manager(device);
            auto [created, allocated] = manager.make(std::vector{layout}, std::map<Type, std::size_t>{{Type::STORAGE_BUFFER, 3}});
            pool = created;
            retained = allocated.front();
            auto moved = std::move(manager);
            EXPECT_EQ(pool.get_manager(), &moved);
            retained.update(&buffer);
            auto [success, extra] = pool.bind(layout);
            ASSERT_TRUE(success);
            extra.update(&buffer);
        }
        EXPECT_EQ(pool.get_manager(), nullptr);
        EXPECT_NO_THROW(retained.update(&buffer));
        auto [success, extra] = pool.bind(2, layout);
        ASSERT_TRUE(success);
        ASSERT_EQ(extra.size(), 2u);
        EXPECT_NO_THROW(extra.front().update(&buffer));
    }
    TEST_F(DescriptorOwnershipVulkanIntegrationTest, ManagerCopyAndAssignmentDoNotLeaveDanglingPoolObservers) {
        using namespace vsl::graphic_resource;
        vsl::GraphicResourceManager manager(device);
        auto pool = manager.make(std::map<Type, std::size_t>{{Type::STORAGE_BUFFER, 1}});
        auto copied = manager;
        BindingLayout layout(device, Type::STORAGE_BUFFER, vsl::ShaderFlag::COMPUTE);
        auto [success, resource] = pool.bind(layout);
        ASSERT_TRUE(success);
        manager = vsl::GraphicResourceManager(device);
        EXPECT_EQ(pool.get_manager(), nullptr);
        vsl::StagingBuffer<vsl::MemoryType::STORAGE_BUFFER> buffer(device, 16);
        EXPECT_NO_THROW(resource.update(&buffer));
        copied.destroy(pool);
        EXPECT_THROW(resource.update(&buffer), std::logic_error);
        EXPECT_THROW(pool.bind(layout), std::logic_error);
        EXPECT_THROW(pool.bind(1, layout), std::logic_error);
        EXPECT_THROW(pool.bind(std::vector{layout}), std::logic_error);
    }
    TEST_F(DescriptorOwnershipVulkanIntegrationTest, UpdatedBuffersAreOwnedPerBindingAndReplacementReleasesTheOldBuffer) {
        using namespace vsl::graphic_resource;
        vsl::GraphicResourceManager manager(device);
        BindingLayout layout(device, Type::STORAGE_BUFFER, vsl::ShaderFlag::COMPUTE);
        auto [pool, allocated] = manager.make(std::vector{layout});
        auto resource = allocated.front();
        std::weak_ptr<vsl::impl::ResourceHeader> weak;
        {
            vsl::StagingBuffer<vsl::MemoryType::STORAGE_BUFFER> buffer(device, 16);
            weak = buffer.backend().owner();
            resource.update(&buffer);
        }
        EXPECT_FALSE(weak.expired());
        vsl::StagingBuffer<vsl::MemoryType::STORAGE_BUFFER> replacement(device, 16);
        resource.update(&replacement);
        EXPECT_TRUE(weak.expired());
    }
    TEST_F(DescriptorOwnershipVulkanIntegrationTest, DroppingTheLastResourceAliasReleasesItsNativeSetAndOwners) {
        using namespace vsl::graphic_resource;
        vsl::GraphicResourceManager manager(device);
        BindingLayout layout(device, Type::STORAGE_BUFFER, vsl::ShaderFlag::COMPUTE);
        auto pool = manager.make(std::map<Type, std::size_t>{{Type::STORAGE_BUFFER, 1}});
        std::weak_ptr<vsl::impl::GraphicResourceImpl> weak;
        {
            auto [success, resource] = pool.bind(layout);
            ASSERT_TRUE(success);
            weak = resource.data_;
        }
        EXPECT_TRUE(weak.expired());
        auto [success, replacement] = pool.bind(layout);
        EXPECT_TRUE(success);
        EXPECT_EQ(pool.data_->resources.size(), 1u);
        auto [empty_ok, empty] = pool.bind(0, layout);
        EXPECT_TRUE(empty_ok);
        EXPECT_TRUE(empty.empty());
        auto [vector_ok, vector] = pool.bind(std::vector<BindingLayout>{});
        EXPECT_TRUE(vector_ok);
        EXPECT_TRUE(vector.empty());
    }
} // namespace

namespace {
    TEST_F(DescriptorOwnershipVulkanIntegrationTest, ImageAndSamplerOwnersSurviveTheirWrappers) {
        using namespace vsl::graphic_resource;
        vsl::GraphicResourceManager manager(device);
        BindingLayout layout(device, {{0, Type::STORAGE_IMAGE, vsl::ShaderFlag::COMPUTE, 1},
                                      {1, Type::COMBINED_IMAGE_SAMPLER, vsl::ShaderFlag::COMPUTE, 1}});
        auto [pool, allocated] = manager.make(std::vector{layout});
        std::weak_ptr<vsl::impl::ResourceHeader> weak_image;
        std::weak_ptr<vsl::impl::ResourceHeader> weak_sampler;
        {
            vsl::Image<vsl::ImageType::STORAGE | vsl::ImageType::SAMPLED> image(device, 1, 1, vsl::data_format::UNSIGNED_NORMALIZED8_RGBA);
            vsl::Sampler sampler(device, vsl::SamplingMode::NEAREST, vsl::EdgeMode::CLAMP_TO_EDGE);
            weak_image = image.data_.owner();
            weak_sampler = sampler.data_.owner();
            allocated.front().update(image, 0);
            allocated.front().update(image, sampler, 1);
        }
        EXPECT_FALSE(weak_image.expired());
        EXPECT_FALSE(weak_sampler.expired());
        allocated.clear();
        EXPECT_TRUE(weak_image.expired());
        EXPECT_TRUE(weak_sampler.expired());
    }
} // namespace

namespace {
    TEST_F(DescriptorVulkanIntegrationTest, MissingBufferBindingReportsItsCauseAndKeepsValidBindingsUsable) {
        bool rejected = false;
        try {
            resource.update(&*output, 99);
        } catch (const vsl::exceptions::RuntimeException& error) {
            rejected = true;
            EXPECT_NE(error.reason.find("binding"), std::string::npos) << error.reason;
        }
        ASSERT_TRUE(rejected) << "An unknown binding must not reach Vulkan with an unset descriptor type";
        resource.update(&*output);
        ExpectSequence(execute(149), 149);
    }
    TEST_F(DescriptorVulkanIntegrationTest, ExplicitBufferTypeWorksWithoutLayoutMetadataWhileInferenceReportsTheMissingLayout) {
        resource.data_->layout = {};
        try {
            resource.update(&*output);
            FAIL() << "Inferring the descriptor type requires layout metadata";
        } catch (const vsl::exceptions::RuntimeException& error) {
            EXPECT_NE(error.reason.find("Layout"), std::string::npos);
        }
        EXPECT_NO_THROW(resource.update(&*output, 0, vsl::graphic_resource::Type::STORAGE_BUFFER));
    }

    TEST_F(DescriptorVulkanIntegrationTest, PlacedLayoutsRequireAnOwnerWithADevice) {
        using namespace vsl::graphic_resource;
        const BindingLayout direct(device, {{0, Type::UNIFORM_BUFFER, vsl::ShaderFlag::COMPUTE}});
        EXPECT_NO_THROW(BindingLayout{direct.data_});
        // 実体とhandleが有効でも、ownerがなければ確保時にDeviceを解決できないため拒否する。
        EXPECT_THROW(BindingLayout(vsl::impl::BindingLayoutRef(*direct.data_, {})), std::invalid_argument);
        EXPECT_THROW(BindingLayout(vsl::impl::BindingLayoutRef(*direct.data_, std::make_shared<vsl::impl::ResourceHeader>())), std::invalid_argument);
        EXPECT_THROW(BindingLayout(vsl::impl::BindingLayoutRef{}), std::invalid_argument);
    }
} // namespace
