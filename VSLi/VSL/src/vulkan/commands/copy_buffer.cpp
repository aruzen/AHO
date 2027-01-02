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
        if (!_source || !_destination || !_source.owner() || !_destination.owner() || !_source->buffer || !_destination->buffer ||
            _source.owner()->device != _destination.owner()->device)
            throw std::invalid_argument("Buffer copy requires buffers on the same device");
        operation::validate_buffer_copy(*_source, *_destination, _bytes, _source_offset, _destination_offset, _host_read);
    }

    void CopyBuffer::invoke(CommandPool, CommandBuffer buffer, CommandManager manager) {
        record(buffer, manager, {}, {});
    }

    void CopyBuffer::record(CommandBuffer& buffer, const CommandManager& manager, const ResourceUse& source_use, const ResourceUse& destination_use) const {
        validate();
        const auto& device = _source.owner()->device;
        if (!buffer.data_ || !buffer.data_->command_pool || !buffer.data_->command_pool.owner() || !manager.data_ ||
            buffer.data_->command_pool.owner()->device != device || manager.get_device().data_ != device)
            throw std::invalid_argument("Buffer copy command device mismatch");
        auto command = buffer.data_->command_buffers.at(buffer.get_current_buffer_idx());
        // 全範囲と Device を検査してから、物理世代と上位の論理状態を一緒に登録する。
        const impl::BufferUse from{{&_source, 1}, source_use};
        const impl::BufferUse to{{&_destination, 1}, destination_use};
        impl::record_buffer_uses(buffer, {from, to});
        operation::record_buffer_copy(command, *_source, *_destination, _bytes, _source_offset, _destination_offset, _host_read);
    }
} // namespace VSL_NAMESPACE::command
