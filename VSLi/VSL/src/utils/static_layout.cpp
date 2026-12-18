#include <VSL/storage/buffer_impl.hpp>
#include <VSL/utils/static_layout.hpp>

namespace VSL_NAMESPACE::storage {
    static_assert(BufferLayout::SIZE == sizeof(impl::BufferImpl));
    static_assert(BufferLayout::ALIGNMENT == alignof(impl::BufferImpl));

    void verify_layout(BufferLayout) noexcept {}
} // namespace VSL_NAMESPACE::storage
