#pragma once
#include <VSL/utils/static_layout.hpp>
#include <VSL/vulkan/_pimpls.hpp>

#include <algorithm>
#include <array>
#include <limits>
#include <memory>
#include <stdexcept>
#include <tuple>
#include <utility>

namespace VSL_NAMESPACE::lifetime::detail {
    template<class... Slots>
    class FixedBlock;

    // Layout の版・寸法をリンク時にも照合する。完全型を扱う部分はライブラリ側で実体化する。
    template<class Layout_, class Request_>
    class SlotOperations {
        template<class...>
        friend class FixedBlock;

    public:
        using Layout = Layout_;
        using Request = Request_;
        using Impl = typename Layout::Impl;

    private:
        static void Initialize(impl::ResourceHeader& header, std::byte* address, const Request& request);
        static Impl& Resolve(std::byte* address) noexcept;
        static void Finalize(impl::ResourceHeader& header, std::byte* address) noexcept;
    };

    using BufferSlot = SlotOperations<storage::BufferLayout, impl::BufferRequest>;
    using ImageSlot = SlotOperations<storage::ImageLayout, impl::ImageRequest>;
    using SamplerSlot = SlotOperations<storage::SamplerLayout, impl::SamplerRequest>;

    template<class... Slots>
    struct FixedPlan {
        static_assert(sizeof...(Slots) > 0);
        static constexpr size_t COUNT = sizeof...(Slots);
        static constexpr size_t ALIGNMENT = std::max({Slots::Layout::ALIGNMENT...});
        static consteval auto Offsets();
        // 最後の要素を領域の終端とする。計画は同じ型の全ブロックで共通。
        static constexpr auto OFFSETS = Offsets();
        static constexpr size_t SIZE = OFFSETS.back();
    };

    template<class... Slots>
    class FixedBlock {
        using Plan = FixedPlan<Slots...>;
        template<size_t index>
        using Slot = std::tuple_element_t<index, std::tuple<Slots...>>;
        impl::ResourceHeader _header;
        alignas(Plan::ALIGNMENT) std::byte _bytes[Plan::SIZE];

        void finalize(size_t constructed) noexcept;

    public:
        FixedBlock(impl::ResourceHeader header, const typename Slots::Request&... requests);
        FixedBlock(const FixedBlock&) = delete;
        FixedBlock& operator=(const FixedBlock&) = delete;
        ~FixedBlock() { finalize(Plan::COUNT); }

        template<size_t index>
        requires(index < Plan::COUNT)
        typename Slot<index>::Impl& at() & noexcept { return Slot<index>::Resolve(_bytes + Plan::OFFSETS[index]); }
        impl::ResourceHeader& header() & noexcept { return _header; }
    };

    template<class... Slots>
    consteval auto FixedPlan<Slots...>::Offsets() {
        constexpr std::array<size_t, COUNT> sizes{Slots::Layout::SIZE...};
        constexpr std::array<size_t, COUNT> alignments{Slots::Layout::ALIGNMENT...};
        constexpr auto maximum = std::numeric_limits<size_t>::max();
        std::array<size_t, COUNT + 1> result{};
        size_t end = 0;
        for (size_t i = 0; i < COUNT; ++i) {
            const auto alignment = alignments[i];
            if (!sizes[i] || !alignment || (alignment & (alignment - 1)))
                throw "Invalid static slot layout";
            const auto padding = (alignment - end % alignment) % alignment;
            if (padding > maximum - end || sizes[i] > maximum - end - padding)
                throw "Static block size overflow";
            result[i] = end + padding;
            end = result[i] + sizes[i];
        }
        result[COUNT] = end;
        return result;
    }

    template<class... Slots>
    FixedBlock<Slots...>::FixedBlock(impl::ResourceHeader header, const typename Slots::Request&... requests)
        : _header(std::move(header)) {
        if (!_header.device || !_header.device->device)
            throw std::invalid_argument("Resource arena requires a device");
        size_t constructed = 0;
        try {
            // 失敗した slot は recipe 側で回収する。完成した先頭部分だけを逆順に戻す。
            ((Slots::Initialize(_header, _bytes + Plan::OFFSETS[constructed], requests), ++constructed), ...);
        } catch (...) {
            finalize(constructed);
            throw;
        }
    }

    template<class... Slots>
    void FixedBlock<Slots...>::finalize(size_t constructed) noexcept {
        static constexpr std::array<void (*)(impl::ResourceHeader&, std::byte*) noexcept, Plan::COUNT> DESTROY{&Slots::Finalize...};
        while (constructed) {
            --constructed;
            DESTROY[constructed](_header, _bytes + Plan::OFFSETS[constructed]);
        }
    }
} // namespace VSL_NAMESPACE::lifetime::detail

namespace VSL_NAMESPACE::typed {
    namespace detail {
        struct StaticPlacement {
            template<size_t>
            using Slot = lifetime::detail::BufferSlot;

            template<size_t count>
            static auto Place(const LogicalDeviceAccessor& device, const std::array<impl::BufferRequest, count>& requests);
        };

        template<size_t count>
        auto StaticPlacement::Place(const LogicalDeviceAccessor& device, const std::array<impl::BufferRequest, count>& requests) {
            if constexpr (count == 0)
                return std::array<impl::BufferRef, 0>{};
            else
                return [&]<size_t... indices>(std::index_sequence<indices...>) {
                    using Block = lifetime::detail::FixedBlock<Slot<indices>...>;
                    auto block = std::make_shared<Block>(impl::ResourceHeader{device.data_}, requests[indices]...);
                    const std::shared_ptr<impl::ResourceHeader> owner(block, &block->header());
                    return std::array<impl::BufferRef, count>{impl::BufferRef(block->template at<indices>(), owner)...};
                }(std::make_index_sequence<count>{});
        }
    } // namespace detail

    using StaticBufferPlacement = detail::StaticPlacement;
} // namespace VSL_NAMESPACE::typed
