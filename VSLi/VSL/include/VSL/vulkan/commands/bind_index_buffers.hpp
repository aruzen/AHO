#pragma once
#include "../../define.hpp"
#include "../pv.hpp"
#include "../command.hpp"
#include "../resource_use.hpp"

#include "../buffer.hpp"

namespace VSL_NAMESPACE::command {
    enum class IndexType {
        UINT16,
        UINT32
    };
    struct BindIndexBufferAt : Command {
        BindIndexBufferAt(const BufferAccessor& source, IndexType type, size_t offset = 0, ResourceUse use = {});
        void invoke(CommandPool pool, CommandBuffer buffer, CommandManager manager) override;
        void track(const CommandBuffer& buffer) const;
        const impl::BufferRef& source() const { return _source; }
        size_t offset() const { return _offset; }
        IndexType type() const { return _type; }

    private:
        impl::BufferRef _source;
        size_t _offset;
        IndexType _type;
        ResourceUse _use;
    };
    struct BindIndexBuffer : Command {
        template<MemoryType mem_type, MemoryProperty mem_property, SharingMode sharing_mode = SharingMode::EXCLUSIVE>
        requires((unsigned int)(mem_type & MemoryType::INDEX_BUFFER) != 0)
        BindIndexBuffer(const Buffer<mem_type, mem_property, sharing_mode>&, uint32_t offset = 0);

        const impl::BufferRef& source() const& { return _binding.source(); }
        const impl::BufferRef& source() const&& = delete;
        size_t offset() const { return _binding.offset(); }

        void invoke(CommandPool pool, CommandBuffer buffer, CommandManager manager);

    private:
        BindIndexBufferAt _binding;
    };

    // ===============================================================================================

    template<MemoryType mem_type, MemoryProperty mem_property, SharingMode sharing_mode>
    requires((unsigned int)(mem_type & MemoryType::INDEX_BUFFER) != 0)
    VSL_NAMESPACE::command::BindIndexBuffer::BindIndexBuffer(const Buffer<mem_type, mem_property, sharing_mode>& buffer, uint32_t offset)
        : _binding(buffer, IndexType::UINT32, offset) {}
} // namespace VSL_NAMESPACE::command
