#include "support/vulkan_fixture.hpp"
#include <VSL/utils/typed_vertex_buffer.hpp>
#include <VSL/vulkan/commands/copy_buffer.hpp>
#include <VSL/vulkan/resource_use.hpp>

#include <array>

namespace {
    class BufferUseStateVulkanIntegrationTest : public vsl_test::VulkanIntegrationTest {
        bool validate_vulkan() const override;
    };

    struct Vertex {
        float x;
    };

    using Native = vsl::Buffer<vsl::MemoryType::TRANSFER_SOURCE | vsl::MemoryType::TRANSFER_DESTINATION, vsl::MemoryProperty::HOST_VISIBLE>;

    bool BufferUseStateVulkanIntegrationTest::validate_vulkan() const {
        return true;
    }

    TEST_F(BufferUseStateVulkanIntegrationTest, AccessorsAndTypedWrappersShareThePhysicalState) {
        Native buffer(device, 4);
        const vsl::BufferAccessor copy = buffer;
        EXPECT_EQ(buffer.backend().use_state(), copy.backend().use_state());
        EXPECT_FALSE(vsl::impl::BufferRef{}.use_state());

        const std::array<Vertex, 2> vertices{{{1.0f}, {2.0f}}};
        vsl::typed::TypedVertexBuffer<Vertex> typed(device, vertices);
        const auto use = typed.resource_use();
        const auto& owner = typed.backend().backend().owner();
        EXPECT_EQ(use.state, typed.backend().backend().use_state());
        // 状態は所有単位のcontrol blockを共有し、別確保を行わない。
        EXPECT_EQ(use.state.use_count(), owner.use_count());
    }

    TEST_F(BufferUseStateVulkanIntegrationTest, CopyBufferBlocksTypedUpdatesUntilTheCopyCompletes) {
        auto manager = make_manager();
        const std::array<Vertex, 1> initial{{{0.0f}}};
        vsl::typed::TypedVertexBuffer<Vertex> typed(device, initial);
        Native source(device, sizeof(Vertex));
        const std::array<Vertex, 1> uploaded{{{7.0f}}};
        source.data().write(std::as_bytes(std::span(uploaded)));
        vsl::Completion result;
        {
            auto phase = manager.start_phase<vsl::ComputePhase>();
            phase << vsl::command::CopyBuffer(&source, &typed.backend(), sizeof(Vertex), 0, 0, true);
            EXPECT_TRUE(source.backend().use_state()->busy());
            EXPECT_TRUE(typed.backend().backend().use_state()->busy());
            // 通常VSLの記録で使用中になった物理Bufferは、Typedの更新を拒否する。
            EXPECT_THROW(typed.copy(initial), std::logic_error);
            result = phase.completion();
            ASSERT_EQ(phase.submit(), vsl::ComputePhase::SubmitResult::SUCCESS);
        }
        ASSERT_TRUE(result.wait());
        EXPECT_FALSE(typed.backend().backend().use_state()->busy());
        typed.copy(initial);
    }

    TEST_F(BufferUseStateVulkanIntegrationTest, CancelledRecordingLeavesTheStateIdle) {
        auto manager = make_manager();
        Native source(device, 4), destination(device, 4);
        auto phase = manager.start_phase<vsl::ComputePhase>();
        phase << vsl::command::CopyBuffer(&source, &destination, 4);
        ASSERT_TRUE(destination.backend().use_state()->busy());
        phase.cancel();
        EXPECT_FALSE(source.backend().use_state()->busy());
        EXPECT_FALSE(destination.backend().use_state()->busy());
    }

    TEST_F(BufferUseStateVulkanIntegrationTest, RecordedResourceUseRetainsTheOwnerOnlyUntilCompletion) {
        auto manager = make_manager();
        std::weak_ptr<vsl::impl::ResourceHeader> owner;
        vsl::Completion result;
        {
            auto phase = manager.start_phase<vsl::ComputePhase>();
            {
                Native buffer(device, 4);
                owner = buffer.backend().owner();
                const vsl::ResourceUse use{buffer.backend().use_state(), buffer.backend().owner()};
                use.record(manager.get_buffer());
            }
            // Bufferとその値を手放しても、記録中のWorkが所有単位を保持する。
            EXPECT_FALSE(owner.expired());
            result = phase.completion();
            ASSERT_EQ(phase.submit(), vsl::ComputePhase::SubmitResult::SUCCESS);
        }
        ASSERT_TRUE(result.wait());
        // 結果を保持していても、GPUの使用を終えた所有単位は回収する。
        EXPECT_TRUE(owner.expired());
        EXPECT_EQ(result.status(), vsl::Completion::Status::COMPLETE);
    }
} // namespace
