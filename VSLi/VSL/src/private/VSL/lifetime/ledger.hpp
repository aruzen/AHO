#pragma once
#include <VSL/define.hpp>
#include "VSL/lifetime/placement.hpp"
#include "VSL/storage/aligned_region.hpp"
#include "VSL/storage/layout.hpp"

#include <algorithm>
#include <cstddef>
#include <exception>
#include <expected>
#include <memory>
#include <new>
#include <span>
#include <utility>
#include <vector>

// 検証済みslotの計画順の構築・commitまでの巻き戻し・確定後の逆順破棄を行う複数slotのarena。
// 1 slotごとの構築・部分初期化の巻き戻し・破棄はplacement.hppの型共通処理を使い、
// Ledgerはその破棄関数を既存の破棄記録へ型消去して保持するだけにする。
// 単独の指定領域はLedgerを使わず、placement.hppの処理をローカルの型情報で直接呼ぶ。
namespace VSL_NAMESPACE::lifetime {
    class Ledger;

    // Ledger::emplaceが型Tの構築に成功した時に発行する、型・index・offsetの組。
    // 特定のLedgerや構築の世代を所有しない。findは呼び出し先のLedgerで、indexが構築済みの区間にあり、
    // そのslotのoffsetが一致し、現在Tが構築されている場合だけ実体を返す。したがって同じ計画の
    // 別ブロックや、巻き戻し後に同じindexへ再びTを構築した後も同じkeyで参照できる。
    // 未構築・巻き戻し済み・別の型・別のoffsetではnullptrになり、前提なしで安全に呼べる。
    template<class T>
    class SlotKey {
    public:
        std::size_t index() const noexcept { return _index; }
        std::size_t offset() const noexcept { return _offset; }

    private:
        friend class Ledger;
        SlotKey(std::size_t index, std::size_t offset) noexcept : _index(index), _offset(offset) {}

        std::size_t _index;
        std::size_t _offset;
    };

    // Ledger::blockで検証済みの確定ブロック。表を探さず、先頭アドレス + offsetで直接借用する。
    // 元のLedgerの破棄まで有効。
    class Block {
    public:
        // 前提: offsetは検証に渡した計画のslotのoffset(constexpr計画由来でよい)で、
        // そのslotにTを構築済みであること。検査は行わない。
        template<class T>
        T& at(std::size_t offset) const noexcept {
            return *std::launder(reinterpret_cast<T*>(_base + offset));
        }

    private:
        friend class Ledger;
        explicit Block(std::byte* base) noexcept : _base(base) {}

        std::byte* _base;
    };

    namespace detail {
        // 破棄に必要な管理データ。Reservationが構築前にslot数分を確保し、以後は再確保しない。
        struct Record {
            storage::Slot slot;
            DestroyFunction destroy = nullptr;
            void* context = nullptr;
            const void* type = nullptr;
        };

        class BusyScope {
        public:
            explicit BusyScope(bool& busy) noexcept : _busy(busy) { _busy = true; }
            BusyScope(const BusyScope&) = delete;
            BusyScope& operator=(const BusyScope&) = delete;
            ~BusyScope() { _busy = false; }

        private:
            bool& _busy;
        };

        // 型ごとに一意なアドレスを得るための変数。constにしないのは、同一内容のread-onlyデータを
        // 統合するリンカー最適化でアドレスが共有されるのを避けるため。
        template<class T>
        inline char TYPE_TAG = 0;
    } // namespace detail

    // 計画の検証結果と、破棄用の管理領域。Borrow/Ownだけが作成し、作成時に
    // storage::validate_regionで範囲・整列・計画順・重なりを検証する。不正な計画はLedgerへ渡らない。
    class Reservation {
    public:
        // bytesは借用する。Reservationから作ったLedgerより長く生存させる。
        // 契約: Ledgerの生存中、呼び出し側はbytesの範囲で他の構築・破棄・再利用を行わず、
        // その範囲への排他的な構築権をLedgerへ渡す。Ledgerはこれを検査できない。
        static std::expected<Reservation, storage::LayoutError> Borrow(std::span<std::byte> bytes, std::span<const storage::Slot> slots);
        // regionを所有する。Ledgerは全slotを破棄した後にregionを返却する。検証失敗時はregionも返却する。
        static std::expected<Reservation, storage::LayoutError> Own(storage::AlignedRegion region, std::span<const storage::Slot> slots);

        std::size_t size() const noexcept { return _records.size(); }

    private:
        friend class Ledger;
        Reservation(storage::AlignedRegion region, std::span<std::byte> bytes, std::span<const storage::Slot> slots);

        storage::AlignedRegion _region;
        std::span<std::byte> _bytes;
        std::vector<detail::Record> _records;
    };

    // 計画順の構築・commit・逆順破棄を行う型共通の手順。
    // 制約: slotはindex順にだけ構築する。構築済みの範囲が常に先頭からの連続区間になるため、
    // slotごとの状態を持たず個数だけで管理し、破棄はその逆順になる。
    // 構築・初期化・破棄の処理中の再入はBUSYで拒否するため、同じslotを二重に構築しない。
    // 移動不可。外部へ強い所有を渡す場合は後段のfacadeがLedger自体を所有して共有する。
    // 借用の入口(find/block)は左辺値のLedgerからだけ呼べ、一時Ledgerからの借用は拒否する。
    class Ledger {
    public:
        explicit Ledger(Reservation reservation) noexcept;
        Ledger(const Ledger&) = delete;
        Ledger& operator=(const Ledger&) = delete;
        // commitの有無によらず、構築済みのslotを逆順に破棄する。破棄は動的確保を行わない。
        ~Ledger();

        // 次のslot(index == constructed())へTを構築する。ユーザーの例外はslotを未構築へ戻して再送出する。
        template<class T, class... Args>
        std::expected<SlotKey<T>, LifetimeError> emplace(std::size_t index, Args&&... args);
        // 構築後にR::Initializeを呼び、破棄時はR::Finalizeの後にデストラクタを呼ぶ。
        // contextはアドレスだけを借用する。そのslotの破棄までcontextを生存させる。
        template<class T, class R, class Context, class... Args>
        requires Recipe<R, T, Context>
        std::expected<SlotKey<T>, LifetimeError> emplace_with(std::size_t index, Context& context, Args&&... args);

        // 全slotの構築後に確定する。以後は構築も巻き戻しもできず、実体はLedgerの破棄まで移動しない。
        std::expected<void, LifetimeError> commit() noexcept;
        // commit前の構築済みslotを逆順に破棄する。成功後は同じ計画で再度index 0から構築できる。
        std::expected<void, LifetimeError> rollback() noexcept;

        // keyのslotにTが構築済みならそのアドレス、それ以外はnullptr(条件はSlotKeyを参照)。
        // Ledgerのconstは配置の管理だけを保護し、slotの実体へは伝播しない。
        template<class T>
        T* find(SlotKey<T> key) const& noexcept;
        template<class T>
        T* find(SlotKey<T> key) const&& = delete;
        // commit済みで、planがこのLedgerの計画と一致すれば直接参照用のBlockを返す。
        // 検証はここで一度だけ行い、以後の参照はBlock::atでbase + offsetを使う。
        std::expected<Block, LifetimeError> block(std::span<const storage::Slot> plan) const& noexcept;
        std::expected<Block, LifetimeError> block(std::span<const storage::Slot> plan) const&& = delete;

        std::size_t size() const noexcept { return _reservation._records.size(); }
        std::size_t constructed() const noexcept { return _constructed; }
        bool committed() const noexcept { return _committed; }

    private:
        std::expected<std::byte*, LifetimeError> check_emplace(std::size_t index, storage::Footprint footprint) const noexcept;
        template<class T>
        SlotKey<T> record(std::size_t index, detail::DestroyFunction destroy, void* context) noexcept;
        void destroy_constructed() noexcept;

        Reservation _reservation;
        std::size_t _constructed = 0;
        bool _committed = false;
        bool _busy = false;
    };

    inline std::expected<Reservation, storage::LayoutError> Reservation::Borrow(std::span<std::byte> bytes, std::span<const storage::Slot> slots) {
        if (const auto valid = storage::validate_region(bytes, slots); !valid)
            return std::unexpected(valid.error());
        return Reservation(storage::AlignedRegion{}, bytes, slots);
    }

    inline std::expected<Reservation, storage::LayoutError> Reservation::Own(storage::AlignedRegion region, std::span<const storage::Slot> slots) {
        const auto bytes = region.bytes();
        if (const auto valid = storage::validate_region(bytes, slots); !valid)
            return std::unexpected(valid.error());
        return Reservation(std::move(region), bytes, slots);
    }

    inline Reservation::Reservation(storage::AlignedRegion region, std::span<std::byte> bytes, std::span<const storage::Slot> slots) : _region(std::move(region)), _bytes(bytes) {
        _records.reserve(slots.size());
        for (const storage::Slot& slot : slots)
            _records.push_back({.slot = slot});
    }

    inline Ledger::Ledger(Reservation reservation) noexcept : _reservation(std::move(reservation)) {}

    inline Ledger::~Ledger() {
        // 自身のコールバック内からの破棄は、呼び出し元がまだ実体と管理データを使っているため続行できない。
        if (_busy)
            std::terminate();
        destroy_constructed();
    }

    template<class T, class... Args>
    std::expected<SlotKey<T>, LifetimeError> Ledger::emplace(std::size_t index, Args&&... args) {
        const auto address = check_emplace(index, storage::footprint_of<T>());
        if (!address)
            return std::unexpected(address.error());
        const detail::BusyScope busy(_busy);
        construct<T>(*address, std::forward<Args>(args)...);
        return record<T>(index, &detail::erased_destroy<T>, nullptr);
    }

    template<class T, class R, class Context, class... Args>
    requires Recipe<R, T, Context>
    std::expected<SlotKey<T>, LifetimeError> Ledger::emplace_with(std::size_t index, Context& context, Args&&... args) {
        const auto address = check_emplace(index, storage::footprint_of<T>());
        if (!address)
            return std::unexpected(address.error());
        const detail::BusyScope busy(_busy);
        construct_with<T, R>(*address, context, std::forward<Args>(args)...);
        void* pointer = const_cast<void*>(static_cast<const void*>(std::addressof(context)));
        return record<T>(index, &detail::erased_destroy_with<T, R, Context>, pointer);
    }

    inline std::expected<void, LifetimeError> Ledger::commit() noexcept {
        if (_busy)
            return std::unexpected(LifetimeError::BUSY);
        if (_committed)
            return std::unexpected(LifetimeError::COMMITTED);
        if (_constructed != size())
            return std::unexpected(LifetimeError::INCOMPLETE);
        _committed = true;
        return {};
    }

    inline std::expected<void, LifetimeError> Ledger::rollback() noexcept {
        if (_busy)
            return std::unexpected(LifetimeError::BUSY);
        if (_committed)
            return std::unexpected(LifetimeError::COMMITTED);
        destroy_constructed();
        return {};
    }

    template<class T>
    T* Ledger::find(SlotKey<T> key) const& noexcept {
        if (key._index >= _constructed)
            return nullptr;
        const detail::Record& record = _reservation._records[key._index];
        if (record.type != &detail::TYPE_TAG<T> || record.slot.offset != key._offset)
            return nullptr;
        return std::launder(reinterpret_cast<T*>(_reservation._bytes.data() + record.slot.offset));
    }

    inline std::expected<Block, LifetimeError> Ledger::block(std::span<const storage::Slot> plan) const& noexcept {
        if (_busy)
            return std::unexpected(LifetimeError::BUSY);
        if (!_committed)
            return std::unexpected(LifetimeError::NOT_COMMITTED);
        const auto same = [](const detail::Record& record, const storage::Slot& slot) { return record.slot == slot; };
        if (!std::ranges::equal(_reservation._records, plan, same))
            return std::unexpected(LifetimeError::PLAN_MISMATCH);
        return Block(_reservation._bytes.data());
    }

    inline std::expected<std::byte*, LifetimeError> Ledger::check_emplace(std::size_t index, storage::Footprint footprint) const noexcept {
        if (_busy)
            return std::unexpected(LifetimeError::BUSY);
        if (_committed)
            return std::unexpected(LifetimeError::COMMITTED);
        if (index >= size())
            return std::unexpected(LifetimeError::INDEX_OUT_OF_RANGE);
        if (index < _constructed)
            return std::unexpected(LifetimeError::ALREADY_CONSTRUCTED);
        if (index > _constructed)
            return std::unexpected(LifetimeError::OUT_OF_ORDER);
        const storage::Slot& slot = _reservation._records[index].slot;
        if (footprint.size > slot.size)
            return std::unexpected(LifetimeError::SLOT_TOO_SMALL);
        if (footprint.alignment > slot.alignment)
            return std::unexpected(LifetimeError::MISALIGNED_SLOT);
        return _reservation._bytes.data() + slot.offset;
    }

    template<class T>
    SlotKey<T> Ledger::record(std::size_t index, detail::DestroyFunction destroy, void* context) noexcept {
        detail::Record& record = _reservation._records[index];
        record.destroy = destroy;
        record.context = context;
        record.type = &detail::TYPE_TAG<T>;
        ++_constructed;
        return SlotKey<T>(index, record.slot.offset);
    }

    inline void Ledger::destroy_constructed() noexcept {
        const detail::BusyScope busy(_busy);
        // 破棄前に個数を減らすため、破棄中のslotはfindから見えず、再入しても二重に破棄しない。
        while (_constructed > 0) {
            detail::Record& record = _reservation._records[--_constructed];
            const detail::DestroyFunction destroy = std::exchange(record.destroy, nullptr);
            record.type = nullptr;
            destroy(_reservation._bytes.data() + record.slot.offset, std::exchange(record.context, nullptr));
        }
    }
} // namespace VSL_NAMESPACE::lifetime
