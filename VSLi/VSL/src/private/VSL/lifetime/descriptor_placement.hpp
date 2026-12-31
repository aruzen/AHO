#pragma once
#include <VSL/lifetime/resource_arena.hpp>

namespace VSL_NAMESPACE::lifetime {
    // 親は同じ builder の構築済み slot に限定する。失敗時にも未公開の参照を外へ渡さない。
    struct DescriptorPlacement {
        using Pool = impl::GraphicResourcePoolImpl;
        using Set = impl::GraphicResourceImpl;
        using Layout = impl::ResourceBindingLayoutImpl;

        static std::expected<SlotKey<Pool>, LifetimeError> EmplacePool(ArenaBuilder& builder, size_t index,
                                                                       std::span<const vk::DescriptorPoolSize> sizes);
        static std::expected<SlotKey<Set>, LifetimeError> EmplaceSet(ArenaBuilder& builder, size_t index,
                                                                     SlotKey<Pool> pool, SlotKey<Layout> layout);
    };
} // namespace VSL_NAMESPACE::lifetime
