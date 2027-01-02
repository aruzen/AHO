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
    // 生成入力Inputを検査できるrecipe。Implは実体、Refは解決済みの参照。Inputは同じ値でImplを構築できること。
    // Validateは不正な入力に例外を送出し、値を返さない。実体の構築より前に呼ぶ。入力の型をrecipeへ登録する必要はない。
    template<class R, class Input>
    concept ResourceRecipe = Recipe<R, typename R::Impl, impl::LogicalDeviceImpl> &&
                             std::constructible_from<typename R::Impl, const Input&> &&
                             requires(const Input& input) {
                                 { R::Validate(input) } -> std::same_as<void>;
                             };

    // 親Deviceを持つheaderと実体1つを1回の確保で作る。
    template<class R, class Input>
    requires ResourceRecipe<R, Input>
    typename R::Ref make_resource(std::shared_ptr<impl::LogicalDeviceImpl> device, const Input& input);

    // 次のslotに実体を構築する。構築と初期化の失敗はslotを未構築へ戻して再送出する。
    template<class R, class Input>
    requires ResourceRecipe<R, Input>
    std::expected<SlotKey<typename R::Impl>, LifetimeError> emplace_resource(ArenaBuilder& builder, std::size_t index, const Input& input);

    // 所有参照は同一arenaから実体とownerを取得する。別の領域で借用した実体を受け取らない。
    template<class Ref, class T>
    Ref resource_ref(const PublishedArena& arena, SlotKey<T> key);

    // 寿命が揃う同種の資源を入力の順に一つのarenaへ置く。戻り値は全て同じ所有単位を共有する。
    template<class R, class Input>
    requires ResourceRecipe<R, Input>
    std::vector<typename R::Ref> place_resources(std::shared_ptr<impl::LogicalDeviceImpl> device, std::span<const Input> inputs);

    template<class R, class Input>
    requires ResourceRecipe<R, Input>
    typename R::Ref make_resource(std::shared_ptr<impl::LogicalDeviceImpl> device, const Input& input) {
        if (!device || !device->device)
            throw std::invalid_argument("Resource requires a device");
        R::Validate(input);
        auto placed = make_direct<typename R::Impl, R>(impl::ResourceHeader{std::move(device)}, input);
        return typename R::Ref(*placed.value, std::move(placed.owner));
    }

    template<class R, class Input>
    requires ResourceRecipe<R, Input>
    std::expected<SlotKey<typename R::Impl>, LifetimeError> emplace_resource(ArenaBuilder& builder, std::size_t index, const Input& input) {
        R::Validate(input);
        return builder.emplace<typename R::Impl, R>(index, input);
    }

    template<class Ref, class T>
    Ref resource_ref(const PublishedArena& arena, SlotKey<T> key) {
        auto* value = arena.find(key);
        return value ? Ref(*value, arena.owner()) : Ref{};
    }

    template<class R, class Input>
    requires ResourceRecipe<R, Input>
    std::vector<typename R::Ref> place_resources(std::shared_ptr<impl::LogicalDeviceImpl> device, std::span<const Input> inputs) {
        using Impl = typename R::Impl;
        if (inputs.empty())
            return {};
        storage::LayoutPlanner planner;
        std::vector<storage::Slot> slots;
        slots.reserve(inputs.size());
        for (std::size_t index = 0; index < inputs.size(); ++index) {
            const auto slot = planner.place(storage::footprint_of<Impl>());
            if (!slot)
                throw std::length_error("Resource arena layout overflow");
            slots.push_back(*slot);
        }
        auto builder = ArenaBuilder::Create(std::move(device), slots);
        if (!builder)
            throw std::length_error("Resource arena reservation failed");
        for (std::size_t index = 0; index < inputs.size(); ++index)
            if (!emplace_resource<R>(*builder, index, inputs[index]))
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
        const auto owner = arena->owner();
        for (const storage::Slot& slot : slots)
            result.emplace_back(block->at<Impl>(slot.offset), owner);
        return result;
    }
} // namespace VSL_NAMESPACE::lifetime
