#include <VSL/vulkan/resource_use.hpp>
#include <VSL/utils/typed_batch.hpp>
#include "support/render_fixture.hpp"
#include "../../src/vulkan/submission.hpp"
#include <functional>

namespace {
    namespace t = vsl::typed;
    class ResourceUseVulkanIntegrationTest : public vsl_test::VulkanIntegrationTest {
        bool validate_vulkan() const override { return true; }
    };
    class TrackedDrawVulkanIntegrationTest : public vsl_test::RenderVulkanIntegrationTest {
        bool validate_vulkan() const override { return true; }
    };
    struct Vertex {
        float xy[2];
        float rgb[3];
    };
    using Record = t::VertexRecord<Vertex, VSL_VERTEX_MEMBER(Vertex, xy), VSL_VERTEX_MEMBER(Vertex, rgb)>;
    using Input = t::TypedVertexInput<Record::Binding<0>>;
    const std::array<Vertex, 3> VERTICES{{{{-1, -1}, {.25f, .5f, .75f}}, {{3, -1}, {.25f, .5f, .75f}}, {{-1, 3}, {.25f, .5f, .75f}}}};
    using Set = t::DescriptorSet<0, t::UniformBinding<0, std::uint32_t, vsl::ShaderFlag::COMPUTE>, t::StorageBinding<1, std::uint32_t, vsl::ShaderFlag::COMPUTE>>;
    using Schema = t::ResourceSchema<Set>;

    // 使用の観測を始める経路。OTHER_は、登録した状態とは別の状態の観測から再入する。
    enum class Observation {
        BUSY,
        WAIT_ALL,
        OTHER_BUSY,
        OTHER_WAIT_ALL,
    };

    // stateの使用として送信し、使用完了の保持の最後のownerが外れた時点でcallbackを呼ぶ。
    vsl::Completion submit_with_release(vsl::CommandManager manager, const vsl::ResourceUseState& state, std::function<void()> on_release);

    vsl::Completion submit_with_release(vsl::CommandManager manager, const vsl::ResourceUseState& state, std::function<void()> on_release) {
        vsl::ComputePhase phase(manager);
        state.mark_used(phase.completion());
        {
            vsl::impl::CompletionRetention retention(manager.get_buffer(), 1);
            retention.add(std::shared_ptr<int>(new int(0), [on_release = std::move(on_release)](int* value) {
                delete value;
                on_release();
            }));
            retention.commit();
        }
        auto result = phase.completion();
        EXPECT_EQ(phase.submit(), vsl::ComputePhase::SubmitResult::SUCCESS);
        return result;
    }

    TEST_F(ResourceUseVulkanIntegrationTest, MultipleRecordingPhasesBlockCpuWritesUntilEveryUseFinishes) {
        auto manager = make_manager().independent(1);
        auto other = manager.independent(1);
        vsl::ResourceUseState state;
        EXPECT_FALSE(state.busy());
        EXPECT_TRUE(state.wait(0));
        EXPECT_THROW(state.mark_used({}), std::logic_error);
        auto first = manager.start_phase<vsl::ComputePhase>();
        auto second = other.start_phase<vsl::ComputePhase>();
        state.mark_used(first.completion());
        state.mark_used(first.completion());
        state.mark_used(second.completion());
        EXPECT_TRUE(state.busy());
        EXPECT_FALSE(state.wait(0));
        EXPECT_THROW(state.require_idle(), std::logic_error);
        EXPECT_THROW(state.check_available(first.completion()), std::logic_error);
        ASSERT_EQ(second.submit(), vsl::ComputePhase::SubmitResult::SUCCESS);
        ASSERT_TRUE(second.completion().wait());
        EXPECT_TRUE(state.busy());
        first.cancel();
        EXPECT_TRUE(state.wait(0));
        EXPECT_FALSE(state.busy());
    }

    TEST_F(ResourceUseVulkanIntegrationTest, SubmissionRetainsTheOwnerWithoutRetainingTheUseState) {
        auto manager = make_manager().independent(1);
        std::weak_ptr<int> owner;
        std::weak_ptr<vsl::ResourceUseState> state;
        {
            auto phase = manager.start_phase<vsl::ComputePhase>();
            {
                auto value = std::make_shared<int>(9);
                auto tracking = std::make_shared<vsl::ResourceUseState>();
                owner = value;
                state = tracking;
                vsl::ResourceUse{tracking, value}.record(manager.get_buffer());
            }
            EXPECT_TRUE(state.expired());
            EXPECT_FALSE(owner.expired());
            ASSERT_EQ(phase.submit(), vsl::ComputePhase::SubmitResult::SUCCESS);
            ASSERT_TRUE(phase.completion().wait());
        }
        auto phase = manager.start_phase<vsl::ComputePhase>();
        ASSERT_EQ(phase.submit(), vsl::ComputePhase::SubmitResult::SUCCESS);
        ASSERT_TRUE(phase.completion().wait());
        EXPECT_TRUE(owner.expired());
    }

    TEST_F(ResourceUseVulkanIntegrationTest, ReleaseDuringObservationMayRegisterAnotherRecordingInAnObservedState) {
        // callbackの参照先は、保持を所有するmanagerより長く生存させる。
        vsl::ResourceUseState first, second;
        vsl::Completion reentered;
        int fired = 0;
        auto recorder = make_manager().independent(1);
        auto manager = make_manager().independent(1);
        const auto native = device.data_->device;
        for (const auto observation : {Observation::BUSY, Observation::WAIT_ALL, Observation::OTHER_BUSY, Observation::OTHER_WAIT_ALL}) {
            SCOPED_TRACE(static_cast<int>(observation));
            fired = 0;
            auto recording = recorder.start_phase<vsl::ComputePhase>();
            reentered = recording.completion();
            const bool other = observation == Observation::OTHER_BUSY || observation == Observation::OTHER_WAIT_ALL;
            const auto submitted = submit_with_release(manager, other ? second : first, [&] {
                ++fired;
                // 記録中の間だけ、走査中の状態へ別の記録の使用を登録する。
                if (reentered.data_ && reentered.data_->status == vsl::Completion::Status::PENDING)
                    first.mark_used(reentered);
            });
            // VSLを通さずにGPUの完了を待ち、最初の観測で保持が解放されるようにする。
            native.waitIdle();
            EXPECT_EQ(fired, 0);
            EXPECT_EQ(submitted.data_->status, vsl::Completion::Status::SUBMITTED);
            switch (observation) {
                case Observation::BUSY:
                    EXPECT_TRUE(first.busy());
                    break;
                case Observation::WAIT_ALL:
                    // 再登録された記録中の使用は待たずに拒否する。
                    EXPECT_FALSE(vsl::ResourceUseState::WaitAll({&first}));
                    break;
                case Observation::OTHER_BUSY:
                    EXPECT_FALSE(second.busy());
                    break;
                case Observation::OTHER_WAIT_ALL:
                    // firstは走査済みで、secondの観測からfirstへ再登録される。
                    EXPECT_FALSE(vsl::ResourceUseState::WaitAll({&first, nullptr, &second}));
                    break;
            }
            EXPECT_EQ(fired, 1);
            EXPECT_EQ(submitted.data_->status, vsl::Completion::Status::COMPLETE);
            EXPECT_TRUE(first.busy());
            EXPECT_FALSE(second.busy());
            EXPECT_FALSE(first.wait(0));
            EXPECT_THROW(first.require_idle(), std::logic_error);
            recording.cancel();
            EXPECT_FALSE(first.busy());
            EXPECT_TRUE(vsl::ResourceUseState::WaitAll({&first, &second}, 0));
            EXPECT_NO_THROW(first.require_idle());
            EXPECT_EQ(fired, 1);
        }
    }

    TEST_F(ResourceUseVulkanIntegrationTest, WaitAllDoesNotObserveASubmissionRegisteredDuringItsWait) {
        // callbackの参照先は、保持を所有するmanagerより長く生存させる。
        vsl::ResourceUseState state;
        vsl::Completion resubmitted;
        int fired = 0;
        bool failed = false;
        const auto native = device.data_->device;
        auto recorder = make_manager().independent(1);
        auto manager = make_manager().independent(1);
        const auto submitted = submit_with_release(manager, state, [&] {
            ++fired;
            // deleterの外へ例外を出さず、失敗は後で検査する。
            try {
                auto phase = recorder.start_phase<vsl::ComputePhase>();
                resubmitted = phase.completion();
                state.mark_used(resubmitted);
                failed = phase.submit() != vsl::ComputePhase::SubmitResult::SUCCESS;
                // GPUで完了していても、VSLが観測するまでは送信済みのまま残る。
                native.waitIdle();
            } catch (...) {
                failed = true;
            }
        });
        native.waitIdle();
        EXPECT_EQ(fired, 0);
        EXPECT_EQ(submitted.data_->status, vsl::Completion::Status::SUBMITTED);

        // 入口の送信だけを待ち、待機中に登録・送信された使用は観測しない。
        EXPECT_FALSE(vsl::ResourceUseState::WaitAll({&state}));
        EXPECT_EQ(fired, 1);
        EXPECT_FALSE(failed);
        EXPECT_EQ(submitted.data_->status, vsl::Completion::Status::COMPLETE);
        ASSERT_TRUE(resubmitted.data_);
        EXPECT_EQ(resubmitted.data_->status, vsl::Completion::Status::SUBMITTED);

        EXPECT_TRUE(vsl::ResourceUseState::WaitAll({&state}));
        EXPECT_EQ(resubmitted.data_->status, vsl::Completion::Status::COMPLETE);
        EXPECT_FALSE(state.busy());
        EXPECT_EQ(fired, 1);
    }

    TEST_F(ResourceUseVulkanIntegrationTest, ExternalViewFactoriesValidateUsageAlignmentAndCapacity) {
        vsl::Buffer<vsl::MemoryType::VERTEX_BUFFER, vsl::MemoryProperty::HOST_VISIBLE> vertex(device, 32);
        vsl::Buffer<vsl::MemoryType::UNIFORM_BUFFER, vsl::MemoryProperty::HOST_VISIBLE> uniform(device, 32);
        using VertexView = t::TypedVertexBufferView<float>;
        using UniformView = t::TypedResourceBufferView<float, vsl::graphic_resource::Type::UNIFORM_BUFFER>;
        EXPECT_THROW(VertexView::FromBuffer(uniform, 1), std::invalid_argument);
        EXPECT_THROW(UniformView::FromBuffer(vertex, 1), std::invalid_argument);
        EXPECT_THROW(VertexView::FromBuffer(vertex, 0), std::out_of_range);
        EXPECT_THROW(VertexView::FromBuffer(vertex, SIZE_MAX), std::out_of_range);
        EXPECT_THROW(VertexView::FromBuffer(vertex, 1, 1), std::invalid_argument);
        EXPECT_THROW(UniformView::FromBuffer(uniform, 1, SIZE_MAX), std::out_of_range);
        const auto view = UniformView::FromBuffer(uniform, 4, 8).view(1, 2);
        EXPECT_EQ(view.byte_offset(), 12u);
        EXPECT_EQ(view.size(), 2u);
        EXPECT_EQ(view.descriptor().use.state, uniform.backend().use_state());
        EXPECT_EQ(VertexView::FromBuffer(vertex, 1).resource_use().state, vertex.backend().use_state());
    }

    TEST_F(ResourceUseVulkanIntegrationTest, RetainedFrameMayOwnItsResourceUseStateWithoutACycle) {
        struct Frame {
            vsl::ResourceUseState use;
            vsl::CompletionObservation update;
        };
        std::weak_ptr<Frame> owner;
        {
            auto manager = make_manager().independent(1);
            auto phase = manager.start_phase<vsl::ComputePhase>();
            auto frame = std::make_shared<Frame>();
            owner = frame;
            frame->use.mark_used(phase.completion());
            frame->update = vsl::CompletionObservation(phase.completion());
            phase.completion().retain(frame);
            ASSERT_EQ(phase.submit(), vsl::ComputePhase::SubmitResult::SUCCESS);
            ASSERT_TRUE(phase.completion().wait());
        }
        EXPECT_TRUE(owner.expired());
    }

    TEST_F(ResourceUseVulkanIntegrationTest, ObservationsPreserveCompletedAndCancelledResultsAfterOwnersAreDestroyed) {
        vsl::CompletionObservation complete, cancelled;
        {
            auto manager = make_manager().independent(1);
            auto phase = manager.start_phase<vsl::ComputePhase>();
            complete = vsl::CompletionObservation(phase.completion());
            EXPECT_EQ(complete.status(), vsl::Completion::Status::PENDING);
            ASSERT_EQ(phase.submit(), vsl::ComputePhase::SubmitResult::SUCCESS);
        }
        EXPECT_EQ(complete.status(), vsl::Completion::Status::COMPLETE);
        {
            auto manager = make_manager().independent(1);
            auto phase = manager.start_phase<vsl::ComputePhase>();
            cancelled = vsl::CompletionObservation(phase.completion());
            phase.cancel();
        }
        EXPECT_EQ(cancelled.status(), vsl::Completion::Status::CANCELLED);
    }

    TEST_F(ResourceUseVulkanIntegrationTest, ObservationsFollowTheResultAfterOnlyTheWorkIsReleased) {
        vsl::CompletionObservation complete, cancelled;
        vsl::ResourceUseState state;
        vsl::Completion complete_result, cancelled_result;
        {
            auto manager = make_manager().independent(1);
            {
                auto phase = manager.start_phase<vsl::ComputePhase>();
                cancelled_result = phase.completion();
                cancelled = vsl::CompletionObservation(cancelled_result);
                state.mark_used(cancelled_result);
                phase.cancel();
            }
            auto phase = manager.start_phase<vsl::ComputePhase>();
            complete_result = phase.completion();
            complete = vsl::CompletionObservation(complete_result);
            state.mark_used(complete_result);
            ASSERT_EQ(phase.submit(), vsl::ComputePhase::SubmitResult::SUCCESS);
        }
        // Phaseとcommand ringが外れてWorkが破棄されても、残った結果から終了状態を観測できる。
        EXPECT_TRUE(complete_result.data_->work.expired());
        EXPECT_TRUE(cancelled_result.data_->work.expired());
        EXPECT_EQ(complete.status(), vsl::Completion::Status::COMPLETE);
        EXPECT_EQ(cancelled.status(), vsl::Completion::Status::CANCELLED);
        EXPECT_FALSE(state.busy());
        complete_result = {};
        cancelled_result = {};
        EXPECT_EQ(complete.status(), vsl::Completion::Status::COMPLETE);
        EXPECT_EQ(cancelled.status(), vsl::Completion::Status::CANCELLED);
    }

    TEST_F(ResourceUseVulkanIntegrationTest, DescriptorUpdatesAfterBindingUseTheLatestResourcesAndFreezeDuringRecording) {
        auto manager = make_manager().independent(1);
        vsl::GraphicResourceManager descriptors(device);
        t::TypedDescriptorSet<Set> set(device, descriptors);
        using Native = vsl::Buffer<vsl::MemoryType::UNIFORM_BUFFER, vsl::MemoryProperty::HOST_VISIBLE>;
        const std::uint32_t a = 100, b = 200, zero = 0;
        Native first(device, &a), second(device, &b);
        auto old_use = std::make_shared<vsl::ResourceUseState>();
        auto new_use = std::make_shared<vsl::ResourceUseState>();
        using View = t::TypedResourceBufferView<std::uint32_t, vsl::graphic_resource::Type::UNIFORM_BUFFER>;
        auto old_view = View::FromBuffer(first, 1, 0, {old_use, first.backend().owner()});
        auto new_view = View::FromBuffer(second, 1, 0, {new_use, second.backend().owner()});
        t::TypedStorageBuffer<std::uint32_t> output(device, zero);
        set.write<0>(old_view);
        set.write<1>(output);
        vsl::Shader<vsl::ShaderType::COMPUTE> shader(device, vsl_test::shader_path("typed_frame.comp.spv"));
        t::TypedComputePipeline<Schema> pipeline(device, vsl::pipeline_layout::ShaderGroup("tracked", {shader}));
        const auto command = pipeline.bind_resources(set).dispatch(1);
        set.write<0>(new_view);
        auto phase = manager.start_phase<vsl::ComputePhase>();
        phase << command;
        EXPECT_FALSE(old_use->busy());
        EXPECT_TRUE(new_use->busy());
        EXPECT_FALSE(first.backend().use_state()->busy());
        EXPECT_TRUE(second.backend().use_state()->busy());
        EXPECT_THROW(set.write<0>(old_view), std::logic_error);
        EXPECT_THROW(output.copy(std::span(&zero, 1)), std::logic_error);
        auto alias = set;
        EXPECT_THROW(alias.write<0>(old_view), std::logic_error);
        auto buffer = manager.get_buffer();
        vk::MemoryBarrier barrier{.srcAccessMask = vk::AccessFlagBits::eShaderWrite, .dstAccessMask = vk::AccessFlagBits::eHostRead};
        buffer.data_->command_buffers[0].pipelineBarrier(vk::PipelineStageFlagBits::eComputeShader, vk::PipelineStageFlagBits::eHost, {}, barrier, {}, {});
        ASSERT_EQ(phase.submit(), vsl::ComputePhase::SubmitResult::SUCCESS);
        ASSERT_TRUE(phase.completion().wait());
        auto mapped = output.backend().data();
        EXPECT_EQ(*static_cast<const std::uint32_t*>(mapped.data), b);
        EXPECT_NO_THROW(set.write<0>(old_view));
        EXPECT_FALSE(new_use->busy());
    }

    TEST_F(TrackedDrawVulkanIntegrationTest, BatchTracksEveryVertexOwnerEvenWhenItsBindIsSkipped) {
        vsl::Buffer<vsl::MemoryType::VERTEX_BUFFER, vsl::MemoryProperty::HOST_VISIBLE> native(device, VERTICES);
        auto first = std::make_shared<vsl::ResourceUseState>();
        auto second = std::make_shared<vsl::ResourceUseState>();
        using View = t::TypedVertexBufferView<Vertex>;
        const auto first_view = View::FromBuffer(native, 3, 0, {first, native.backend().owner()});
        const auto second_view = View::FromBuffer(native, 3, 0, {second, native.backend().owner()});
        namespace pl = vsl::pipeline_layout;
        vsl::Shader<vsl::ShaderType::VERTEX> source(device, vsl_test::shader_path("vertices.vert.spv"));
        t::TypedGraphicsPipeline<Input> pipeline(device, *pass, pl::ShaderGroup("tracked vertices", {source, *fragment}),
                                                 pl::ColorBlend{}, pl::InputAssembly{}, pl::Rasterization{pl::CullingMode::NONE}, pl::Multisample{}, pl::DynamicState{}, vsl::Viewport(description), vsl::Scissor(description));
        auto batch = t::TypedBatch(pipeline.bind_vertices(first_view).draw(3), pipeline.bind_vertices(second_view).draw(3));
        EXPECT_EQ(batch.statistics().vertex_binds, 1u);
        ExpectTriangleColor(render([&](auto& stream) {
            stream << batch;
            EXPECT_TRUE(first->busy());
            EXPECT_TRUE(second->busy());
            EXPECT_TRUE(native.backend().use_state()->busy());
        }));
        EXPECT_FALSE(first->busy());
        EXPECT_FALSE(second->busy());
    }

    TEST_F(TrackedDrawVulkanIntegrationTest, IndexedDrawBlocksOwnedVertexAndIndexUpdatesUntilCancellation) {
        t::TypedVertexBuffer<Vertex> vertices(device, VERTICES);
        const std::array<std::uint16_t, 3> values{0, 1, 2};
        t::TypedIndexBuffer<std::uint16_t> indices(device, values);
        namespace pl = vsl::pipeline_layout;
        vsl::Shader<vsl::ShaderType::VERTEX> source(device, vsl_test::shader_path("vertices.vert.spv"));
        t::TypedGraphicsPipeline<Input> pipeline(device, *pass, pl::ShaderGroup("tracked indices", {source, *fragment}),
                                                 pl::ColorBlend{}, pl::InputAssembly{}, pl::Rasterization{pl::CullingMode::NONE}, pl::Multisample{}, pl::DynamicState{}, vsl::Viewport(description), vsl::Scissor(description));
        auto manager = make_manager();
        auto phase = manager.start_phase<vsl::ComputePhase>();
        phase << vsl::command::RenderPassBegin(*pass, *framebuffer) << vsl::Viewport(description) << vsl::Scissor(description)
              << pipeline.bind_vertices(vertices).draw_indexed(indices, 3) << vsl::command::RenderPassEnd{};
        EXPECT_THROW(vertices.copy(VERTICES), std::logic_error);
        EXPECT_THROW(indices.copy(values), std::logic_error);
        phase.cancel();
        EXPECT_NO_THROW(vertices.copy(VERTICES));
        EXPECT_NO_THROW(indices.copy(values));
    }
} // namespace
