#include <VSL/storage/buffer_impl.hpp>
#include <VSL/utils/static_layout.hpp>

namespace VSL_NAMESPACE::storage {
    void verify_layout(BufferLayout) noexcept {}
    void verify_layout(ImageLayout) noexcept {}
    void verify_layout(SamplerLayout) noexcept {}
} // namespace VSL_NAMESPACE::storage
