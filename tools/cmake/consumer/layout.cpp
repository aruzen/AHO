#include <VSL/utils/static_layout.hpp>
#include <VSL/utils/typed_static_buffers.hpp>
#include <VSL/vulkan/_pimpls.hpp>
#include <stdexcept>

template<typename T>
concept Complete = requires { sizeof(T); };

static_assert(!Complete<vsl::impl::BufferImpl>);
using Layout = vsl::storage::BufferLayout;
static_assert(Layout::SIZE > 0 && Layout::ALIGNMENT > 0 && Layout::SIZE % Layout::ALIGNMENT == 0);

int main() {
    namespace fixed = vsl::lifetime::detail;
    try {
        fixed::FixedBlock<fixed::BufferSlot, fixed::ImageSlot, fixed::SamplerSlot> mixed({}, {}, {}, {});
        return 1;
    } catch (const std::invalid_argument&) {
        // 空 Device は構築前に拒否される。
    }
    // 公開ヘッダーだけで型付きの生成入口をインスタンス化し、GPU がなくてもリンクと空 Device の拒否を検証する。
    try {
        using Host = vsl::Buffer<vsl::MemoryType::TRANSFER_SOURCE, vsl::MemoryProperty::HOST_VISIBLE>;
        vsl::typed::StaticBufferPlacement::Place<Host, Host>({}, {16, 16});
    } catch (const std::invalid_argument&) {
        return 0;
    }
    return 1;
}
