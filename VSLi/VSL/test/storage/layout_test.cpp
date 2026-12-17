#include <gtest/gtest.h>
#include "VSL/storage/aligned_region.hpp"
#include "VSL/storage/layout.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <utility>
#include <vector>

namespace {
    using vsl::storage::AlignedRegion;
    using vsl::storage::align_up;
    using vsl::storage::Footprint;
    using vsl::storage::footprint_of;
    using vsl::storage::LayoutError;
    using vsl::storage::LayoutPlanner;

    template<typename Region>
    concept BytesCallable = requires(Region&& region) { std::forward<Region>(region).bytes(); };

    static_assert(BytesCallable<AlignedRegion&>);
    static_assert(BytesCallable<const AlignedRegion&>);
    static_assert(!BytesCallable<AlignedRegion>);
    static_assert(!BytesCallable<const AlignedRegion>);
    using vsl::storage::plan_layout;
    using vsl::storage::Slot;
    using vsl::storage::validate_region;
    using vsl::storage::validate_slots;

    struct alignas(64) Wide {
        std::array<std::byte, 64> data;
    };

    constexpr std::size_t MAX = std::numeric_limits<std::size_t>::max();
    constexpr std::array<Footprint, 4> ELEMENTS{footprint_of<char>(), footprint_of<Wide>(), footprint_of<int>(), footprint_of<int>()};
    constexpr auto STATIC_LAYOUT = plan_layout(ELEMENTS);

    template<class Value>
    constexpr bool fails_with(const std::expected<Value, LayoutError>& result, LayoutError error);
    constexpr std::expected<Slot, LayoutError> place_after(Footprint first, std::size_t count, Footprint second);
    constexpr std::expected<Footprint, LayoutError> finish_after(std::size_t filler);

    template<class Value>
    constexpr bool fails_with(const std::expected<Value, LayoutError>& result, LayoutError error) {
        return !result.has_value() && result.error() == error;
    }

    constexpr std::expected<Slot, LayoutError> place_after(Footprint first, std::size_t count, Footprint second) {
        LayoutPlanner planner;
        if (const auto placed = planner.place(first, count); !placed)
            return placed;
        return planner.place(second);
    }

    constexpr std::expected<Footprint, LayoutError> finish_after(std::size_t filler) {
        LayoutPlanner planner;
        (void)planner.place({8, 8});
        (void)planner.place({1, 1}, filler);
        return planner.finish();
    }

    // 静的計画: char(0) → Wide(64) → int → int、全体はWideの64へ切り上げる。
    static_assert(STATIC_LAYOUT.has_value());
    static_assert(STATIC_LAYOUT->slots[0] == Slot{0, 1, 1});
    static_assert(STATIC_LAYOUT->slots[1] == Slot{64, 64, 64});
    static_assert(STATIC_LAYOUT->slots[2] == Slot{128, sizeof(int), alignof(int)});
    static_assert(STATIC_LAYOUT->slots[3] == Slot{128 + sizeof(int), sizeof(int), alignof(int)});
    static_assert(STATIC_LAYOUT->footprint == Footprint{192, 64});
    static_assert(validate_slots(STATIC_LAYOUT->slots, STATIC_LAYOUT->footprint.size).has_value());

    // 空計画は大きさ0・alignment 1。
    static_assert(plan_layout(std::array<Footprint, 0>{})->footprint == Footprint{0, 1});

    // 入力不正と各overflowは静的にも同じ算術で検出する。
    static_assert(fails_with(plan_layout(std::array{Footprint{4, 3}}), LayoutError::INVALID_ALIGNMENT));
    static_assert(fails_with(plan_layout(std::array{Footprint{4, 0}}), LayoutError::INVALID_ALIGNMENT));
    static_assert(fails_with(plan_layout(std::array{Footprint{3, 4}}), LayoutError::INVALID_SIZE));
    static_assert(fails_with(LayoutPlanner{}.place({8, 8}, MAX / 8 + 1), LayoutError::COUNT_OVERFLOW));
    static_assert(fails_with(place_after({1, 1}, MAX - 2, {8, 8}), LayoutError::ROUNDING_OVERFLOW));
    static_assert(fails_with(place_after({1, 1}, MAX, {1, 1}), LayoutError::ADDITION_OVERFLOW));
    static_assert(fails_with(finish_after(MAX - 10), LayoutError::ROUNDING_OVERFLOW));
    static_assert(fails_with(align_up(MAX, 2), LayoutError::ROUNDING_OVERFLOW));
    static_assert(align_up(MAX - 1, 2) == MAX - 1);

    TEST(StorageLayout, RuntimePlanMatchesStaticPlan) {
        // 実行時の値から計画しても、静的計画と同じ結果になる。
        const std::vector<Footprint> elements(ELEMENTS.begin(), ELEMENTS.end());
        std::vector<Slot> slots(elements.size());
        const auto footprint = plan_layout(elements, slots);
        ASSERT_TRUE(footprint.has_value());
        EXPECT_EQ(*footprint, STATIC_LAYOUT->footprint);
        for (std::size_t i = 0; i < slots.size(); ++i)
            EXPECT_EQ(slots[i], STATIC_LAYOUT->slots[i]) << i;
    }

    TEST(StorageLayout, RuntimePlannerDetectsInvalidInputAndOverflow) {
        std::size_t count = MAX / 8 + 1;
        LayoutPlanner planner;
        EXPECT_TRUE(fails_with(planner.place({8, 6}), LayoutError::INVALID_ALIGNMENT));
        EXPECT_TRUE(fails_with(planner.place({6, 4}), LayoutError::INVALID_SIZE));
        EXPECT_TRUE(fails_with(planner.place({8, 8}, count), LayoutError::COUNT_OVERFLOW));
        // 失敗したplaceは状態を変えないため、次の配置は先頭から始まる。
        const auto first = planner.place({4, 4}, 3);
        ASSERT_TRUE(first.has_value());
        EXPECT_EQ(*first, (Slot{0, 12, 4}));
        const auto second = planner.place({16, 16});
        ASSERT_TRUE(second.has_value());
        EXPECT_EQ(*second, (Slot{16, 16, 16}));
        EXPECT_EQ(planner.finish(), (Footprint{32, 16}));
        EXPECT_TRUE(fails_with(place_after({1, 1}, MAX - 2, {8, 8}), LayoutError::ROUNDING_OVERFLOW));
        EXPECT_TRUE(fails_with(place_after({1, 1}, MAX, {1, 1}), LayoutError::ADDITION_OVERFLOW));
    }

    TEST(StorageLayout, RuntimePlanRejectsSlotCountMismatch) {
        std::vector<Slot> slots(ELEMENTS.size() - 1);
        EXPECT_TRUE(fails_with(plan_layout(ELEMENTS, slots), LayoutError::SLOT_COUNT_MISMATCH));
    }

    TEST(StorageLayout, ValidateSlotsRejectsInvalidOffsetsAndRanges) {
        EXPECT_TRUE(validate_slots({}, 0).has_value());
        const std::array overlapping{Slot{0, 8, 4}, Slot{4, 4, 4}};
        EXPECT_TRUE(fails_with(validate_slots(overlapping, 16), LayoutError::OVERLAP));
        const std::array duplicated{Slot{0, 8, 8}, Slot{0, 8, 8}};
        EXPECT_TRUE(fails_with(validate_slots(duplicated, 16), LayoutError::OVERLAP));
        const std::array descending{Slot{8, 8, 8}, Slot{0, 8, 8}};
        EXPECT_TRUE(fails_with(validate_slots(descending, 16), LayoutError::OVERLAP));
        const std::array misaligned{Slot{2, 4, 4}};
        EXPECT_TRUE(fails_with(validate_slots(misaligned, 16), LayoutError::MISALIGNED_OFFSET));
        const std::array invalid_alignment{Slot{0, 4, 3}};
        EXPECT_TRUE(fails_with(validate_slots(invalid_alignment, 16), LayoutError::INVALID_ALIGNMENT));
        const std::array beyond{Slot{8, 16, 8}};
        EXPECT_TRUE(fails_with(validate_slots(beyond, 16), LayoutError::CAPACITY_EXCEEDED));
        const std::array wrapping{Slot{MAX, 2, 1}};
        EXPECT_TRUE(fails_with(validate_slots(wrapping, MAX), LayoutError::ADDITION_OVERFLOW));
        // 隣接と大きさ0のslotは重なりではない。
        const std::array adjacent{Slot{0, 8, 8}, Slot{8, 0, 8}, Slot{8, 8, 8}};
        EXPECT_TRUE(validate_slots(adjacent, 16).has_value());
    }

    TEST(StorageRegion, AllocatesWithRequestedAlignment) {
        for (const std::size_t alignment : {std::size_t{1}, std::size_t{64}, std::size_t{4096}}) {
            auto region = AlignedRegion::Allocate({alignment * 2, alignment});
            ASSERT_TRUE(region.has_value());
            EXPECT_EQ(region->bytes().size(), alignment * 2);
            EXPECT_EQ(region->alignment(), alignment);
            EXPECT_EQ(reinterpret_cast<std::uintptr_t>(region->bytes().data()) % alignment, 0u);
        }
    }

    TEST(StorageRegion, EmptyRegionDoesNotAllocate) {
        auto region = AlignedRegion::Allocate({0, 16});
        ASSERT_TRUE(region.has_value());
        EXPECT_EQ(region->alignment(), 16u);
        EXPECT_EQ(region->bytes().data(), nullptr);
        EXPECT_TRUE(region->bytes().empty());
        EXPECT_TRUE(validate_region(region->bytes(), {}).has_value());
    }

    TEST(StorageRegion, RejectsInvalidAlignment) {
        EXPECT_TRUE(fails_with(AlignedRegion::Allocate({16, 3}), LayoutError::INVALID_ALIGNMENT));
        EXPECT_TRUE(fails_with(AlignedRegion::Allocate({16, 0}), LayoutError::INVALID_ALIGNMENT));
    }

    TEST(StorageRegion, MoveKeepsAddressAndEmptiesSource) {
        auto region = AlignedRegion::Allocate(STATIC_LAYOUT->footprint);
        ASSERT_TRUE(region.has_value());
        std::byte* data = region->bytes().data();
        AlignedRegion moved(std::move(*region));
        EXPECT_EQ(moved.bytes().data(), data);
        EXPECT_TRUE(region->bytes().empty());
        AlignedRegion assigned;
        assigned = std::move(moved);
        EXPECT_EQ(assigned.bytes().data(), data);
        EXPECT_TRUE(moved.bytes().empty());
    }

    TEST(StorageRegion, ValidateRegionChecksCapacityAndActualAddress) {
        auto region = AlignedRegion::Allocate(STATIC_LAYOUT->footprint);
        ASSERT_TRUE(region.has_value());
        EXPECT_TRUE(validate_region(region->bytes(), STATIC_LAYOUT->slots).has_value());
        // 容量不足: 計画より小さい実領域。
        EXPECT_TRUE(fails_with(validate_region(region->bytes().first(128), STATIC_LAYOUT->slots), LayoutError::CAPACITY_EXCEEDED));
        // 先頭がずれた実領域では、offsetが正しくても実アドレスの整列が崩れる。
        const std::array slots{Slot{0, 8, 8}};
        EXPECT_TRUE(fails_with(validate_region(region->bytes().subspan(1), slots), LayoutError::MISALIGNED_REGION));
    }
} // namespace
