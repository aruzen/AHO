#include <VSL/utils/typed_buffer_view.hpp>

namespace VSL_NAMESPACE::typed::detail {
    ResourceUse buffer_view_use(const impl::BufferRef& buffer, ResourceUse use) {
        if (!use.owner)
            use.owner = buffer.owner();
        auto physical = buffer.use_state();
        if (!use.state) {
            use.state = std::move(physical);
        } else if (use.state != physical) {
            // 既存の外部 state は強参照のまま保つ。物理世代の寿命は view の BufferRef が保証する。
            if (auto extra = use.observer.lock(); extra && extra != physical && extra != use.state)
                throw std::invalid_argument("A buffer view can track only one additional use state");
            use.observer = physical;
        }
        return use;
    }

    void validate_buffer_view(const BufferAccessor& buffer, MemoryType usage, size_t offset, size_t count, size_t stride, size_t alignment) {
        if (!buffer || !contain(buffer.get_usage(), usage))
            throw std::invalid_argument("Typed buffer view requires matching buffer usage");
        if (!count || offset > buffer.requested_size() || !stride || count > (buffer.requested_size() - offset) / stride)
            throw std::out_of_range("Typed buffer view exceeds requested storage");
        if (!alignment || offset % alignment)
            throw std::invalid_argument("Typed buffer view offset violates payload alignment");
    }
} // namespace VSL_NAMESPACE::typed::detail
