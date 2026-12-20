#pragma once
#include "../../define.hpp"
#include "../pv.hpp"
#include "../command.hpp"
#include "../resource_use.hpp"

#include "../buffer.hpp"
#include <concepts>

namespace VSL_NAMESPACE::command {
    // Explicit binding, with ownership retained even if the C++ buffer wrapper is destroyed.
    struct BindVertexBufferAt : Command {
        BindVertexBufferAt(std::uint32_t binding, const BufferAccessor& source, size_t offset = 0, ResourceUse use = {});
        BindVertexBufferAt(std::uint32_t binding, impl::BufferRef source, size_t offset = 0, ResourceUse use = {});
        void invoke(CommandPool pool, CommandBuffer buffer, CommandManager manager) override;
        void track(const CommandBuffer& buffer) const;
        std::uint32_t binding() const { return _binding; }
        size_t offset() const { return _offset; }
        const impl::BufferRef& source() const { return _source; }

    private:
        std::uint32_t _binding;
        size_t _offset;
        impl::BufferRef _source;
        ResourceUse _use;
    };

    struct BindVertexBuffer : Command {
        template<typename... Args>
        requires((std::convertible_to<Args*, const BufferAccessor*> &&
                  ((unsigned int)(Args::TYPE & MemoryType::VERTEX_BUFFER) != 0)) &&
                 ...)
        BindVertexBuffer(const Args&... args);

        // add 時点の物理世代を記録まで保持する。
        std::vector<impl::BufferRef> buffers;

        template<MemoryType mem_type, MemoryProperty mem_property, SharingMode sharing_mode = SharingMode::EXCLUSIVE>
        requires((unsigned int)(mem_type & MemoryType::VERTEX_BUFFER) != 0)
        void add(const Buffer<mem_type, mem_property, sharing_mode>&);

        void invoke(CommandPool pool, CommandBuffer buffer, CommandManager manager);
    };

    // ===============================================================================================

    template<typename... Args>
    requires((std::convertible_to<Args*, const BufferAccessor*> &&
              ((unsigned int)(Args::TYPE & MemoryType::VERTEX_BUFFER) != 0)) &&
             ...)
    VSL_NAMESPACE::command::BindVertexBuffer::BindVertexBuffer(const Args&... args) {
        (..., this->add(args));
    }

    template<VSL_NAMESPACE::MemoryType mem_type, VSL_NAMESPACE::MemoryProperty mem_property, SharingMode sharing_mode>
    requires((unsigned int)(mem_type & MemoryType::VERTEX_BUFFER) != 0)
    void VSL_NAMESPACE::command::BindVertexBuffer::add(const VSL_NAMESPACE::Buffer<mem_type, mem_property, sharing_mode>& buffer) {
        buffers.push_back(buffer.backend());
    }
} // namespace VSL_NAMESPACE::command
