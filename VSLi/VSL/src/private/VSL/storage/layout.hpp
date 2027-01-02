#pragma once
#include <VSL/define.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <span>

// CPU上の配置計算。Vulkanのデバイスメモリとは独立し、型のsizeとalignmentだけから計画を求める。
// 静的計画(plan_layoutのstd::array版)も実行時計画(span版)も、同じLayoutPlanner::placeの算術を通る。
namespace VSL_NAMESPACE::storage {
    enum class LayoutError : std::uint8_t {
        INVALID_ALIGNMENT,   // alignmentが0または2の冪でない
        INVALID_SIZE,        // 要素のsizeがalignmentの倍数でない(配列のstrideにできない)
        COUNT_OVERFLOW,      // size * countがstd::size_tを超える
        ROUNDING_OVERFLOW,   // alignmentへの切り上げがstd::size_tを超える
        ADDITION_OVERFLOW,   // offset + sizeがstd::size_tを超える
        SLOT_COUNT_MISMATCH, // 要求と出力slotの個数が一致しない
        MISALIGNED_OFFSET,   // offsetがslotのalignmentの倍数でない
        OVERLAP,             // 前のslotと重なる、または計画順(offset昇順)に並んでいない
        CAPACITY_EXCEEDED,   // slotが実領域の容量を超える
        MISALIGNED_REGION,   // 実領域の先頭アドレスがslotのalignmentを満たさない
    };

    // 1要素の大きさと整列、または計画全体の大きさと整列。
    struct Footprint {
        std::size_t size = 0;
        std::size_t alignment = 1;

        friend constexpr bool operator==(const Footprint&, const Footprint&) = default;
    };

    // 領域先頭からの配置。alignmentはこのslotに置ける型の整列の上限を表す。
    struct Slot {
        std::size_t offset = 0;
        std::size_t size = 0;
        std::size_t alignment = 1;

        friend constexpr bool operator==(const Slot&, const Slot&) = default;
    };

    template<std::size_t N>
    struct FixedLayout {
        std::array<Slot, N> slots{};
        Footprint footprint{};

        friend constexpr bool operator==(const FixedLayout&, const FixedLayout&) = default;
    };

    // 末尾へ順にslotを追加する計画器。失敗したplaceは状態を変更しない。
    class LayoutPlanner {
    public:
        constexpr std::expected<Slot, LayoutError> place(Footprint element, std::size_t count = 1) noexcept;
        // 全体のsizeを最大alignmentの倍数へ切り上げた結果。確保にそのまま使える。
        constexpr std::expected<Footprint, LayoutError> finish() const noexcept;

    private:
        std::size_t _end = 0;
        std::size_t _alignment = 1;
    };

    template<class T>
    constexpr Footprint footprint_of() noexcept;
    constexpr bool is_valid_alignment(std::size_t alignment) noexcept;
    constexpr std::expected<std::size_t, LayoutError> checked_add(std::size_t lhs, std::size_t rhs) noexcept;
    constexpr std::expected<std::size_t, LayoutError> checked_multiply(std::size_t lhs, std::size_t rhs) noexcept;
    constexpr std::expected<std::size_t, LayoutError> align_up(std::size_t value, std::size_t alignment) noexcept;
    // elementsを順に1個ずつ配置する。失敗時のslotsの内容は未規定。
    constexpr std::expected<Footprint, LayoutError> plan_layout(std::span<const Footprint> elements, std::span<Slot> slots) noexcept;
    template<std::size_t N>
    constexpr std::expected<FixedLayout<N>, LayoutError> plan_layout(const std::array<Footprint, N>& elements) noexcept;
    // 計画順、整列、範囲を検査し、確保に必要な最小バイト数と最大alignmentを返す。
    constexpr std::expected<Footprint, LayoutError> required_region(std::span<const Slot> slots) noexcept;
    constexpr std::expected<void, LayoutError> validate_slots(std::span<const Slot> slots, std::size_t capacity) noexcept;

    template<class T>
    constexpr Footprint footprint_of() noexcept {
        return {sizeof(T), alignof(T)};
    }

    constexpr bool is_valid_alignment(std::size_t alignment) noexcept {
        return std::has_single_bit(alignment);
    }

    constexpr std::expected<std::size_t, LayoutError> checked_add(std::size_t lhs, std::size_t rhs) noexcept {
        if (lhs > std::numeric_limits<std::size_t>::max() - rhs)
            return std::unexpected(LayoutError::ADDITION_OVERFLOW);
        return lhs + rhs;
    }

    constexpr std::expected<std::size_t, LayoutError> checked_multiply(std::size_t lhs, std::size_t rhs) noexcept {
        if (rhs != 0 && lhs > std::numeric_limits<std::size_t>::max() / rhs)
            return std::unexpected(LayoutError::COUNT_OVERFLOW);
        return lhs * rhs;
    }

    constexpr std::expected<std::size_t, LayoutError> align_up(std::size_t value, std::size_t alignment) noexcept {
        if (!is_valid_alignment(alignment))
            return std::unexpected(LayoutError::INVALID_ALIGNMENT);
        const std::size_t mask = alignment - 1;
        if (value > std::numeric_limits<std::size_t>::max() - mask)
            return std::unexpected(LayoutError::ROUNDING_OVERFLOW);
        return (value + mask) & ~mask;
    }

    constexpr std::expected<Slot, LayoutError> LayoutPlanner::place(Footprint element, std::size_t count) noexcept {
        if (!is_valid_alignment(element.alignment))
            return std::unexpected(LayoutError::INVALID_ALIGNMENT);
        if (element.size % element.alignment != 0)
            return std::unexpected(LayoutError::INVALID_SIZE);
        const auto size = checked_multiply(element.size, count);
        if (!size)
            return std::unexpected(size.error());
        const auto offset = align_up(_end, element.alignment);
        if (!offset)
            return std::unexpected(offset.error());
        const auto end = checked_add(*offset, *size);
        if (!end)
            return std::unexpected(end.error());
        _end = *end;
        _alignment = std::max(_alignment, element.alignment);
        return Slot{*offset, *size, element.alignment};
    }

    constexpr std::expected<Footprint, LayoutError> LayoutPlanner::finish() const noexcept {
        const auto size = align_up(_end, _alignment);
        if (!size)
            return std::unexpected(size.error());
        return Footprint{*size, _alignment};
    }

    constexpr std::expected<Footprint, LayoutError> plan_layout(std::span<const Footprint> elements, std::span<Slot> slots) noexcept {
        if (elements.size() != slots.size())
            return std::unexpected(LayoutError::SLOT_COUNT_MISMATCH);
        LayoutPlanner planner;
        for (std::size_t i = 0; i < elements.size(); ++i) {
            const auto slot = planner.place(elements[i]);
            if (!slot)
                return std::unexpected(slot.error());
            slots[i] = *slot;
        }
        return planner.finish();
    }

    template<std::size_t N>
    constexpr std::expected<FixedLayout<N>, LayoutError> plan_layout(const std::array<Footprint, N>& elements) noexcept {
        FixedLayout<N> layout;
        const auto footprint = plan_layout(std::span<const Footprint>(elements), std::span<Slot>(layout.slots));
        if (!footprint)
            return std::unexpected(footprint.error());
        layout.footprint = *footprint;
        return layout;
    }

    constexpr std::expected<Footprint, LayoutError> required_region(std::span<const Slot> slots) noexcept {
        Footprint region;
        for (const Slot& slot : slots) {
            if (!is_valid_alignment(slot.alignment))
                return std::unexpected(LayoutError::INVALID_ALIGNMENT);
            if (slot.offset % slot.alignment != 0)
                return std::unexpected(LayoutError::MISALIGNED_OFFSET);
            const auto end = checked_add(slot.offset, slot.size);
            if (!end)
                return std::unexpected(end.error());
            if (slot.offset < region.size)
                return std::unexpected(LayoutError::OVERLAP);
            region.size = *end;
            region.alignment = std::max(region.alignment, slot.alignment);
        }
        return region;
    }

    constexpr std::expected<void, LayoutError> validate_slots(std::span<const Slot> slots, std::size_t capacity) noexcept {
        const auto region = required_region(slots);
        if (!region)
            return std::unexpected(region.error());
        if (region->size > capacity)
            return std::unexpected(LayoutError::CAPACITY_EXCEEDED);
        return {};
    }
} // namespace VSL_NAMESPACE::storage
