#include <VSL/lifetime/resource_arena.hpp>

#include <algorithm>
#include <stdexcept>

namespace VSL_NAMESPACE::lifetime {
    std::expected<ArenaBuilder, storage::LayoutError> ArenaBuilder::Create(std::shared_ptr<impl::LogicalDeviceImpl> device,
                                                                           std::span<const storage::Slot> plan) {
        if (!device || !device->device)
            throw std::invalid_argument("Resource arena requires a device");
        storage::Footprint footprint{0, 1};
        for (const storage::Slot& slot : plan) {
            const auto end = storage::checked_add(slot.offset, slot.size);
            if (!end)
                return std::unexpected(end.error());
            footprint.size = std::max(footprint.size, *end);
            footprint.alignment = std::max(footprint.alignment, slot.alignment);
        }
        auto region = storage::AlignedRegion::Allocate(footprint);
        if (!region)
            return std::unexpected(region.error());
        auto reservation = Reservation::Own(std::move(*region), plan);
        if (!reservation)
            return std::unexpected(reservation.error());
        auto arena = std::make_shared<ResourceArena>(ResourceArena::Private{}, impl::ResourceHeader{std::move(device)}, std::move(*reservation));
        return ArenaBuilder(std::move(arena));
    }

    std::expected<void, LifetimeError> ArenaBuilder::rollback() noexcept {
        return _arena->_ledger.rollback();
    }

    std::expected<PublishedArena, LifetimeError> ArenaBuilder::publish() && {
        if (const auto committed = _arena->_ledger.commit(); !committed)
            return std::unexpected(committed.error());
        return PublishedArena(std::move(_arena));
    }

    std::shared_ptr<impl::ResourceHeader> PublishedArena::owner() const {
        if (!_arena)
            return {};
        return {_arena, &_arena->_header};
    }

    std::expected<Block, LifetimeError> PublishedArena::block(std::span<const storage::Slot> plan) const noexcept {
        if (!_arena)
            return std::unexpected(LifetimeError::NOT_COMMITTED);
        return _arena->_ledger.block(plan);
    }
} // namespace VSL_NAMESPACE::lifetime
