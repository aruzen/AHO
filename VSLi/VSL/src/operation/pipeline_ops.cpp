#include <VSL/operation/pipeline_ops.hpp>

namespace VSL_NAMESPACE::operation {
    void PipelineLayoutRecipe::Initialize(impl::PipelineLayoutImpl&, impl::LogicalDeviceImpl&) noexcept {}

    void PipelineLayoutRecipe::Finalize(impl::PipelineLayoutImpl& value, impl::LogicalDeviceImpl& device) noexcept {
        if (value.pipeline_layout)
            device.device.destroyPipelineLayout(value.pipeline_layout);
        value.pipeline_layout = nullptr;
    }

    void FrameBufferRecipe::Initialize(impl::FrameBufferImpl&, impl::LogicalDeviceImpl&) noexcept {}

    void FrameBufferRecipe::Finalize(impl::FrameBufferImpl& value, impl::LogicalDeviceImpl& device) noexcept {
        for (auto framebuffer : value.swap_chain_framebuffers)
            device.device.destroyFramebuffer(framebuffer);
        value.swap_chain_framebuffers.clear();
    }

    void PipelineRecipe::Initialize(impl::PipelineImpl&, impl::LogicalDeviceImpl&) noexcept {}

    void PipelineRecipe::Finalize(impl::PipelineImpl& value, impl::LogicalDeviceImpl& device) noexcept {
        if (value.pipeline)
            device.device.destroyPipeline(value.pipeline);
        value.pipeline = nullptr;
    }

    void bind_pipeline(const impl::PipelineImpl& pipeline, vk::CommandBuffer command) {
        command.bindPipeline(pipeline.bind_point, pipeline.pipeline);
    }
} // namespace VSL_NAMESPACE::operation
