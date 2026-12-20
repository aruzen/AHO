#include <VSL/vulkan/commands/copy_buffer.hpp>
#include <VSL/vulkan/_pimpls.hpp>
#include <VSL/operation/buffer_ops.hpp>
#include "../submission.hpp"
#include <stdexcept>

namespace VSL_NAMESPACE::command {
    CopyBuffer::CopyBuffer(const BufferAccessor* source, const BufferAccessor* destination, std::size_t bytes,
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
            buffer.data_->command_pool.owner()->device != device || manager.get_device().data_ != device)
            throw std::invalid_argument("Buffer copy command device mismatch");
        // 両Bufferの所有単位を予約し、記録中の検証をnative記録より前に行う。GPUの使用が終わった時点で回収する。
        // 同じarenaのBuffer同士はcontrol blockが同じなので、保持は1つになる。
        impl::CompletionRetention retention(buffer, 2);
        retention.add(_source.owner());
        retention.add(_destination.owner());
        // 両Bufferの物理世代へ、この記録の使用を登録する。完了か取消で状態から外れる。
        if (const auto completion = buffer.completion(); completion && completion.status() == Completion::Status::PENDING) {
            _source->use.mark_used(completion);
            _destination->use.mark_used(completion);
        }

        auto command = buffer.data_->command_buffers.at(buffer.get_current_buffer_idx());
        operation::record_buffer_copy(command, *_source, *_destination, _bytes, _source_offset, _destination_offset, _host_read);
        retention.commit();
    }
} // namespace VSL_NAMESPACE::command
