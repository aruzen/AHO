#include <VSL/vulkan/commands/copy_buffer.hpp>
#include <VSL/vulkan/_pimpls.hpp>
#include <VSL/operation/buffer_ops.hpp>
#include "../submission.hpp"
#include <stdexcept>

namespace VSL_NAMESPACE::command {
    CopyBuffer::CopyBuffer(BufferAccessor* source, BufferAccessor* destination, std::size_t bytes,
                           std::size_t source_offset, std::size_t destination_offset, bool host_read)
        : _source(source ? source->data_ : nullptr),
          _destination(destination ? destination->data_ : nullptr),
          _bytes(bytes), _source_offset(source_offset), _destination_offset(destination_offset), _host_read(host_read) {
    }

    void CopyBuffer::validate() const {
        if (!_source || !_destination || !_source->buffer || !_destination->buffer ||
            _source->device != _destination->device)
            throw std::invalid_argument("Buffer copy requires buffers on the same device");
        operation::validate_buffer_copy(*_source, *_destination, _bytes, _source_offset, _destination_offset, _host_read);
    }

    void CopyBuffer::invoke(CommandPool, CommandBuffer buffer, CommandManager manager) {
        validate();
        if (!buffer.data_ || !buffer.data_->command_pool || !manager.data_ ||
            buffer.data_->command_pool->device != _source->device || manager.get_device().data_ != _source->device)
            throw std::invalid_argument("Buffer copy command device mismatch");
        // 両Bufferの予約と記録中の検証をnative記録より前に行い、GPUの使用が終わった時点で回収する。
        impl::CompletionRetention retention(buffer, 2);
        retention.add(_source);
        retention.add(_destination);

        auto command = buffer.data_->command_buffers.at(buffer.get_current_buffer_idx());
        operation::record_buffer_copy(command, *_source, *_destination, _bytes, _source_offset, _destination_offset, _host_read);
        retention.commit();
    }
} // namespace VSL_NAMESPACE::command
