#pragma once
#include <VSL/define.hpp>
#include <VSL/vulkan/_pimpls.hpp>
#include "VSL/lifetime/direct.hpp"
#include "VSL/lifetime/resource_arena.hpp"
#include "VSL/storage/layout.hpp"

#include <concepts>
#include <cstddef>
#include <expected>
#include <memory>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

// 生成要求から資源を作る共通の入口。単独配置とarenaのどちらも、同じrecipeで要求の検査・構築・破棄を行う。
// 資源ごとの違いはrecipeだけに置き、資源ごとの所有型や配置用の関数は作らない。
namespace VSL_NAMESPACE::lifetime {
    // 生成要求を検査できるrecipe。Implは実体、Refは解決済みの参照、Requestは実体を構築する値。
    // Validateは不正な要求に例外を送出する。実体の構築より前に呼ぶ。
    template<class R>
    concept ResourceRecipe = Recipe<R, typename R::Impl, impl::LogicalDeviceImpl> &&
                             std::constructible_from<typename R::Impl, const typename R::Request&> &&
                             requires(const typename R::Request& request) { R::Validate(request); };

    // 親Deviceを持つheaderと実体1つを1回の確保で作る。
    template<ResourceRecipe R>
    typename R::Ref make_resource(std::shared_ptr<impl::LogicalDeviceImpl> device, const typename R::Request& request);

    // 次のslotに実体を構築する。構築と初期化の失敗はslotを未構築へ戻して再送出する。
    template<ResourceRecipe R>
    std::expected<SlotKey<typename R::Impl>, LifetimeError> emplace_resource(ArenaBuilder& builder, std::size_t index, const typename R::Request& request);

    // 動的な参照。keyの型とoffsetが構築済みのslotと一致しなければ空を返す。
    template<class Ref, class T>
    Ref resource_ref(const PublishedArena& arena, SlotKey<T> key);
    // 静的な参照。Block::atで借用した実体と、arena全体の所有を組にする。
    template<class Ref, class T>
    Ref resource_ref(const PublishedArena& arena, T& borrowed);

    // 寿命が揃う同種の資源を要求の順に一つのarenaへ置く。戻り値は全て同じ所有単位を共有する。
    template<ResourceRecipe R>
    std::vector<typename R::Ref> place_resources(std::shared_ptr<impl::LogicalDeviceImpl> device, std::span<const typename R::Request> requests);

    template<ResourceRecipe R>
    typename R::Ref make_resource(std::shared_ptr<impl::LogicalDeviceImpl> device, const typename R::Request& request) {
        if (!device || !device->device)
            throw std::invalid_argument("Resource requires a device");
        R::Validate(request);
        auto placed = make_direct<typename R::Impl, R>(impl::ResourceHeader{std::move(device)}, request);
        return typename R::Ref(*placed.value, std::move(placed.owner));
    }

    template<ResourceRecipe R>
    std::expected<SlotKey<typename R::Impl>, LifetimeError> emplace_resource(ArenaBuilder& builder, std::size_t index, const typename R::Request& request) {
        R::Validate(request);
        return builder.emplace<typename R::Impl, R>(index, request);
    }

    template<class Ref, class T>
    Ref resource_ref(const PublishedArena& arena, SlotKey<T> key) {
        auto* value = arena.find(key);
        return value ? Ref(*value, arena.owner()) : Ref{};
    }

    template<class Ref, class T>
    Ref resource_ref(const PublishedArena& arena, T& borrowed) {
        return Ref(borrowed, arena.owner());
    }

    template<ResourceRecipe R>
    std::vector<typename R::Ref> place_resources(std::shared_ptr<impl::LogicalDeviceImpl> device, std::span<const typename R::Request> requests) {
        using Impl = typename R::Impl;
        if (requests.empty())
            return {};
        const std::vector<storage::Footprint> elements(requests.size(), storage::footprint_of<Impl>());
        std::vector<storage::Slot> slots(requests.size());
        if (!storage::plan_layout(elements, slots))
            throw std::length_error("Resource arena layout overflow");
        auto builder = ArenaBuilder::Create(std::move(device), slots);
        if (!builder)
            throw std::length_error("Resource arena reservation failed");
        for (std::size_t index = 0; index < requests.size(); ++index)
            if (!emplace_resource<R>(*builder, index, requests[index]))
                throw std::logic_error("Resource arena construction order");
        auto arena = std::move(*builder).publish();
        if (!arena)
            throw std::logic_error("Resource arena publication failed");
        // 公開時に計画を一度だけ照合し、各実体はoffsetから直接借用する。
        const auto block = arena->block(slots);
        if (!block)
            throw std::logic_error("Resource arena plan mismatch");
        std::vector<typename R::Ref> result;
        result.reserve(slots.size());
        for (const storage::Slot& slot : slots)
            result.push_back(resource_ref<typename R::Ref>(*arena, block->at<Impl>(slot.offset)));
        return result;
    }
} // namespace VSL_NAMESPACE::lifetime
