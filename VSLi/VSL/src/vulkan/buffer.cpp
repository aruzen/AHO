#include <VSL/vulkan/_pimpls.hpp>

#include <VSL/vulkan/buffer.hpp>
#include <VSL/vulkan/buffer_and_image_accessor.hpp>
#include <VSL/vulkan/phase.hpp>
#include <VSL/vulkan/resource_use.hpp>
#include <VSL/vulkan/commands/copy_image_to_buffer.hpp>
#include <VSL/lifetime/resource_placement.hpp>
#include <VSL/operation/buffer_ops.hpp>
#include "submission.hpp"

#include <optional>
#include <source_location>
#include <stdexcept>
#include <cstring>
#include <utility>

VSL_NAMESPACE::exceptions::MemoryNotHostVisibleException::MemoryNotHostVisibleException(std::string traceinfo) : VSL_NAMESPACE::exceptions::RuntimeException("MemoryNotHostVisibleException",
                                                                                                                                                             "This buffer's memory is not host-visible. Mapping is not allowed.",
                                                                                                                                                             traceinfo) {}

VSL_NAMESPACE::exceptions::MemoryNotHostVisibleException::MemoryNotHostVisibleException(std::source_location sourece) : VSL_NAMESPACE::exceptions::RuntimeException("MemoryNotHostVisibleException",
                                                                                                                                                                    "This buffer's memory is not host-visible. Mapping is not allowed.",
                                                                                                                                                                    sourece) {}

std::uint32_t VSL_NAMESPACE::impl::helper::find_memory_type(VSL_NAMESPACE::impl::LogicalDeviceImpl& device, std::uint32_t type_filter,
                                                            vk::MemoryPropertyFlags properties) {
    if (not device.parent_device->mem_props.has_value())
        device.parent_device->make_mem_props();
    auto& mem_properties = device.parent_device->mem_props.value();
    for (size_t i = 0; i < mem_properties.memoryTypeCount; i++) {
        if ((type_filter & (1 << i)) && (mem_properties.memoryTypes[i].propertyFlags & properties) == properties) {
            return i;
        }
    }
    throw VSL_NAMESPACE::exceptions::RuntimeException("MemoryTypeNotFound", "No compatible memory type satisfies the requested properties");
}

namespace {
    // 同期コピーの両端・親Device・native handle・managerを検査する。
    // 所有単位のない参照は、親Deviceを逆参照する前に拒否する。
    void require_copy_endpoints(const VSL_NAMESPACE::impl::BufferRef& source, const VSL_NAMESPACE::impl::BufferRef& destination,
                                const VSL_NAMESPACE::CommandManager& manager);
    // sourceの全量をdestinationのoffsetへ同期的にコピーする。sizeはholderが許す転送先の上限。
    // 検査はすべてcommandの確保前に行う。呼び出し元とは別の1 slotで記録し、graphics queueの完了を待つ。
    // 両端の所有者と使用状態は専用の送信が保持し、使用の終了を確認できなければ解放しない。
    bool copy_buffer(const VSL_NAMESPACE::impl::BufferRef& source, const VSL_NAMESPACE::impl::BufferRef& destination,
                     VSL_NAMESPACE::CommandManager manager, std::size_t offset = 0, std::optional<std::size_t> size = std::nullopt);

    void require_copy_endpoints(const VSL_NAMESPACE::impl::BufferRef& source, const VSL_NAMESPACE::impl::BufferRef& destination,
                                const VSL_NAMESPACE::CommandManager& manager) {
        if (!source || !destination || !source.owner() || !destination.owner())
            throw std::invalid_argument("Buffer copy requires owned source and destination buffers");

        const auto& device = source.owner()->device;
        if (!device || device != destination.owner()->device || !source->buffer || !destination->buffer ||
            !manager.data_ || manager.data_->device != device)
            throw std::invalid_argument("Buffer copy requires valid buffers and a command manager on the same device");

        // 同期コピーは常にsourceの全量を扱うため、同じnative bufferへの転送は必ず自身と重なる。
        // 非ゼロoffsetのholderでは範囲検査がout_of_rangeを先に返すので、従来どおりinvalid_argumentとしてここで拒否する。
        if (source->buffer == destination->buffer)
            throw std::invalid_argument("Buffer copy ranges must not overlap");
    }

    bool copy_buffer(const VSL_NAMESPACE::impl::BufferRef& source, const VSL_NAMESPACE::impl::BufferRef& destination,
                     VSL_NAMESPACE::CommandManager manager, std::size_t offset, std::optional<std::size_t> size) {
        require_copy_endpoints(source, destination, manager);

        // 転送先が実際にhost-visibleなら、完了後のhost readまで可視にする。
        const auto bytes = source->requirement_size;
        const bool host_read = VSL_NAMESPACE::contain(destination->properties, VSL_NAMESPACE::MemoryProperty::HOST_VISIBLE);
        VSL_NAMESPACE::operation::validate_buffer_copy(*source, *destination, bytes, 0, offset, host_read);
        // validate_buffer_copyでoffset <= requirement_sizeを確かめた後なので、減算は折り返さない。
        if (size && (*size > destination->requirement_size - offset || bytes > *size))
            throw std::out_of_range("Buffer copy exceeds destination range");

        // 両端は呼び出し元の可変なメンバを借りている。事前検査した実体をここで確定し、以後はこの参照だけを使う。
        const auto& source_impl = *source;
        const auto& destination_impl = *destination;
        VSL_NAMESPACE::impl::ExclusiveSubmission transfer(std::move(manager));
        // command::CopyBufferと同じく、両端の所有者と物理状態を専用のWorkに登録してから記録する。
        // 使用登録はGPUを照会せず、前回のWorkの保持も解放しないため、登録中に両端は代入されない。
        const VSL_NAMESPACE::ResourceUse untracked{};
        const VSL_NAMESPACE::impl::BufferUse from{{&source, 1}, untracked};
        const VSL_NAMESPACE::impl::BufferUse to{{&destination, 1}, untracked};
        VSL_NAMESPACE::impl::record_buffer_uses(transfer.manager().get_buffer(), {from, to});
        VSL_NAMESPACE::operation::record_buffer_copy(transfer.command(), source_impl, destination_impl, bytes, 0, offset, host_read);
        transfer.submit_and_wait_queue_idle();
        return true;
    }
} // namespace

bool VSL_NAMESPACE::BufferAccessor::copy_by_buffer(CommandManager manager, BufferAccessor* source) {
    if (!source)
        throw std::invalid_argument("Buffer copy requires a source buffer");
    return copy_buffer(source->backend(), _storage, std::move(manager));
}

bool VSL_NAMESPACE::BufferAccessor::copy_by_image(CommandManager manager, const VSL_NAMESPACE::ImageAccessor& image) {
    auto phase = manager.start_phase<ComputePhase>();
    phase << command::CopyImageToBuffer(this, image);
    return true;
}

size_t VSL_NAMESPACE::BufferAccessor::size() {
    return _storage->requirement_size;
}

std::size_t VSL_NAMESPACE::BufferAccessor::requested_size() const {
    return _storage ? _storage->requirement_size : 0;
}

VSL_NAMESPACE::LogicalDeviceAccessor VSL_NAMESPACE::BufferAccessor::get_device() const {
    if (!_storage || !_storage.owner()->device)
        throw std::logic_error("Buffer is empty");
    // headerのDeviceだけを複製し、所有単位への参照は渡さない。
    return LogicalDeviceAccessor{_storage.owner()->device};
}

VSL_NAMESPACE::MemoryType VSL_NAMESPACE::BufferAccessor::get_usage() const {
    return _storage ? _storage->usage : MemoryType::NONE;
}

VSL_NAMESPACE::MemoryProperty VSL_NAMESPACE::BufferAccessor::get_memory_properties() const {
    return _storage ? _storage->properties : MemoryProperty::NONE;
}

VSL_NAMESPACE::BufferAccessor::LocalBufferHolder VSL_NAMESPACE::BufferAccessor::data(std::optional<size_t> size, size_t offset) {
    if (!_storage)
        throw std::logic_error("Buffer is empty");
    return GetData(this, size, offset, _storage->usage, _storage->properties, _storage->sharing);
}

void VSL_NAMESPACE::BufferAccessor::flush(LocalBufferHolder& holder) {
    if (!_storage)
        throw std::logic_error("Buffer is empty");
    FlushBuffer(holder, _storage->usage, _storage->properties, _storage->sharing);
}

VSL_NAMESPACE::BufferAccessor::LocalBufferHolder VSL_NAMESPACE::BufferAccessor::map_for_copy() {
    if (_storage)
        _storage->use.require_idle();
    return data();
}

void VSL_NAMESPACE::BufferAccessor::flush_copied(LocalBufferHolder& holder, std::size_t bytes) {
    if (!bytes)
        return;
    holder.size = bytes;
    flush(holder);
}

void VSL_NAMESPACE::BufferAccessor::LocalBufferHolder::flush() {
    flush(size);
}

void VSL_NAMESPACE::BufferAccessor::LocalBufferHolder::synchronize(std::size_t bytes, std::size_t relative_offset, bool flush) const {
    if (!_owner || !data || !_owner->mapped)
        throw std::logic_error("Buffer mapping is empty");
    if (relative_offset > size || bytes > size - relative_offset ||
        offset > _owner->requirement_size || size > _owner->requirement_size - offset)
        throw std::out_of_range("Buffer mapping range");
    const auto device = _owner.owner()->device->device;
    const vk::DeviceSize first = offset + relative_offset;
    if (flush)
        operation::flush_buffer(device, *_owner, first, bytes);
    else
        operation::invalidate_buffer(device, *_owner, first, bytes);
}

void VSL_NAMESPACE::BufferAccessor::LocalBufferHolder::flush(std::size_t bytes, std::size_t offset) const {
    synchronize(bytes, offset, true);
}

void VSL_NAMESPACE::BufferAccessor::LocalBufferHolder::invalidate(std::size_t bytes, std::size_t offset) const {
    synchronize(bytes, offset, false);
}

std::span<const std::byte> VSL_NAMESPACE::BufferAccessor::LocalBufferHolder::read(std::size_t bytes, std::size_t offset) const {
    invalidate(bytes, offset);
    return {static_cast<const std::byte*>(data) + offset, bytes};
}

void VSL_NAMESPACE::BufferAccessor::LocalBufferHolder::write(std::span<const std::byte> bytes, std::size_t relative_offset) const {
    if (!_owner || !data)
        throw std::logic_error("Buffer mapping is empty");
    if (relative_offset > size || bytes.size() > size - relative_offset ||
        offset > _owner->requirement_size || size > _owner->requirement_size - offset)
        throw std::out_of_range("Buffer mapping write range");
    if (!bytes.empty())
        std::memmove(static_cast<std::byte*>(data) + relative_offset, bytes.data(), bytes.size());
    flush(bytes.size(), relative_offset);
}

std::shared_ptr<VSL_NAMESPACE::ResourceUseState> VSL_NAMESPACE::impl::BufferRef::use_state() const {
    // 状態は実体と同じ確保の中にあり、所有単位のcontrol blockを共有する。
    if (!get())
        return {};
    return {owner(), &get()->use};
}

VSL_NAMESPACE::impl::BufferRef
VSL_NAMESPACE::BufferAccessor::MakeBuffer(LogicalDeviceAccessor device, size_t size, MemoryType mem_type,
                                          MemoryProperty mem_property, SharingMode sharing_mode) {
    return MakeStorage(std::move(device), impl::BufferRequest{.size = size, .usage = mem_type, .properties = mem_property, .sharing = sharing_mode});
}

VSL_NAMESPACE::impl::BufferRef VSL_NAMESPACE::BufferAccessor::MakeStorage(LogicalDeviceAccessor device, const impl::BufferRequest& request) {
    return lifetime::make_resource<operation::BufferRecipe>(std::move(device.data_), request);
}

void VSL_NAMESPACE::BufferAccessor::FlushBuffer(LocalBufferHolder& holder, MemoryType, MemoryProperty mem_property, SharingMode) {
    if (!contain(mem_property, MemoryProperty::HOST_VISIBLE))
        throw exceptions::MemoryNotHostVisibleException(std::source_location::current());
    holder.flush();
}

VSL_NAMESPACE::BufferAccessor::LocalBufferHolder VSL_NAMESPACE::BufferAccessor::GetData(
    BufferAccessor* buffer, std::optional<size_t> bytes, size_t offset, MemoryType, MemoryProperty mem_property, SharingMode) {
    if (!contain(mem_property, MemoryProperty::HOST_VISIBLE))
        throw exceptions::MemoryNotHostVisibleException(std::source_location::current());
    if (!buffer || !buffer->_storage)
        throw std::logic_error("Buffer is empty");
    const auto& storage = buffer->_storage;
    if (offset > storage->requirement_size)
        throw exceptions::RuntimeException("buffer", "mapped offset is outside requested storage");
    const auto length = bytes.value_or(storage->requirement_size - offset);
    if (length > storage->requirement_size - offset)
        throw exceptions::RuntimeException("buffer", "mapped range is outside requested storage");
    const auto mapped = operation::map_buffer(storage.owner()->device->device, *storage);
    LocalBufferHolder holder(buffer, length, offset, mapped + offset);
    holder.invalidate(length);
    return holder;
}

bool VSL_NAMESPACE::BufferAccessor::LocalBufferHolder::copy_by_image(CommandManager manager, const ImageAccessor& image) {
    if (!_owner)
        throw std::logic_error("Buffer mapping is empty");
    auto phase = manager.start_phase<ComputePhase>();
    phase << command::CopyImageToBuffer(_owner, image, ImageLayout::GENERAL, {}, true, offset, size);
    return true;
}

bool VSL_NAMESPACE::BufferAccessor::LocalBufferHolder::copy_by_buffer(CommandManager manager, BufferAccessor* buffer) {
    if (!_owner)
        throw std::logic_error("Buffer mapping is empty");
    if (!buffer)
        throw std::invalid_argument("Buffer copy requires a source buffer");
    return copy_buffer(buffer->backend(), _owner, std::move(manager), offset, size);
}

VSL_NAMESPACE::BufferAccessor::LocalBufferHolder::~LocalBufferHolder() = default;

VSL_NAMESPACE::BufferAccessor::LocalBufferHolder::LocalBufferHolder(LocalBufferHolder&& other)
    : parent(std::exchange(other.parent, nullptr)), size(std::exchange(other.size, 0)), offset(std::exchange(other.offset, 0)),
      data(std::exchange(other.data, nullptr)), _owner(std::move(other._owner)) {}

VSL_NAMESPACE::BufferAccessor::LocalBufferHolder::LocalBufferHolder(BufferAccessor* parent, std::size_t size, std::size_t offset, void* data)
    : parent(parent), size(size), offset(offset), data(data), _owner(parent ? parent->_storage : impl::BufferRef{}) {}

bool VSL_NAMESPACE::helper::copy_with_shift_offset(void* data, size_t max_size, size_t& offset) {
    return true;
}
