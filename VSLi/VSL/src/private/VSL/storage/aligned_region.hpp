#pragma once
#include <VSL/define.hpp>
#include "VSL/storage/layout.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <new>
#include <span>
#include <utility>

namespace VSL_NAMESPACE::storage {
    // 指定alignmentで確保したCPU領域を所有する。確保はaligned形式の::operator new、返却は同じ
    // alignmentを渡すunsizedのaligned形式::operator deleteで対にする(sized deallocationの有無に依存しない)。size 0ではメモリを確保しない。
    class AlignedRegion {
    public:
        AlignedRegion() noexcept = default;
        AlignedRegion(const AlignedRegion&) = delete;
        AlignedRegion& operator=(const AlignedRegion&) = delete;
        AlignedRegion(AlignedRegion&& other) noexcept;
        AlignedRegion& operator=(AlignedRegion&& other) noexcept;
        ~AlignedRegion();

        // alignmentが不正ならエラーを返す。メモリ不足はstd::bad_allocを送出する。
        static std::expected<AlignedRegion, LayoutError> Allocate(Footprint footprint);

        // 移動しても先頭アドレスは変わらない。借用したspanは返却まで有効。
        std::span<std::byte> bytes() const& noexcept { return {_data, _size}; }
        std::span<std::byte> bytes() const&& = delete;
        std::size_t alignment() const noexcept { return _alignment; }

    private:
        AlignedRegion(std::byte* data, std::size_t size, std::size_t alignment) noexcept;
        void release() noexcept;

        std::byte* _data = nullptr;
        std::size_t _size = 0;
        std::size_t _alignment = 1;
    };

    // validate_slotsに加え、実領域の先頭アドレスが各slotのalignmentを満たすかを検査する。
    inline std::expected<void, LayoutError> validate_region(std::span<std::byte> bytes, std::span<const Slot> slots) noexcept;

    inline AlignedRegion::AlignedRegion(std::byte* data, std::size_t size, std::size_t alignment) noexcept : _data(data), _size(size), _alignment(alignment) {}

    inline AlignedRegion::AlignedRegion(AlignedRegion&& other) noexcept : _data(std::exchange(other._data, nullptr)), _size(std::exchange(other._size, 0)), _alignment(std::exchange(other._alignment, 1)) {}

    inline AlignedRegion& AlignedRegion::operator=(AlignedRegion&& other) noexcept {
        if (this != &other) {
            release();
            _data = std::exchange(other._data, nullptr);
            _size = std::exchange(other._size, 0);
            _alignment = std::exchange(other._alignment, 1);
        }
        return *this;
    }

    inline AlignedRegion::~AlignedRegion() {
        release();
    }

    inline std::expected<AlignedRegion, LayoutError> AlignedRegion::Allocate(Footprint footprint) {
        if (!is_valid_alignment(footprint.alignment))
            return std::unexpected(LayoutError::INVALID_ALIGNMENT);
        if (footprint.size == 0)
            return AlignedRegion(nullptr, 0, footprint.alignment);
        void* data = ::operator new(footprint.size, std::align_val_t{footprint.alignment});
        return AlignedRegion(static_cast<std::byte*>(data), footprint.size, footprint.alignment);
    }

    inline void AlignedRegion::release() noexcept {
        if (_data != nullptr)
            ::operator delete(_data, std::align_val_t{_alignment});
        _data = nullptr;
        _size = 0;
    }

    inline std::expected<void, LayoutError> validate_region(std::span<std::byte> bytes, std::span<const Slot> slots) noexcept {
        if (const auto valid = validate_slots(slots, bytes.size()); !valid)
            return valid;
        const auto base = reinterpret_cast<std::uintptr_t>(bytes.data());
        for (const Slot& slot : slots) {
            if (base % slot.alignment != 0)
                return std::unexpected(LayoutError::MISALIGNED_REGION);
        }
        return {};
    }
} // namespace VSL_NAMESPACE::storage
