#include "support/render_fixture.hpp"
#include <type_traits>
namespace {
    using BindIndexBufferVulkanIntegrationTest = vsl_test::VulkanIntegrationTest;
    TEST_F(BindIndexBufferVulkanIntegrationTest, CopiesRetainTheGenerationCapturedAtConstruction) {
        std::array<std::uint32_t, 3> indices{0, 1, 2};
        vsl::StagingBuffer<vsl::MemoryType::INDEX_BUFFER> buffer(device, indices);
        vsl::command::BindIndexBuffer command(buffer, 4);
        EXPECT_EQ(command.offset(), 4u);
        EXPECT_EQ(command.source(), buffer.backend());
        const auto copy = command;
        buffer = vsl::StagingBuffer<vsl::MemoryType::INDEX_BUFFER>(device, indices);
        EXPECT_NE(copy.source(), buffer.backend());
        EXPECT_EQ(copy.source(), command.source());
        EXPECT_EQ(copy.offset(), 4u);
    }
    TEST(BindIndexBufferTest, CapturesConstAndTemporaryIndexBuffers) {
        using Buffer = vsl::StagingBuffer<vsl::MemoryType::INDEX_BUFFER>;
        using Command = vsl::command::BindIndexBuffer;
        static_assert(std::is_constructible_v<Command, Buffer&>);
        static_assert(std::is_constructible_v<Command, Buffer&, std::uint32_t>);
        static_assert(std::is_constructible_v<Command, Buffer&&>);
        static_assert(std::is_constructible_v<Command, const Buffer&>);
        static_assert(!std::is_constructible_v<Command, vsl::StagingBuffer<>&>);
        SUCCEED();
    }
    using BindIndexRenderVulkanIntegrationTest = vsl_test::RenderVulkanIntegrationTest;
    TEST_F(BindIndexRenderVulkanIntegrationTest, DrawsUsingTheCallerBufferAndDefaultOffset) {
        std::array<std::uint32_t, 3> indices{0, 1, 2};
        vsl::StagingBuffer<vsl::MemoryType::INDEX_BUFFER> buffer(device, indices);
        vsl::command::BindIndexBuffer command(buffer);
        EXPECT_EQ(command.offset(), 0u);
        ExpectTriangleColor(render([&](auto& stream) {
            stream << command << vsl::command::DrawIndexed{3};
        }));
    }
    TEST_F(BindIndexRenderVulkanIntegrationTest, ExplicitByteOffsetSkipsTheLeadingIndex) {
        // Without the offset, indices 0,0,1 form a degenerate triangle.
        std::array<std::uint32_t, 4> indices{0, 0, 1, 2};
        vsl::StagingBuffer<vsl::MemoryType::INDEX_BUFFER> buffer(device, indices);
        vsl::command::BindIndexBuffer command(buffer, sizeof(std::uint32_t));
        const auto copied_command = command;
        ExpectTriangleColor(render([&](auto& stream) {
            stream << copied_command << vsl::command::DrawIndexed{3};
        }));
    }
} // namespace
