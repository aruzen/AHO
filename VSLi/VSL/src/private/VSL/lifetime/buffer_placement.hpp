#pragma once
#include <VSL/define.hpp>
#include <VSL/vulkan/buffer_and_image_accessor.hpp>
#include "VSL/lifetime/resource_arena.hpp"
#include "VSL/operation/buffer_ops.hpp"

#include <cstddef>
#include <expected>

// arenaのslotへBufferを置き、公開済みのarenaから単独配置と同じBufferRefを得る。
// 構築と破棄は単独配置と同じBufferRecipeを使う。
namespace VSL_NAMESPACE::lifetime {
    // 要求を検査してから、次のslotにBufferを構築する。Vulkanの失敗はslotを未構築へ戻して再送出する。
    std::expected<SlotKey<impl::BufferImpl>, LifetimeError> emplace_buffer(ArenaBuilder& builder, std::size_t index,
                                                                           const impl::BufferRequest& request);
    // 動的な参照。keyの型とoffsetが構築済みのslotと一致しなければ空を返す。
    impl::BufferRef buffer_ref(const PublishedArena& arena, SlotKey<impl::BufferImpl> key);
    // 静的な参照。Block::atで借用した実体と、arena全体の所有を組にする。
    impl::BufferRef buffer_ref(const PublishedArena& arena, impl::BufferImpl& borrowed);

    inline std::expected<SlotKey<impl::BufferImpl>, LifetimeError> emplace_buffer(ArenaBuilder& builder, std::size_t index,
                                                                                  const impl::BufferRequest& request) {
        operation::validate_buffer_request(builder.header().device.get(), request.size, request.usage);
        return builder.emplace<impl::BufferImpl, operation::BufferRecipe>(index, request);
    }

    inline impl::BufferRef buffer_ref(const PublishedArena& arena, SlotKey<impl::BufferImpl> key) {
        auto* buffer = arena.find(key);
        return buffer ? impl::BufferRef(*buffer, arena.owner()) : impl::BufferRef{};
    }

    inline impl::BufferRef buffer_ref(const PublishedArena& arena, impl::BufferImpl& borrowed) {
        return impl::BufferRef(borrowed, arena.owner());
    }
} // namespace VSL_NAMESPACE::lifetime
