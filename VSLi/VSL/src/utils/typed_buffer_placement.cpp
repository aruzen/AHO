#include <VSL/utils/typed_buffer_placement.hpp>
#include <VSL/lifetime/buffer_placement.hpp>
#include <VSL/storage/layout.hpp>

#include <stdexcept>
#include <vector>

namespace VSL_NAMESPACE::typed::detail {
    std::vector<impl::BufferRef> place_buffers(const LogicalDeviceAccessor& device, std::span<const impl::BufferRequest> requests) {
        if (requests.empty())
            return {};
        // 配置はライブラリ内の実型で計算する。利用側はBufferImplの寸法に依存しない。
        const std::vector<storage::Footprint> elements(requests.size(), storage::footprint_of<impl::BufferImpl>());
        std::vector<storage::Slot> slots(requests.size());
        if (!storage::plan_layout(elements, slots))
            throw std::length_error("Typed buffer arena layout overflow");
        auto builder = lifetime::ArenaBuilder::Create(device.data_, slots);
        if (!builder)
            throw std::length_error("Typed buffer arena reservation failed");
        for (std::size_t index = 0; index < requests.size(); ++index)
            if (!lifetime::emplace_buffer(*builder, index, requests[index]))
                throw std::logic_error("Typed buffer arena construction order");
        auto arena = std::move(*builder).publish();
        if (!arena)
            throw std::logic_error("Typed buffer arena publication failed");
        // 公開時に計画を一度だけ照合し、各実体はoffsetから直接借用する。
        const auto block = arena->block(slots);
        if (!block)
            throw std::logic_error("Typed buffer arena plan mismatch");
        std::vector<impl::BufferRef> result;
        result.reserve(slots.size());
        for (const storage::Slot& slot : slots)
            result.push_back(lifetime::buffer_ref(*arena, block->at<impl::BufferImpl>(slot.offset)));
        return result;
    }
} // namespace VSL_NAMESPACE::typed::detail
