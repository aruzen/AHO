#include <gtest/gtest.h>
#include "VSL/lifetime/ledger.hpp"
#include "VSL/lifetime/placement.hpp"
#include "VSL/storage/aligned_region.hpp"
#include "VSL/storage/layout.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {
    using vsl::lifetime::Block;
    using vsl::lifetime::Ledger;
    using vsl::lifetime::LifetimeError;
    using vsl::lifetime::Reservation;
    using vsl::lifetime::SlotKey;
    using vsl::storage::AlignedRegion;
    using vsl::storage::Footprint;
    using vsl::storage::footprint_of;
    using vsl::storage::LayoutError;
    using vsl::storage::plan_layout;
    using vsl::storage::Slot;

    // 構築(+id)・finalize(1000+id)・C++の破棄(-id)の順序を記録する。
    // 破棄中の記録で再確保しないよう、容量を先に確保する。
    struct Journal {
        Journal() { events.reserve(64); }

        std::vector<int> events;
    };

    class Tracked {
    public:
        Tracked(Journal& journal, int id);
        Tracked(const Tracked&) = delete;
        Tracked& operator=(const Tracked&) = delete;
        ~Tracked();

        int id() const noexcept { return _id; }

    private:
        Journal& _journal;
        int _id;
    };

    struct alignas(64) Wide {
        explicit Wide(int initial) : value(initial) {}

        int value;
    };

    struct alignas(8) Aligned8 {
        std::uint32_t value;
    };

    // コンストラクタの途中で失敗する型。構築済みのメンバーは言語規則で破棄される。
    class Throwing {
    public:
        Throwing(Journal& journal, int id, bool fail);

    private:
        Tracked _tracked;
    };

    // Ledgerの外側が所有する親(後段のDeviceに相当)。fail_at番目の取得で失敗する。
    struct FakeDevice {
        int live = 0;
        int issued = 0;
        int fail_at = -1;
    };

    // 親から二つの資源を順に取得する型。取得・返却への接続はPairRecipeが外側から行う。
    // 二つ目の取得失敗時は一つ目だけを取得している。
    class PairResource {
    public:
        PairResource(Journal& journal, int id);

        void acquire_both(FakeDevice& device);
        void release_acquired(FakeDevice& device) noexcept;
        int first() const noexcept { return _first; }
        int second() const noexcept { return _second; }

    private:
        Journal& _journal;
        Tracked _tracked;
        int _first = 0;
        int _second = 0;
    };

    struct PairRecipe {
        static void Initialize(PairResource& value, FakeDevice& device) { value.acquire_both(device); }
        static void Finalize(PairResource& value, FakeDevice& device) noexcept { value.release_acquired(device); }
    };

    struct Observed {
        Observed() { errors.reserve(32); }

        std::vector<LifetimeError> errors;
        int successes = 0;
        std::size_t constructed_in_finalize = std::numeric_limits<std::size_t>::max();
    };

    // コンストラクタ・recipeのinitialize・finalizeのすべてから、自身のLedgerへ再入を試みる型。
    class Reentrant {
    public:
        Reentrant(Ledger& ledger, std::size_t index, Observed& observed);

        void reenter(Ledger& ledger) noexcept;

    private:
        std::size_t _index;
        Observed& _observed;
    };

    struct ReentrantRecipe {
        static void Initialize(Reentrant& value, Ledger& ledger) { value.reenter(ledger); }
        static void Finalize(Reentrant& value, Ledger& ledger) noexcept { value.reenter(ledger); }
    };

    // 借用の入口は一時Ledgerから呼べない。
    template<class T>
    concept FindableFromTemporary = requires(SlotKey<T> key) { std::declval<Ledger>().find(key); };
    template<class L>
    concept BlockFromTemporary = requires(std::span<const Slot> plan) { std::declval<L>().block(plan); };
    static_assert(!FindableFromTemporary<int>);
    static_assert(!BlockFromTemporary<Ledger>);

    template<class Value, class Error>
    bool fails_with(const std::expected<Value, Error>& result, Error error);
    template<std::size_t N>
    Reservation reserve(const std::array<Footprint, N>& elements);
    int acquire(FakeDevice& device);
    void release(FakeDevice& device, int handle) noexcept;
    template<class Value>
    void note(Observed& observed, const std::expected<Value, LifetimeError>& result) noexcept;
    void attempt_reentry(Ledger& ledger, std::size_t index, Observed& observed) noexcept;

    Tracked::Tracked(Journal& journal, int id) : _journal(journal), _id(id) {
        _journal.events.push_back(_id);
    }

    Tracked::~Tracked() {
        _journal.events.push_back(-_id);
    }

    Throwing::Throwing(Journal& journal, int id, bool fail) : _tracked(journal, id) {
        if (fail)
            throw std::runtime_error("constructor failed");
    }

    PairResource::PairResource(Journal& journal, int id) : _journal(journal), _tracked(journal, id) {}

    void PairResource::acquire_both(FakeDevice& device) {
        _first = acquire(device);
        _second = acquire(device);
    }

    void PairResource::release_acquired(FakeDevice& device) noexcept {
        _journal.events.push_back(1000 + _tracked.id());
        release(device, std::exchange(_second, 0));
        release(device, std::exchange(_first, 0));
    }

    Reentrant::Reentrant(Ledger& ledger, std::size_t index, Observed& observed) : _index(index), _observed(observed) {
        attempt_reentry(ledger, _index, _observed);
    }

    void Reentrant::reenter(Ledger& ledger) noexcept {
        _observed.constructed_in_finalize = ledger.constructed();
        attempt_reentry(ledger, _index, _observed);
    }

    template<class Value, class Error>
    bool fails_with(const std::expected<Value, Error>& result, Error error) {
        return !result.has_value() && result.error() == error;
    }

    template<std::size_t N>
    Reservation reserve(const std::array<Footprint, N>& elements) {
        const auto layout = plan_layout(elements).value();
        auto region = AlignedRegion::Allocate(layout.footprint).value();
        return Reservation::Own(std::move(region), layout.slots).value();
    }

    int acquire(FakeDevice& device) {
        if (device.issued == device.fail_at)
            throw std::runtime_error("acquire failed");
        ++device.live;
        return ++device.issued;
    }

    void release(FakeDevice& device, int handle) noexcept {
        if (handle != 0)
            --device.live;
    }

    template<class Value>
    void note(Observed& observed, const std::expected<Value, LifetimeError>& result) noexcept {
        if (result)
            ++observed.successes;
        else
            observed.errors.push_back(result.error());
    }

    void attempt_reentry(Ledger& ledger, std::size_t index, Observed& observed) noexcept {
        note(observed, ledger.emplace<int>(index, 1));
        note(observed, ledger.emplace<int>(index + 1, 2));
        note(observed, ledger.commit());
        note(observed, ledger.rollback());
    }

    TEST(LifetimeLedger, EmptyPlanCommitsWithoutConstruction) {
        Ledger ledger(reserve(std::array<Footprint, 0>{}));
        EXPECT_EQ(ledger.size(), 0u);
        EXPECT_TRUE(fails_with(ledger.emplace<int>(0, 1), LifetimeError::INDEX_OUT_OF_RANGE));
        EXPECT_TRUE(ledger.rollback().has_value());
        EXPECT_TRUE(ledger.commit().has_value());
        EXPECT_TRUE(ledger.committed());
    }

    TEST(LifetimeLedger, TwoSlotsOfSameTypeAreDistinctAndDirectlyAddressed) {
        Journal journal;
        {
            Ledger ledger(reserve(std::array{footprint_of<Tracked>(), footprint_of<Tracked>()}));
            const auto first = ledger.emplace<Tracked>(0, journal, 1);
            const auto second = ledger.emplace<Tracked>(1, journal, 2);
            ASSERT_TRUE(first && second);
            EXPECT_NE(first->offset(), second->offset());
            ASSERT_TRUE(ledger.commit());
            Tracked* a = ledger.find(*first);
            Tracked* b = ledger.find(*second);
            ASSERT_TRUE(a && b);
            EXPECT_EQ(a->id(), 1);
            EXPECT_EQ(b->id(), 2);
            // 実体間の距離が計画のoffset差と一致する。
            const auto distance = reinterpret_cast<std::byte*>(b) - reinterpret_cast<std::byte*>(a);
            EXPECT_EQ(distance, static_cast<std::ptrdiff_t>(second->offset() - first->offset()));
        }
        EXPECT_EQ(journal.events, (std::vector<int>{1, 2, -2, -1}));
    }

    TEST(LifetimeLedger, OverAlignedTypeInOwnedArena) {
        Ledger ledger(reserve(std::array{footprint_of<char>(), footprint_of<Wide>()}));
        ASSERT_TRUE(ledger.emplace<char>(0, 'x'));
        const auto wide = ledger.emplace<Wide>(1, 7);
        ASSERT_TRUE(wide);
        EXPECT_EQ(wide->offset(), 64u);
        ASSERT_TRUE(ledger.commit());
        ASSERT_NE(ledger.find(*wide), nullptr);
        EXPECT_EQ(reinterpret_cast<std::uintptr_t>(ledger.find(*wide)) % alignof(Wide), 0u);
        EXPECT_EQ(ledger.find(*wide)->value, 7);
    }

    TEST(LifetimeLedger, BlockBorrowsConstexprOffsetsAfterVerification) {
        static constexpr auto LAYOUT = plan_layout(std::array{footprint_of<char>(), footprint_of<Wide>()}).value();
        static constexpr std::size_t WIDE_OFFSET = LAYOUT.slots[1].offset;
        static_assert(WIDE_OFFSET == 64);
        Ledger ledger(Reservation::Own(AlignedRegion::Allocate(LAYOUT.footprint).value(), LAYOUT.slots).value());
        ASSERT_TRUE(ledger.emplace<char>(0, 'x'));
        const auto wide = ledger.emplace<Wide>(1, 7).value();
        EXPECT_TRUE(fails_with(ledger.block(LAYOUT.slots), LifetimeError::NOT_COMMITTED));
        ASSERT_TRUE(ledger.commit());
        const std::array moved{LAYOUT.slots[0], Slot{128, sizeof(Wide), alignof(Wide)}};
        EXPECT_TRUE(fails_with(ledger.block(moved), LifetimeError::PLAN_MISMATCH));
        EXPECT_TRUE(fails_with(ledger.block(std::span(LAYOUT.slots).first(1)), LifetimeError::PLAN_MISMATCH));
        const Block block = ledger.block(LAYOUT.slots).value();
        // keyを使わず、constexpr計画のoffsetだけでfindと同じ実体を借用する。
        EXPECT_EQ(&block.at<Wide>(WIDE_OFFSET), ledger.find(wide));
        EXPECT_EQ(block.at<Wide>(WIDE_OFFSET).value, 7);
        EXPECT_EQ(block.at<char>(LAYOUT.slots[0].offset), 'x');
    }

    TEST(LifetimeLedger, KeyIsNotBoundToBlockOrGeneration) {
        constexpr std::array plan{footprint_of<int>(), footprint_of<int>()};
        Ledger first(reserve(plan));
        Ledger second(reserve(plan));
        ASSERT_TRUE(first.emplace<int>(0, 1));
        const auto key = first.emplace<int>(1, 2).value();
        // 同じ計画の別ブロックでは、そのindexにintを構築するまで拒否し、構築後はそのブロックの実体を返す。
        EXPECT_EQ(second.find(key), nullptr);
        ASSERT_TRUE(second.emplace<int>(0, 3));
        ASSERT_TRUE(second.emplace<int>(1, 4));
        ASSERT_NE(second.find(key), nullptr);
        EXPECT_EQ(*second.find(key), 4);
        EXPECT_EQ(*first.find(key), 2);
        // 巻き戻し後は拒否し、同じindexへ再び構築すると新しい実体を返す。
        ASSERT_TRUE(first.rollback());
        EXPECT_EQ(first.find(key), nullptr);
        ASSERT_TRUE(first.emplace<int>(0, 5));
        EXPECT_EQ(first.find(key), nullptr);
        ASSERT_TRUE(first.emplace<int>(1, 6));
        EXPECT_EQ(*first.find(key), 6);
    }

    TEST(LifetimeLedger, RejectsDuplicateOutOfOrderAndOutOfRange) {
        Journal journal;
        Ledger ledger(reserve(std::array{footprint_of<Tracked>(), footprint_of<Tracked>()}));
        EXPECT_TRUE(fails_with(ledger.emplace<Tracked>(1, journal, 2), LifetimeError::OUT_OF_ORDER));
        ASSERT_TRUE(ledger.emplace<Tracked>(0, journal, 1));
        EXPECT_TRUE(fails_with(ledger.emplace<Tracked>(0, journal, 3), LifetimeError::ALREADY_CONSTRUCTED));
        EXPECT_TRUE(fails_with(ledger.emplace<Tracked>(2, journal, 4), LifetimeError::INDEX_OUT_OF_RANGE));
        EXPECT_TRUE(fails_with(ledger.commit(), LifetimeError::INCOMPLETE));
        // 拒否した要求ではコンストラクタを呼ばない。
        EXPECT_EQ(journal.events, (std::vector<int>{1}));
    }

    TEST(LifetimeLedger, RejectsTypesThatDoNotFitSlot) {
        alignas(8) std::array<std::byte, 16> buffer{};
        const std::array slots{Slot{0, 2, 2}, Slot{8, 8, 4}};
        Ledger ledger(Reservation::Borrow(buffer, slots).value());
        EXPECT_TRUE(fails_with(ledger.emplace<std::uint32_t>(0, 1u), LifetimeError::SLOT_TOO_SMALL));
        ASSERT_TRUE(ledger.emplace<std::uint16_t>(0, std::uint16_t{1}));
        EXPECT_TRUE(fails_with(ledger.emplace<Aligned8>(1, 1u), LifetimeError::MISALIGNED_SLOT));
        EXPECT_TRUE(ledger.emplace<std::uint32_t>(1, 2u));
    }

    TEST(LifetimeLedger, ReservationRejectsInvalidPlans) {
        alignas(16) std::array<std::byte, 32> buffer{};
        EXPECT_TRUE(fails_with(Reservation::Borrow(buffer, std::array{Slot{0, 8, 8}, Slot{4, 8, 4}}), LayoutError::OVERLAP));
        EXPECT_TRUE(fails_with(Reservation::Borrow(buffer, std::array{Slot{0, 8, 8}, Slot{0, 8, 8}}), LayoutError::OVERLAP));
        EXPECT_TRUE(fails_with(Reservation::Borrow(buffer, std::array{Slot{6, 4, 4}}), LayoutError::MISALIGNED_OFFSET));
        EXPECT_TRUE(fails_with(Reservation::Borrow(buffer, std::array{Slot{16, 32, 16}}), LayoutError::CAPACITY_EXCEEDED));
        const std::span<std::byte> shifted = std::span<std::byte>(buffer).subspan(1);
        EXPECT_TRUE(fails_with(Reservation::Borrow(shifted, std::array{Slot{0, 4, 4}}), LayoutError::MISALIGNED_REGION));
        auto small = AlignedRegion::Allocate({8, 8}).value();
        EXPECT_TRUE(fails_with(Reservation::Own(std::move(small), std::array{Slot{0, 16, 8}}), LayoutError::CAPACITY_EXCEEDED));
    }

    TEST(LifetimeLedger, FindRejectsUnconstructedAndStaleKeys) {
        static_assert(sizeof(Tracked) <= sizeof(Wide));
        Journal journal;
        Ledger ledger(reserve(std::array{footprint_of<Wide>()}));
        const auto tracked = ledger.emplace<Tracked>(0, journal, 1).value();
        EXPECT_NE(ledger.find(tracked), nullptr);
        ASSERT_TRUE(ledger.rollback());
        EXPECT_EQ(ledger.find(tracked), nullptr);
        const auto wide = ledger.emplace<Wide>(0, 9).value();
        // 同じslotでも別の型が構築されたため、古いkeyでは参照できない。
        EXPECT_EQ(ledger.find(tracked), nullptr);
        ASSERT_NE(ledger.find(wide), nullptr);
        EXPECT_EQ(ledger.find(wide)->value, 9);
    }

    TEST(LifetimeLedger, RollbackDestroysInReverseAndAllowsReuse) {
        Journal journal;
        {
            Ledger ledger(reserve(std::array{footprint_of<Tracked>(), footprint_of<Tracked>(), footprint_of<Tracked>()}));
            ASSERT_TRUE(ledger.emplace<Tracked>(0, journal, 1));
            ASSERT_TRUE(ledger.emplace<Tracked>(1, journal, 2));
            ASSERT_TRUE(ledger.rollback());
            EXPECT_EQ(ledger.constructed(), 0u);
            EXPECT_EQ(journal.events, (std::vector<int>{1, 2, -2, -1}));
            ASSERT_TRUE(ledger.emplace<Tracked>(0, journal, 3));
            ASSERT_TRUE(ledger.emplace<Tracked>(1, journal, 4));
            ASSERT_TRUE(ledger.emplace<Tracked>(2, journal, 5));
            ASSERT_TRUE(ledger.commit());
        }
        EXPECT_EQ(journal.events, (std::vector<int>{1, 2, -2, -1, 3, 4, 5, -5, -4, -3}));
    }

    TEST(LifetimeLedger, DestructorWithoutCommitRollsBackInReverse) {
        Journal journal;
        {
            Ledger ledger(reserve(std::array{footprint_of<Tracked>(), footprint_of<Tracked>(), footprint_of<Tracked>()}));
            ASSERT_TRUE(ledger.emplace<Tracked>(0, journal, 1));
            ASSERT_TRUE(ledger.emplace<Tracked>(1, journal, 2));
        }
        EXPECT_EQ(journal.events, (std::vector<int>{1, 2, -2, -1}));
    }

    TEST(LifetimeLedger, ConstructorFailureLeavesSlotReusable) {
        Journal journal;
        {
            Ledger ledger(reserve(std::array{footprint_of<Tracked>(), footprint_of<Throwing>()}));
            ASSERT_TRUE(ledger.emplace<Tracked>(0, journal, 1));
            EXPECT_THROW((void)ledger.emplace<Throwing>(1, journal, 2, true), std::runtime_error);
            EXPECT_EQ(ledger.constructed(), 1u);
            ASSERT_TRUE(ledger.emplace<Throwing>(1, journal, 3, false));
            ASSERT_TRUE(ledger.commit());
        }
        EXPECT_EQ(journal.events, (std::vector<int>{1, 2, -2, 3, -3, -1}));
    }

    TEST(LifetimeLedger, PartialInitializationReleasesAcquisitionAndObject) {
        Journal journal;
        FakeDevice device{.fail_at = 1};
        {
            Ledger ledger(reserve(std::array{footprint_of<Tracked>(), footprint_of<PairResource>()}));
            ASSERT_TRUE(ledger.emplace<Tracked>(0, journal, 1));
            EXPECT_THROW(((void)ledger.emplace_with<PairResource, PairRecipe>(1, device, journal, 2)), std::runtime_error);
            // 一つ目の取得はfinalizeで、C++実体はデストラクタで回収済み。
            EXPECT_EQ(device.issued, 1);
            EXPECT_EQ(device.live, 0);
            EXPECT_EQ(journal.events, (std::vector<int>{1, 2, 1002, -2}));
            EXPECT_EQ(ledger.constructed(), 1u);

            device.fail_at = -1;
            const auto key = ledger.emplace_with<PairResource, PairRecipe>(1, device, journal, 3);
            ASSERT_TRUE(key);
            EXPECT_EQ(device.live, 2);
            ASSERT_TRUE(ledger.commit());
            ASSERT_NE(ledger.find(*key), nullptr);
            EXPECT_NE(ledger.find(*key)->second(), 0);
        }
        // 確定後の破棄でも、外側から渡した親を使ってfinalize→デストラクタの順に逆順で回収する。
        EXPECT_EQ(device.live, 0);
        EXPECT_EQ(journal.events, (std::vector<int>{1, 2, 1002, -2, 3, 1003, -3, -1}));
    }

    TEST(LifetimePlacement, DirectRegionUsesSameRecipeWithoutLedger) {
        Journal journal;
        FakeDevice device{.fail_at = 1};
        alignas(PairResource) std::array<std::byte, sizeof(PairResource) + 1> buffer{};
        const std::span<std::byte> exact = std::span(buffer).first(sizeof(PairResource));
        EXPECT_TRUE(fails_with(vsl::lifetime::checked_address<PairResource>(exact.first(sizeof(PairResource) - 1)), LifetimeError::SLOT_TOO_SMALL));
        EXPECT_TRUE(fails_with(vsl::lifetime::checked_address<PairResource>(std::span(buffer).subspan(1)), LifetimeError::MISALIGNED_SLOT));
        std::byte* address = vsl::lifetime::checked_address<PairResource>(exact).value();

        // arenaと同じ部分初期化の巻き戻し: 一つ目の取得とC++実体を回収して再送出する。
        EXPECT_THROW(((void)vsl::lifetime::construct_with<PairResource, PairRecipe>(address, device, journal, 2)), std::runtime_error);
        EXPECT_EQ(device.live, 0);
        EXPECT_EQ(journal.events, (std::vector<int>{2, 1002, -2}));

        // 型とcontextは呼び出し側がローカルに保持し、破棄も同じ処理を直接呼ぶ。
        device.fail_at = -1;
        PairResource& value = vsl::lifetime::construct_with<PairResource, PairRecipe>(address, device, journal, 3);
        EXPECT_EQ(static_cast<void*>(&value), static_cast<void*>(buffer.data()));
        EXPECT_EQ(device.live, 2);
        vsl::lifetime::destroy_with<PairRecipe>(value, device);
        EXPECT_EQ(device.live, 0);

        Tracked& plain = vsl::lifetime::construct<Tracked>(address, journal, 4);
        vsl::lifetime::destroy(plain);
        EXPECT_EQ(journal.events, (std::vector<int>{2, 1002, -2, 3, 1003, -3, 4, -4}));
    }

    TEST(LifetimeLedger, CommittedLedgerRejectsMutation) {
        Journal journal;
        Ledger ledger(reserve(std::array{footprint_of<Tracked>()}));
        ASSERT_TRUE(ledger.emplace<Tracked>(0, journal, 1));
        ASSERT_TRUE(ledger.commit());
        EXPECT_TRUE(fails_with(ledger.commit(), LifetimeError::COMMITTED));
        EXPECT_TRUE(fails_with(ledger.rollback(), LifetimeError::COMMITTED));
        EXPECT_TRUE(fails_with(ledger.emplace<Tracked>(0, journal, 2), LifetimeError::COMMITTED));
        EXPECT_EQ(journal.events, (std::vector<int>{1}));
    }

    TEST(LifetimeLedger, ReentryIsRejectedDuringCallbacks) {
        const std::vector<LifetimeError> four_busy(4, LifetimeError::BUSY);
        Observed observed;
        {
            Ledger ledger(reserve(std::array{footprint_of<Reentrant>(), footprint_of<int>()}));
            // コンストラクタとinitializeからの再入(各4回)はすべて拒否され、slotは一度だけ構築される。
            ASSERT_TRUE((ledger.emplace_with<Reentrant, ReentrantRecipe>(0, ledger, ledger, 0, observed)));
            EXPECT_EQ(observed.errors, std::vector<LifetimeError>(8, LifetimeError::BUSY));
            EXPECT_EQ(ledger.constructed(), 1u);

            // 巻き戻し中のfinalizeからの再入も拒否され、破棄中のslotは構築済みに数えない。
            observed.errors.clear();
            ASSERT_TRUE(ledger.rollback());
            EXPECT_EQ(observed.errors, four_busy);
            EXPECT_EQ(observed.constructed_in_finalize, 0u);
            EXPECT_EQ(ledger.constructed(), 0u);

            // 再入後も状態は壊れず、同じ計画で再利用できる。
            ASSERT_TRUE((ledger.emplace_with<Reentrant, ReentrantRecipe>(0, ledger, ledger, 0, observed)));
            ASSERT_TRUE(ledger.emplace<int>(1, 7));
            ASSERT_TRUE(ledger.commit());
            observed.errors.clear();
            observed.constructed_in_finalize = std::numeric_limits<std::size_t>::max();
        }
        EXPECT_EQ(observed.errors, four_busy);
        EXPECT_EQ(observed.constructed_in_finalize, 0u);
        EXPECT_EQ(observed.successes, 0);
    }
} // namespace
