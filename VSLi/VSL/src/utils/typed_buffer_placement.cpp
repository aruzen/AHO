#include <VSL/utils/typed_buffer_placement.hpp>
#include <VSL/lifetime/resource_placement.hpp>
#include <VSL/operation/buffer_ops.hpp>

namespace VSL_NAMESPACE::typed::detail {
    std::vector<impl::BufferRef> place_buffers(const LogicalDeviceAccessor& device, std::span<const impl::BufferRequest> requests) {
        // 配置はライブラリ内の実型で計算する。利用側はBufferImplの寸法に依存しない。
        return lifetime::place_resources<operation::BufferRecipe>(device.data_, requests);
    }
} // namespace VSL_NAMESPACE::typed::detail
