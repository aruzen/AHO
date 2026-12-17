#include "support/render_fixture.hpp"
namespace {
    using GraphicsPipelineVulkanIntegrationTest = vsl_test::RenderVulkanIntegrationTest;
    TEST_F(GraphicsPipelineVulkanIntegrationTest, CreatesPipelineAndInvokesItToProducePixels) {
        ASSERT_TRUE(static_cast<bool>(pipeline->data_->pipeline));
        EXPECT_EQ(pipeline->data_->layout, layout->data_);
        ExpectTriangleColor(render([](auto& stream) { stream << vsl::command::Draw{3}; }));
    }
} // namespace
#include "support/compute_fixture.hpp"
#include <VSL/lifetime/resource_arena.hpp>
#include <VSL/operation/pipeline_ops.hpp>
#include <VSL/storage/layout.hpp>
#include <VSL/vulkan/commands/bind_graphic_resource.hpp>
#include <array>
#include <cstring>
namespace {
    using ComputePipelineVulkanIntegrationTest = vsl_test::ComputeVulkanIntegrationTest;
    TEST_F(ComputePipelineVulkanIntegrationTest, CreatesAndInvokesComputePipeline) {
        ASSERT_TRUE(static_cast<bool>(pipeline->data_->pipeline));
        EXPECT_EQ(pipeline->data_->layout, layout->data_);
        ExpectSequence(execute(211), 211);
    }
} // namespace

namespace {
    class PipelineSnapshotVulkanIntegrationTest : public vsl_test::RenderVulkanIntegrationTest {
        bool validate_vulkan() const override { return true; }
    };
    TEST_F(PipelineSnapshotVulkanIntegrationTest, FrozenCopyBuildsAfterOriginalShadersAndLayoutAreReleased) {
        auto frozen = layout->copy().freeze();
        std::weak_ptr<vsl::impl::ResourceHeader> weak_vertex = vertex->data_.owner();
        vertex.reset();
        fragment.reset();
        layout.reset();
        EXPECT_FALSE(weak_vertex.expired());
        pipeline.emplace(frozen, *pass);
        ExpectTriangleColor(render([](auto& stream) { stream << vsl::command::Draw{3}; }));
    }
    TEST_F(PipelineSnapshotVulkanIntegrationTest, EditingLayoutKeepsExistingPipelineSnapshotAlive) {
        const auto snapshot = pipeline->data_->layout;
        layout->add(vsl::pipeline_layout::Rasterization(vsl::pipeline_layout::CullingMode::FRONT));
        EXPECT_NE(layout->data_, snapshot);
        EXPECT_EQ(pipeline->data_->layout, snapshot);
        ExpectTriangleColor(render([](auto& stream) { stream << vsl::command::Draw{3}; }));
    }
    TEST_F(ComputePipelineVulkanIntegrationTest, FrozenLayoutBuildsComputePipelineAndEmptyStagesAreRejected) {
        auto frozen = layout->copy().freeze();
        pipeline.emplace(frozen);
        ExpectSequence(execute(223), 223);
        vsl::PipelineLayout empty(device);
        EXPECT_THROW(vsl::ComputePipeline{empty}, std::invalid_argument);
        EXPECT_THROW(vsl::ComputePipeline{vsl::PipelineLayoutAccessor{}}, std::invalid_argument);
    }
} // namespace

namespace {
    class PlacedPipelineVulkanIntegrationTest : public vsl_test::ComputeVulkanIntegrationTest {
        bool validate_vulkan() const override { return true; }
    };

    // arenaのslotに置いたlayoutとpipelineを、単独配置と同じoperationで作成・bind・更新する。
    TEST_F(PlacedPipelineVulkanIntegrationTest, ArenaSlotsUseTheSameOperationsAsDirectPipelines) {
        namespace lifetime = vsl::lifetime;
        namespace storage = vsl::storage;
        namespace operation = vsl::operation;
        using vsl::impl::PipelineImpl;
        using vsl::impl::PipelineLayoutImpl;
        constexpr auto plan = storage::plan_layout(std::array{storage::footprint_of<PipelineLayoutImpl>(), storage::footprint_of<PipelineImpl>()});
        static_assert(plan);
        auto builder = lifetime::ArenaBuilder::Create(device.data_, plan->slots);
        ASSERT_TRUE(builder);
        ASSERT_TRUE((builder->emplace<PipelineLayoutImpl, operation::PipelineLayoutRecipe>(0)));
        ASSERT_TRUE((builder->emplace<PipelineImpl, operation::PipelineRecipe>(1)));
        auto arena = std::move(*builder).publish();
        ASSERT_TRUE(arena);
        const auto block = arena->block(plan->slots);
        ASSERT_TRUE(block);
        auto& placed_layout = block->at<PipelineLayoutImpl>(plan->slots[0].offset);
        auto& placed_pipeline = block->at<PipelineImpl>(plan->slots[1].offset);

        const auto native = device.data_->device;
        placed_layout.info = std::make_shared<vsl::impl::CreateInfo>(*layout->data_->info);
        operation::rebuild_pipeline_layout(placed_layout, native);
        operation::validate_compute_pipeline(placed_layout);
        operation::create_compute_pipeline(placed_pipeline, native, placed_layout);
        ASSERT_TRUE(static_cast<bool>(placed_pipeline.pipeline));
        EXPECT_NE(placed_layout.pipeline_layout, layout->data_->pipeline_layout);

        auto manager = make_manager();
        constexpr std::uint32_t base = 227;
        {
            auto phase = manager.start_phase<vsl::ComputePhase>();
            auto commands = manager.get_buffer();
            commands.retain(arena->owner());
            const auto command = commands.data_->command_buffers[commands.get_current_buffer_idx()];
            operation::bind_pipeline(placed_pipeline, command);
            command.bindDescriptorSets(placed_pipeline.bind_point, placed_layout.pipeline_layout, 0, resource.data_->descriptor_set, {});
            operation::push_constants(placed_layout, command, vk::ShaderStageFlagBits::eCompute, 0, sizeof(base), &base);
            command.dispatch(COUNT, 1, 1);
            const vk::MemoryBarrier barrier{.srcAccessMask = vk::AccessFlagBits::eShaderWrite, .dstAccessMask = vk::AccessFlagBits::eHostRead};
            command.pipelineBarrier(vk::PipelineStageFlagBits::eComputeShader, vk::PipelineStageFlagBits::eHost, {}, barrier, {}, {});
        }
        native.waitIdle();
        std::array<std::uint32_t, COUNT> actual{};
        std::memcpy(actual.data(), output->data(sizeof(actual)).data, sizeof(actual));
        ExpectSequence(actual, base);
    }
} // namespace
