#include <VSL/storage/buffer_impl.hpp>

#include <VSL/vulkan/commands/bind_vertex_buffers.hpp>
#include "../submission.hpp"

#include <stdexcept>

VSL_NAMESPACE::command::BindVertexBufferAt::BindVertexBufferAt(std::uint32_t binding, const BufferAccessor& source, size_t offset, ResourceUse use)
    : BindVertexBufferAt(binding, source.backend(), offset, std::move(use)) {}

VSL_NAMESPACE::command::BindVertexBufferAt::BindVertexBufferAt(std::uint32_t binding, impl::BufferRef source, size_t offset, ResourceUse use)
    : _binding(binding), _offset(offset), _source(std::move(source)), _use(std::move(use)) {
    if (_binding == UINT32_MAX || !_source || !_source.owner() || offset >= _source->requirement_size || !VSL_NAMESPACE::contain(_source->usage, MemoryType::VERTEX_BUFFER))
        throw std::invalid_argument("BindVertexBufferAt requires a vertex buffer");
}

void VSL_NAMESPACE::command::BindVertexBufferAt::track(const CommandBuffer& buffer) const {
    impl::record_buffer_use(buffer, {&_source, 1}, _use);
}

void VSL_NAMESPACE::command::BindVertexBufferAt::invoke(CommandPool pool, CommandBuffer buffer, CommandManager manager) {
    if (!_source || !manager.data_ || _source.owner()->device != manager.data_->device)
        throw std::invalid_argument("Vertex buffer and command manager use different devices");
    track(buffer);
    buffer.data_->command_buffers[buffer.get_current_buffer_idx()].bindVertexBuffers(_binding, {_source->buffer}, {_offset});
}

void VSL_NAMESPACE::command::BindVertexBuffer::invoke(CommandPool pool, CommandBuffer buffer, CommandManager manager) {
    if (buffers.empty())
        return;
    std::vector<vk::Buffer> handles;
    handles.reserve(buffers.size());
    for (const auto& source : buffers) {
        if (!source || !source.owner() || !manager.data_ || source.owner()->device != manager.data_->device ||
            !VSL_NAMESPACE::contain(source->usage, MemoryType::VERTEX_BUFFER))
            throw std::invalid_argument("Vertex binding requires vertex buffers on the command device");
        handles.push_back(source->buffer);
    }
    const std::vector<vk::DeviceSize> offsets(buffers.size(), 0);
    impl::record_buffer_use(buffer, buffers);
    buffer.data_->command_buffers[buffer.get_current_buffer_idx()].bindVertexBuffers(0, handles, offsets);
}
