#include <VSL/storage/buffer_impl.hpp>

#include <VSL/vulkan/commands/bind_vertex_buffers.hpp>

#include <ranges>
#include <stdexcept>

VSL_NAMESPACE::command::BindVertexBufferAt::BindVertexBufferAt(std::uint32_t binding, const BufferAccessor& source, size_t offset, ResourceUse use)
    : BindVertexBufferAt(binding, source.backend(), offset, std::move(use)) {}

VSL_NAMESPACE::command::BindVertexBufferAt::BindVertexBufferAt(std::uint32_t binding, impl::BufferRef source, size_t offset, ResourceUse use)
    : _binding(binding), _offset(offset), _source(std::move(source)), _use(std::move(use)) {
    if (_binding == UINT32_MAX || !_source || offset >= _source->requirement_size || !VSL_NAMESPACE::contain(_source->usage, MemoryType::VERTEX_BUFFER))
        throw std::invalid_argument("BindVertexBufferAt requires a vertex buffer");
}

void VSL_NAMESPACE::command::BindVertexBufferAt::invoke(CommandPool pool, CommandBuffer buffer, CommandManager manager) {
    if (_source.owner()->device != manager.data_->device)
        throw std::invalid_argument("Vertex buffer and command manager use different devices");
    track(buffer);
    buffer.retain(_source.owner());
    buffer.data_->command_buffers[buffer.get_current_buffer_idx()].bindVertexBuffers(_binding, {_source->buffer}, {_offset});
}

void VSL_NAMESPACE::command::BindVertexBuffer::invoke(CommandPool pool, CommandBuffer buffer, CommandManager manager) {
    if (buffers.empty())
        return;
    for (auto* source : buffers)
        buffer.retain(source->backend().owner());
    buffer.data_->command_buffers[buffer.get_current_buffer_idx()]
        .bindVertexBuffers(0,
                           this->buffers | std::views::transform([](auto& b) { return b->backend()->buffer; }) | std::ranges::to<std::vector<vk::Buffer>>(),
                           std::vector<vk::DeviceSize>(this->buffers.size(), 0));
}
