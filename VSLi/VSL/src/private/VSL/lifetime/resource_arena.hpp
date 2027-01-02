#pragma once
#include <VSL/define.hpp>
#include <VSL/vulkan/_pimpls.hpp>
#include "VSL/lifetime/ledger.hpp"

#include <cstddef>
#include <expected>
#include <memory>
#include <span>
#include <utility>

// 一つのDeviceに属し、まとめて破棄する資源のarena。所有単位の共通header(親Device)を全slotで共有する。
// 構築はArenaBuilderだけが行い、publishで確定してから外部へ実体を参照できる値を返す。
// 公開後の参照は、動的にはSlotKeyで構築済みの型とoffsetを照合し、静的には検証済みのBlockからoffsetで借用する。
// どちらも、外部へ渡す値はheaderへのaliasing参照を持ち、arena全体を延命する。資源ごとのshared_ptrは作らない。
namespace VSL_NAMESPACE::lifetime {
    class ArenaBuilder;
    class PublishedArena;
    struct DescriptorPlacement;

    // headerとLedgerの組。headerはLedgerより先に宣言し、全slotの破棄が終わるまで生存させる。
    class ResourceArena {
        struct Private {
            explicit Private() = default;
        };
        friend class ArenaBuilder;
        friend class PublishedArena;
        friend struct DescriptorPlacement;

        impl::ResourceHeader _header;
        Ledger _ledger;

    public:
        ResourceArena(Private, impl::ResourceHeader header, Reservation reservation) noexcept;
        ResourceArena(const ResourceArena&) = delete;
        ResourceArena& operator=(const ResourceArena&) = delete;
    };

    // 未公開のarena。構築中の実体は外部から参照できない。破棄すると構築済みのslotを逆順に破棄する。
    class ArenaBuilder {
        friend struct DescriptorPlacement;
        std::shared_ptr<ResourceArena> _arena;

        explicit ArenaBuilder(std::shared_ptr<ResourceArena> arena) noexcept : _arena(std::move(arena)) {}

    public:
        // planを検証してCPU領域を一度だけ確保する。Deviceが空ならstd::invalid_argumentを送出する。
        static std::expected<ArenaBuilder, storage::LayoutError> Create(std::shared_ptr<impl::LogicalDeviceImpl> device,
                                                                        std::span<const storage::Slot> plan);

        // 次のslotにTを構築し、recipeでheaderのDeviceを使って初期化する。
        template<class T, class R, class... Args>
        requires Recipe<R, T, impl::LogicalDeviceImpl>
        std::expected<SlotKey<T>, LifetimeError> emplace(std::size_t index, Args&&... args);
        // 公開前の構築済みslotを逆順に破棄する。同じ計画で再びindex 0から構築できる。
        std::expected<void, LifetimeError> rollback() noexcept;
        // 全slotを構築済みなら確定し、参照できるarenaを返す。失敗時はbuilderを変更しない。
        std::expected<PublishedArena, LifetimeError> publish() &&;

        const impl::ResourceHeader& header() const& noexcept { return _arena->_header; }
        const impl::ResourceHeader& header() const&& = delete;
        std::size_t constructed() const noexcept { return _arena->_ledger.constructed(); }
    };

    // 確定したarenaへの強い参照。コピーはcontrol blockを共有する。
    class PublishedArena {
        friend class ArenaBuilder;
        std::shared_ptr<ResourceArena> _arena;

        explicit PublishedArena(std::shared_ptr<ResourceArena> arena) noexcept : _arena(std::move(arena)) {}

    public:
        PublishedArena() = default;

        // headerへのaliasing参照。arena全体の所有を共有する。
        std::shared_ptr<impl::ResourceHeader> owner() const;
        // shared_ptr を受け取る既存の facade へ、slot ごとの control block を作らずに渡す。
        template<class T>
        std::shared_ptr<T> share(SlotKey<T> key) const {
            auto* value = find(key);
            return value ? std::shared_ptr<T>(_arena, value) : nullptr;
        }
        // 借用は所有元の生存中だけ有効。所有を渡す場合はowner()を使う。
        const impl::ResourceHeader& header() const& noexcept { return _arena->_header; }
        const impl::ResourceHeader& header() const&& = delete;
        // 構築済みの型とoffsetが一致する場合だけ実体を返す。
        template<class T>
        T* find(SlotKey<T> key) const& noexcept;
        template<class T>
        T* find(SlotKey<T> key) const&& = delete;
        // planがarenaの計画と一致すれば、offsetで直接借用するBlockを返す。
        std::expected<Block, LifetimeError> block(std::span<const storage::Slot> plan) const& noexcept;
        std::expected<Block, LifetimeError> block(std::span<const storage::Slot> plan) const&& = delete;

        explicit operator bool() const noexcept { return bool(_arena); }
    };

    inline ResourceArena::ResourceArena(Private, impl::ResourceHeader header, Reservation reservation) noexcept
        : _header(std::move(header)), _ledger(std::move(reservation)) {}

    template<class T, class R, class... Args>
    requires Recipe<R, T, impl::LogicalDeviceImpl>
    std::expected<SlotKey<T>, LifetimeError> ArenaBuilder::emplace(std::size_t index, Args&&... args) {
        return _arena->_ledger.emplace_with<T, R>(index, _arena->_header.context(), std::forward<Args>(args)...);
    }

    template<class T>
    T* PublishedArena::find(SlotKey<T> key) const& noexcept {
        return _arena ? _arena->_ledger.find(key) : nullptr;
    }
} // namespace VSL_NAMESPACE::lifetime
