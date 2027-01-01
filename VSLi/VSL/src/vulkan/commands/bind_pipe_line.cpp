#include <VSL/vulkan/commands/bind_pipe_line.hpp>
#include <VSL/vulkan/_pimpls.hpp>
#include "../submission.hpp"
#include <VSL/operation/pipeline_ops.hpp>

VSL_NAMESPACE::command::BindPipeline::BindPipeline(PipelineAccessor pipeline) : pipeline(pipeline) {}

VSL_NAMESPACE::PipelineAccessor VSL_NAMESPACE::command::BindPipeline::get_pipeline() {
    return pipeline;
}

void VSL_NAMESPACE::command::BindPipeline::invoke(CommandPool pool, CommandBuffer buffer, CommandManager manager) {
    impl::retain_until_completion(buffer, pipeline.data_.owner());
    operation::bind_pipeline(*pipeline.data_, buffer.data_->command_buffers[buffer.get_current_buffer_idx()]);
}
