//
// Created by morimoto_hibiki on 2025/07/30.
//

#include <VSL/vulkan/_pimpls.hpp>
#include "../submission.hpp"

#include <VSL/vulkan/commands/bind_graphic_resource.hpp>

#include <ranges>
#include <utility>

VSL_NAMESPACE::command::BindGraphicResource::BindGraphicResource(VSL_NAMESPACE::GraphicResource resource,
                                                                 VSL_NAMESPACE::graphic_resource::BindingDestination dst,
                                                                 std::optional<PipelineAccessor> pipeline,
                                                                 std::uint32_t first_binding)
    : resources{resource}, destination(dst), pipeline(std::move(pipeline)), first_binding(first_binding) {}

VSL_NAMESPACE::command::BindGraphicResource::BindGraphicResource(const std::vector<GraphicResource>& resources,
                                                                 VSL_NAMESPACE::graphic_resource::BindingDestination dst,
                                                                 std::optional<PipelineAccessor> pipeline,
                                                                 std::uint32_t first_binding)
    : resources(resources), destination(dst), pipeline(std::move(pipeline)), first_binding(first_binding) {}

void VSL_NAMESPACE::command::BindGraphicResource::invoke(CommandPool pool, CommandBuffer buffer, CommandManager manager) {
    if (resources.empty())
        return;
    if (pipeline) {
        track(buffer);
        impl::retain_until_completion(buffer, pipeline->data_.owner());
        buffer.data_->command_buffers[buffer.get_current_buffer_idx()]
            .bindDescriptorSets((vk::PipelineBindPoint)destination,
                                pipeline.value().data_->layout->pipeline_layout,
                                first_binding,
                                resources | std::views::transform([](auto& r) { return r.data_->descriptor_set; }) | std::ranges::to<std::vector<vk::DescriptorSet>>(),
                                {});
    }
}

void VSL_NAMESPACE::command::BindGraphicResource::set_pipeline(std::optional<PipelineAccessor> pipeline) {
    this->pipeline = pipeline ? pipeline : _fallback_pipeline;
}

void VSL_NAMESPACE::command::BindGraphicResource::track(const CommandBuffer& buffer) const {
    for (const auto& resource : resources) {
        const auto& set = resource.data_;
        if (!set || !set->pool || !set->pool->descriptor_pool || !set->descriptor_set)
            throw std::logic_error("Descriptor resource has been destroyed");
        if (!buffer.data_ || !buffer.data_->command_pool || buffer.data_->command_pool.owner()->device != set->pool->device)
            throw std::invalid_argument("Descriptor set belongs to another device");
    }
    if (buffer.completion())
        for (const auto& resource : resources)
            resource.data_->use.record(buffer);
}
