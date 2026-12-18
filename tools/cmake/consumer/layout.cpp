#include <VSL/utils/static_layout.hpp>
#include <VSL/vulkan/_pimpls.hpp>

template<typename T>
concept Complete = requires { sizeof(T); };

static_assert(!Complete<vsl::impl::BufferImpl>);
using Layout = vsl::storage::BufferLayout;
static_assert(Layout::SIZE > 0 && Layout::ALIGNMENT > 0 && Layout::SIZE % Layout::ALIGNMENT == 0);

int main() {
    vsl::storage::verify_layout(Layout{});
}
