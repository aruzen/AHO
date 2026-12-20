#include <VSL/utils/typed_resource_allocation.hpp>
#ifndef VSL_TYPED_CASE
#define VSL_TYPED_CASE 0
#endif
namespace {
    namespace t = vsl::typed;
    using Resources = t::ResourceSchema<t::DescriptorSet<2, t::UniformBinding<3, float, vsl::ShaderFlag::VERTEX>>>;
#if VSL_TYPED_CASE == 0
    using Schema = t::ResourceAllocationSchema<Resources, t::BufferAllocation<2, 3>>;
    constexpr t::ResourceAllocationPlan<Schema> PLAN(3);
    static_assert(PLAN.totals().buffers == 3 && PLAN.totals().payload_bytes == 12);
#elif VSL_TYPED_CASE == 1
    using Invalid = t::ResourceAllocationSchema<Resources>;
    static_assert(sizeof(Invalid) > 0);
#elif VSL_TYPED_CASE == 2
    using Invalid = t::ResourceAllocationSchema<Resources, t::BufferAllocation<2, 3>, t::BufferAllocation<2, 3>>;
    static_assert(sizeof(Invalid) > 0);
#elif VSL_TYPED_CASE == 3
    using Invalid = t::ResourceAllocationSchema<Resources, t::BufferAllocation<1, 3>>;
    static_assert(sizeof(Invalid) > 0);
#elif VSL_TYPED_CASE == 4
    using Invalid = t::ResourceAllocationSchema<Resources, t::BufferAllocation<2, 4>>;
    static_assert(sizeof(Invalid) > 0);
#elif VSL_TYPED_CASE == 5
    using Images = t::ResourceSchema<t::DescriptorSet<2, t::TextureBinding<3, vsl::ShaderFlag::FRAGMENT>>>;
    using Invalid = t::ResourceAllocationSchema<Images, t::BufferAllocation<2, 3>>;
    static_assert(sizeof(Invalid) > 0);
#elif VSL_TYPED_CASE == 6
    using Invalid = t::ResourceAllocationSchema<Resources, t::BufferAllocation<2, 3, t::FixedElements<0>>>;
    static_assert(sizeof(Invalid) > 0);
#elif VSL_TYPED_CASE == 7
    using Invalid = t::ResourceAllocationSchema<Resources, t::BufferAllocation<2, 3, t::FixedElements<1>, static_cast<t::ResourceScope>(7)>>;
    static_assert(sizeof(Invalid) > 0);
#elif VSL_TYPED_CASE == 8
    using Schema = t::ResourceAllocationSchema<Resources, t::BufferAllocation<2, 3>>;
    void rejected(t::ResourceAllocationSizes<Schema>& sizes) {
        sizes.set<2, 3>(4);
    }
#elif VSL_TYPED_CASE == 9
    using Schema = t::ResourceAllocationSchema<Resources, t::BufferAllocation<2, 3, t::RuntimeElements>>;
    void rejected(t::ResourceAllocationSizes<Schema>& sizes) {
        sizes.set<2, 4>(4);
    }
#elif VSL_TYPED_CASE == 10
    using Invalid = t::BufferAllocation<2, 3, int>;
    static_assert(sizeof(Invalid) > 0);
#elif VSL_TYPED_CASE == 11
    using A = t::BufferResource<t::ResourceId{1}>;
    using Invalid = t::ResourceAllocationSchema<Resources, t::BindBuffers<2, 3, A, A>>;
    static_assert(sizeof(Invalid) > 0);
#elif VSL_TYPED_CASE >= 12
    using A = t::BufferResource<t::ResourceId{1}>;
    using Shared = t::BufferResource<A::ID, t::FixedElements<1>, t::ResourceScope::SHARED>;
    using Larger = t::BufferResource<A::ID, t::FixedElements<2>>;
    using Other = std::conditional_t<VSL_TYPED_CASE == 12, Shared, std::conditional_t<VSL_TYPED_CASE == 13, Larger, A>>;
    using Payload = std::conditional_t<VSL_TYPED_CASE == 14, std::uint32_t, float>;
    using Second = std::conditional_t<VSL_TYPED_CASE == 15, t::StorageBinding<1, float, vsl::ShaderFlag::VERTEX>,
                                      t::UniformBinding<1, Payload, vsl::ShaderFlag::VERTEX>>;
    using Pair = t::ResourceSchema<t::DescriptorSet<0, t::UniformBinding<0, float, vsl::ShaderFlag::VERTEX>, Second>>;
    using Invalid = t::ResourceAllocationSchema<Pair, t::BindBuffers<0, 0, A>, t::BindBuffers<0, 1, Other>>;
    static_assert(sizeof(Invalid) > 0);
#endif
} // namespace
