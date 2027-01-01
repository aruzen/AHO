#pragma once
#include "../buffer_and_image_accessor.hpp"
#include "../command.hpp"
#include "../resource_use.hpp"

namespace VSL_NAMESPACE::command {
    // RenderPass外で範囲を転送し、後続のGPUアクセスへ可視化する。送信・待機は行わない。
    struct CopyBuffer : Command {
        CopyBuffer(const BufferAccessor* source, const BufferAccessor* destination, std::size_t bytes,
                   std::size_t source_offset = 0, std::size_t destination_offset = 0, bool host_read = false);

        void validate() const;
        void invoke(CommandPool pool, CommandBuffer buffer, CommandManager manager) override;
        // 上位の所有者と論理状態を同じ検査・使用登録に含める。追加の使用情報は記録時だけ借りる。
        void record(CommandBuffer& buffer, const CommandManager& manager, const ResourceUse& source_use, const ResourceUse& destination_use) const;

    private:
        impl::BufferRef _source;
        impl::BufferRef _destination;
        std::size_t _bytes;
        std::size_t _source_offset;
        std::size_t _destination_offset;
        bool _host_read;
    };
} // namespace VSL_NAMESPACE::command
