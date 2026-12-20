#pragma once
#include "../define.hpp"
#include "../vulkan/_pimpls.hpp"

#include <span>
#include <vector>

namespace VSL_NAMESPACE::typed::detail {
    // 生成側だけが格納できる固定ブロック。型消去後も slot 数を公開時に照合する。
    class BufferBlock {
        friend struct StaticPlacement;
        std::shared_ptr<void> _owner;
        size_t _count = 0;
    };

    // 寿命を揃えるBufferを一つのarenaへまとめて置く。戻り値は要求と同じ順で、全要素が同じ所有単位を共有する。
    // 配置計算・構築・公開はライブラリ内で行う。要求が空なら空を返す。
    std::vector<impl::BufferRef> place_buffers(const LogicalDeviceAccessor& device, std::span<const impl::BufferRequest> requests);
} // namespace VSL_NAMESPACE::typed::detail
