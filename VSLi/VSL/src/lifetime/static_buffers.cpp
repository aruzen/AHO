#include <VSL/utils/typed_static_buffers.hpp>
#include <VSL/lifetime/resource_placement.hpp>
#include <VSL/operation/buffer_ops.hpp>
#include <VSL/operation/image_ops.hpp>

namespace VSL_NAMESPACE::lifetime::detail {
    // 型ごとの対応だけをここに置く。swapchain から借用する Image は生成要求が異なる。
    template<class Request>
    struct SlotRecipe;
    template<>
    struct SlotRecipe<impl::BufferRequest> : operation::BufferRecipe {};
    template<>
    struct SlotRecipe<impl::ImageRequest> : operation::ImageRecipe {};
    template<>
    struct SlotRecipe<impl::SamplerRequest> : operation::SamplerRecipe {};

    template<class Layout, class Request>
    void SlotOperations<Layout, Request>::Initialize(impl::ResourceHeader& header, std::byte* address, const Request& request) {
        using R = SlotRecipe<Request>;
        static_assert(ResourceRecipe<R, Request> && std::same_as<Impl, typename R::Impl>);
        static_assert(Layout::SIZE == sizeof(Impl) && Layout::ALIGNMENT == alignof(Impl));
        R::Validate(request);
        construct_with<Impl, R>(address, header.context(), request);
    }

    template<class Layout, class Request>
    auto SlotOperations<Layout, Request>::Resolve(std::byte* address) noexcept -> Impl& {
        return *std::launder(reinterpret_cast<Impl*>(address));
    }

    template<class Layout, class Request>
    void SlotOperations<Layout, Request>::Finalize(impl::ResourceHeader& header, std::byte* address) noexcept {
        destroy_with<SlotRecipe<Request>>(Resolve(address), header.context());
    }

    template class SlotOperations<storage::BufferLayout, impl::BufferRequest>;
    template class SlotOperations<storage::ImageLayout, impl::ImageRequest>;
    template class SlotOperations<storage::SamplerLayout, impl::SamplerRequest>;
} // namespace VSL_NAMESPACE::lifetime::detail

void VSL_NAMESPACE::typed::detail::StaticPlacement::Mark(impl::BufferImpl& buffer, const Completion& completion) {
    buffer.use.mark_used(completion);
}
