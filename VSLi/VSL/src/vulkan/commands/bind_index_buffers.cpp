#include <VSL/storage/buffer_impl.hpp>

#include <VSL/vulkan/commands/bind_index_buffers.hpp>
#include "../submission.hpp"
#include <stdexcept>

VSL_NAMESPACE::command::BindIndexBufferAt::BindIndexBufferAt(const BufferAccessor& source, IndexType type, size_t offset, ResourceUse use)
    : _source(source.backend()), _offset(offset), _type(type), _use(std::move(use)) {
    const size_t width = type == IndexType::UINT16 ? 2 : 4;
    if (!_source || !_source.owner() || !VSL_NAMESPACE::contain(_source->usage, MemoryType::INDEX_BUFFER) ||
        offset >= _source->requirement_size || offset % width || (type != IndexType::UINT16 && type != IndexType::UINT32))
        throw std::invalid_argument("BindIndexBufferAt requires an aligned index buffer range");
}

void VSL_NAMESPACE::command::BindIndexBufferAt::track(const CommandBuffer& buffer) const {
    impl::record_buffer_use(buffer, {&_source, 1}, _use);
}

void VSL_NAMESPACE::command::BindIndexBufferAt::invoke(CommandPool pool, CommandBuffer buffer, CommandManager manager) {
    if (!_source || !manager.data_ || _source.owner()->device != manager.data_->device)
        throw std::invalid_argument("Index buffer and command manager use different devices");
    track(buffer);
    buffer.data_->command_buffers[buffer.get_current_buffer_idx()].bindIndexBuffer(
        _source->buffer, _offset, _type == IndexType::UINT16 ? vk::IndexType::eUint16 : vk::IndexType::eUint32);
}

void VSL_NAMESPACE::command::BindIndexBuffer::invoke(CommandPool pool, CommandBuffer buffer, CommandManager manager) {
    _binding.invoke(std::move(pool), std::move(buffer), std::move(manager));
}
