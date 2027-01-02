#include <VSL/vulkan/pipeline.hpp>
#include <VSL/vulkan/render_pass.hpp>

#include <VSL/vulkan/_pimpls.hpp>
#include "submission.hpp"
#include <VSL/lifetime/direct.hpp>
#include <VSL/operation/pipeline_ops.hpp>

namespace {
    // 親Deviceを持つheaderと実体1つを1回の確保で作る。native pipelineは呼び出し側が作る。
    VSL_NAMESPACE::impl::PipelineRef make_pipeline(std::shared_ptr<VSL_NAMESPACE::impl::LogicalDeviceImpl> device);

    VSL_NAMESPACE::impl::PipelineRef make_pipeline(std::shared_ptr<VSL_NAMESPACE::impl::LogicalDeviceImpl> device) {
        auto placed = VSL_NAMESPACE::lifetime::make_direct<VSL_NAMESPACE::impl::PipelineImpl, VSL_NAMESPACE::operation::PipelineRecipe>(
            VSL_NAMESPACE::impl::ResourceHeader{std::move(device)});
        return VSL_NAMESPACE::impl::PipelineRef(*placed.value, std::move(placed.owner));
    }
} // namespace

VSL_NAMESPACE::GraphicsPipeline::GraphicsPipeline(VSL_NAMESPACE::PipelineLayoutAccessor layout, VSL_NAMESPACE::RenderPassAccessor pass, std::uint32_t subpass) {
    if (!layout.data_ || !layout.data_->info || !pass.data_ || layout.data_.owner()->device != pass.data_.owner()->device)
        throw std::invalid_argument("Pipeline requires initialized layout and pass on the same device");
    operation::validate_graphics_pipeline(*layout.data_, *pass.data_, subpass);
    data_ = make_pipeline(layout.data_.owner()->device);
    data_->layout = layout.data_;
    operation::create_graphics_pipeline(*data_, data_.owner()->device->device, *layout.data_, *pass.data_, subpass);
}

void VSL_NAMESPACE::GraphicsPipeline::invoke(VSL_NAMESPACE::CommandPool pool, VSL_NAMESPACE::CommandBuffer buffer, VSL_NAMESPACE::CommandManager manager) {
    impl::retain_until_completion(buffer, data_.owner());
    operation::bind_pipeline(*data_, buffer.data_->command_buffers[buffer.get_current_buffer_idx()]);
}

VSL_NAMESPACE::ComputePipeline::ComputePipeline(VSL_NAMESPACE::PipelineLayoutAccessor layout) {
    if (!layout.data_ || !layout.data_->info)
        throw std::invalid_argument("ComputePipeline requires an initialized layout");
    operation::validate_compute_pipeline(*layout.data_);
    data_ = make_pipeline(layout.data_.owner()->device);
    data_->layout = layout.data_;
    operation::create_compute_pipeline(*data_, data_.owner()->device->device, *layout.data_);
}

void VSL_NAMESPACE::ComputePipeline::invoke(VSL_NAMESPACE::CommandPool pool, VSL_NAMESPACE::CommandBuffer buffer, VSL_NAMESPACE::CommandManager manager) {
    impl::retain_until_completion(buffer, data_.owner());
    operation::bind_pipeline(*data_, buffer.data_->command_buffers[buffer.get_current_buffer_idx()]);
}
