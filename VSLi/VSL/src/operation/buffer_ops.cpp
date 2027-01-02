#include <VSL/operation/buffer_ops.hpp>
#include <VSL/exceptions.hpp>

#include <optional>
#include <stdexcept>

namespace VSL_NAMESPACE::operation {
    namespace {
        // 要求を満たすmemory typeを選ぶ。host-visibleの要求ではcoherentな型を優先する。
        std::optional<std::uint32_t> select_memory_type(const vk::PhysicalDeviceMemoryProperties& properties, std::uint32_t type_bits,
                                                        MemoryProperty mem_property) {
            const auto required = vk::MemoryPropertyFlags{static_cast<unsigned int>(mem_property)};
            std::optional<std::uint32_t> selected;
            for (std::uint32_t i = 0; i < properties.memoryTypeCount; ++i) {
                const auto flags = properties.memoryTypes[i].propertyFlags;
                if (!(type_bits & (1u << i)) || (flags & required) != required)
                    continue;
                if (!selected)
                    selected = i;
                if (contain(mem_property, MemoryProperty::HOST_VISIBLE) && (flags & vk::MemoryPropertyFlagBits::eHostCoherent)) {
                    selected = i;
                    break;
                }
            }
            return selected;
        }

        // 非coherentなメモリの同期範囲。確保の末尾を越える場合はVK_WHOLE_SIZEで残りを指定する。
        std::optional<vk::MappedMemoryRange> noncoherent_range(const impl::BufferImpl& target, vk::DeviceSize offset, vk::DeviceSize bytes) {
            if (!bytes || contain(target.properties, MemoryProperty::HOST_COHERENT))
                return std::nullopt;
            const auto atom = target.atom_size;
            const vk::DeviceSize begin = offset - offset % atom;
            const vk::DeviceSize end = offset + bytes;
            const auto padding = (atom - end % atom) % atom;
            const auto length = target.allocated_size - end < padding ? VK_WHOLE_SIZE : end + padding - begin;
            return vk::MappedMemoryRange{.memory = target.device_mem, .offset = begin, .size = length};
        }
    } // namespace

    void BufferRecipe::Validate(const Request& request) {
        if (!request.size || request.usage == MemoryType::NONE)
            throw std::invalid_argument("Buffer requires positive size and usage");
    }

    void BufferRecipe::Initialize(impl::BufferImpl& value, impl::LogicalDeviceImpl& device) {
        initialize_buffer(value, device, value.requirement_size, value.usage, value.properties, value.sharing);
    }

    void BufferRecipe::Finalize(impl::BufferImpl& value, impl::LogicalDeviceImpl& device) noexcept {
        destroy_buffer(device.device, value);
    }

    void initialize_buffer(impl::BufferImpl& target, impl::LogicalDeviceImpl& device, std::size_t size,
                           MemoryType mem_type, MemoryProperty mem_property, SharingMode sharing_mode) {
        target.usage = mem_type;
        target.requirement_size = size;
        vk::BufferCreateInfo info{.size = size, .usage = vk::BufferUsageFlags{static_cast<unsigned int>(mem_type)}, .sharingMode = static_cast<vk::SharingMode>(sharing_mode)};
        const std::uint32_t families[] = {device.graphics_family, device.present_family};
        if (sharing_mode == SharingMode::CONCURRENT) {
            if (families[0] == families[1])
                info.sharingMode = vk::SharingMode::eExclusive;
            else {
                info.queueFamilyIndexCount = 2;
                info.pQueueFamilyIndices = families;
            }
        }
        target.buffer = device.device.createBuffer(info);
        const auto requirements = device.device.getBufferMemoryRequirements(target.buffer);
        const auto properties = device.parent_device->device.getMemoryProperties();
        const auto selected = select_memory_type(properties, requirements.memoryTypeBits, mem_property);
        if (!selected)
            throw exceptions::RuntimeException("MemoryTypeNotFound", "No memory type satisfies the buffer requirements");
        target.properties = static_cast<MemoryProperty>(static_cast<unsigned int>(properties.memoryTypes[*selected].propertyFlags));
        target.allocated_size = requirements.size;
        target.atom_size = device.parent_device->device.getProperties().limits.nonCoherentAtomSize;
        target.device_mem = device.device.allocateMemory({.allocationSize = requirements.size, .memoryTypeIndex = *selected});
        device.device.bindBufferMemory(target.buffer, target.device_mem, 0);
    }

    void destroy_buffer(vk::Device device, impl::BufferImpl& target) noexcept {
        if (target.mapped)
            device.unmapMemory(target.device_mem);
        device.destroyBuffer(target.buffer);
        device.freeMemory(target.device_mem);
        target.mapped = nullptr;
        target.buffer = nullptr;
        target.device_mem = nullptr;
    }

    std::byte* map_buffer(vk::Device device, impl::BufferImpl& target) {
        if (!target.mapped)
            target.mapped = device.mapMemory(target.device_mem, 0, VK_WHOLE_SIZE);
        return static_cast<std::byte*>(target.mapped);
    }

    void flush_buffer(vk::Device device, const impl::BufferImpl& target, vk::DeviceSize offset, vk::DeviceSize bytes) {
        if (const auto range = noncoherent_range(target, offset, bytes))
            device.flushMappedMemoryRanges(*range);
    }

    void invalidate_buffer(vk::Device device, const impl::BufferImpl& target, vk::DeviceSize offset, vk::DeviceSize bytes) {
        if (const auto range = noncoherent_range(target, offset, bytes))
            device.invalidateMappedMemoryRanges(*range);
    }

    void validate_buffer_copy(const impl::BufferImpl& source, const impl::BufferImpl& destination, std::size_t bytes,
                              std::size_t source_offset, std::size_t destination_offset, bool host_read) {
        if (!contain(source.usage, MemoryType::TRANSFER_SOURCE) || !contain(destination.usage, MemoryType::TRANSFER_DESTINATION))
            throw std::invalid_argument("Buffer copy requires transfer usage");
        if (!bytes || source_offset > source.requirement_size || bytes > source.requirement_size - source_offset ||
            destination_offset > destination.requirement_size || bytes > destination.requirement_size - destination_offset)
            throw std::out_of_range("Buffer copy range");
        if (source.device_mem == destination.device_mem &&
            source_offset < destination_offset + bytes && destination_offset < source_offset + bytes)
            throw std::invalid_argument("Buffer copy ranges must not overlap");
        if (host_read && !contain(destination.properties, MemoryProperty::HOST_VISIBLE))
            throw std::invalid_argument("HOST read requires host-visible buffer memory");
    }

    void record_buffer_copy(vk::CommandBuffer command, const impl::BufferImpl& source, const impl::BufferImpl& destination,
                            std::size_t bytes, std::size_t source_offset, std::size_t destination_offset, bool host_read) {
        const vk::BufferMemoryBarrier before[] = {
            {
                .srcAccessMask = vk::AccessFlagBits::eMemoryWrite,
                .dstAccessMask = vk::AccessFlagBits::eTransferRead,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .buffer = source.buffer,
                .offset = source_offset,
                .size = bytes,
            },
            {
                .srcAccessMask = vk::AccessFlagBits::eMemoryRead | vk::AccessFlagBits::eMemoryWrite,
                .dstAccessMask = vk::AccessFlagBits::eTransferWrite,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .buffer = destination.buffer,
                .offset = destination_offset,
                .size = bytes,
            },
        };
        command.pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands, vk::PipelineStageFlagBits::eTransfer, {}, {}, vk::ArrayProxy<const vk::BufferMemoryBarrier>{2, before}, {});
        command.copyBuffer(source.buffer, destination.buffer, vk::BufferCopy{source_offset, destination_offset, bytes});

        vk::PipelineStageFlags stages = vk::PipelineStageFlagBits::eAllCommands;
        vk::AccessFlags access = vk::AccessFlagBits::eMemoryRead | vk::AccessFlagBits::eMemoryWrite;
        if (host_read) {
            stages |= vk::PipelineStageFlagBits::eHost;
            access |= vk::AccessFlagBits::eHostRead;
        }
        const vk::BufferMemoryBarrier after{
            .srcAccessMask = vk::AccessFlagBits::eTransferWrite,
            .dstAccessMask = access,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .buffer = destination.buffer,
            .offset = destination_offset,
            .size = bytes,
        };

        command.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer, stages, {}, {}, after, {});
    }

    void submit_buffer_copy_and_wait(vk::CommandBuffer command, vk::Queue queue, const impl::BufferImpl& source,
                                     const impl::BufferImpl& destination, std::size_t bytes, std::size_t source_offset,
                                     std::size_t destination_offset, bool host_read) {
        command.begin(vk::CommandBufferBeginInfo{});
        record_buffer_copy(command, source, destination, bytes, source_offset, destination_offset, host_read);
        command.end();

        const vk::SubmitInfo submit{.commandBufferCount = 1, .pCommandBuffers = &command};
        queue.submit(submit);
        queue.waitIdle();
    }
} // namespace VSL_NAMESPACE::operation
