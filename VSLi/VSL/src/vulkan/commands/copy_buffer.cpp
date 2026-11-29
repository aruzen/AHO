#include <VSL/vulkan/commands/copy_buffer.hpp>
#include <VSL/vulkan/_pimpls.hpp>
#include <VSL/operation/buffer_ops.hpp>
#include <stdexcept>

namespace VSL_NAMESPACE::command {
    CopyBuffer::CopyBuffer(BufferAccessor* source, BufferAccessor* destination, std::size_t bytes,
                           std::size_t source_offset, std::size_t destination_offset, bool host_read)
        : _source(source ? source->backend() : impl::BufferRef{}),
          _destination(destination ? destination->backend() : impl::BufferRef{}),
          _bytes(bytes), _source_offset(source_offset), _destination_offset(destination_offset), _host_read(host_read) {
    }

    void CopyBuffer::validate() const {
        if (!_source || !_destination || !_source->buffer || !_destination->buffer ||
            _source.owner()->device != _destination.owner()->device)
            throw std::invalid_argument("Buffer copy requires buffers on the same device");
        operation::validate_buffer_copy(*_source, *_destination, _bytes, _source_offset, _destination_offset, _host_read);
    }

    void CopyBuffer::invoke(CommandPool, CommandBuffer buffer, CommandManager manager) {
        validate();
        const auto& device = _source.owner()->device;
        if (!buffer.data_ || !buffer.data_->command_pool || !manager.data_ ||
            buffer.data_->command_pool->device != device || manager.get_device().data_ != device)
            throw std::invalid_argument("Buffer copy command device mismatch");
        if (auto submission = buffer.data_->recording_submission)
            submission->resources.reserve(submission->resources.size() + 2);

        buffer.retain(_source.owner());
        buffer.retain(_destination.owner());

        auto command = buffer.data_->command_buffers.at(buffer.get_current_buffer_idx());
        operation::record_buffer_copy(command, *_source, *_destination, _bytes, _source_offset, _destination_offset, _host_read);
    }
} // namespace VSL_NAMESPACE::command
