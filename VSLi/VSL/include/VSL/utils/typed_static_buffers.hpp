#pragma once
#include <VSL/utils/static_layout.hpp>
#include <VSL/utils/typed_resource_bundle_detail.hpp>
#include <VSL/vulkan/_pimpls.hpp>
#include <VSL/vulkan/buffer.hpp>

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
        private:
            template<ResourceScope scope, typename Placement, typename Schema, typename Inputs>
            friend auto make_bundle_storage(LogicalDeviceAccessor, const ResourceAllocationPlan<Schema>&, const Inputs&, BundleDescriptors&);
            template<typename Schema, typename Set, typename Placement>
            friend void connect_bundle_set(TypedDescriptorSet<typename Set::Layout>&, const BundleStorageType<Schema>&, const BundleSharedState<Schema>&);
            template<size_t>
            using Slot = lifetime::detail::BufferSlot;
            static void Mark(impl::BufferImpl& buffer, const Completion& completion);
            template<auto used, size_t... indices>
            static auto Marker(std::index_sequence<indices...>);
            template<class Schema, class Set, ResourceScope scope>
            static void ConnectBlock(ResourceUseGroup::FixedRecording& recording, const BufferBlock& block);

            // storageを渡したときだけ、記録用にブロックの所有単位とslot数を残す。
            template<size_t count>
            static auto PlaceBundle(const LogicalDeviceAccessor& device, const std::array<impl::BufferRequest, count>& requests, BufferBlock* storage = nullptr);
            template<class Schema, class Set>
            static void Connect(ResourceUseGroup& use, const BufferBlock& frame, const BufferBlock& shared);

        public:
            // 各Bufferの型から用途・memory property・共有方式を導出し、bytesの順に1つの固定ブロックへ置く。
            // 戻り値は全て同じ所有単位を共有する。途中の失敗は構築済みのslotを逆順に戻して再送出する。
            template<buffer_facade... Buffers>
            requires(sizeof...(Buffers) > 0)
            static std::tuple<Buffers...> Place(const LogicalDeviceAccessor& device, const std::array<size_t, sizeof...(Buffers)>& bytes);
        };

        template<buffer_facade... Buffers>
        requires(sizeof...(Buffers) > 0)
        std::tuple<Buffers...> StaticPlacement::Place(const LogicalDeviceAccessor& device, const std::array<size_t, sizeof...(Buffers)>& bytes) {
            return [&]<size_t... indices>(std::index_sequence<indices...>) {
                auto refs = PlaceBundle(device, std::array{impl::buffer_request<Buffers>(bytes[indices])...});
                return std::tuple<Buffers...>(std::move(refs[indices])...);
            }(std::index_sequence_for<Buffers...>{});
        }

        template<size_t count>
        auto StaticPlacement::PlaceBundle(const LogicalDeviceAccessor& device, const std::array<impl::BufferRequest, count>& requests, BufferBlock* storage) {
            if constexpr (count == 0)
                return std::array<impl::BufferRef, 0>{};
            else
                return [&]<size_t... indices>(std::index_sequence<indices...>) {
                    using Block = lifetime::detail::FixedBlock<Slot<indices>...>;
                    auto block = std::make_shared<Block>(impl::ResourceHeader{device.data_}, requests[indices]...);
                    const std::shared_ptr<impl::ResourceHeader> owner(block, &block->header());
                    if (storage) {
                        storage->_owner = block;
                        storage->_count = count;
                    }
                    return std::array<impl::BufferRef, count>{impl::BufferRef(block->template at<indices>(), owner)...};
                }(std::make_index_sequence<count>{});
        }

        template<auto used, size_t... indices>
        auto StaticPlacement::Marker(std::index_sequence<indices...>) {
            using Block = lifetime::detail::FixedBlock<Slot<indices>...>;
            return [](void* owner, const Completion& completion) {
                auto& source = *static_cast<Block*>(owner);
                // at<I> は検証済みブロックの基点と定数 offset から借用する。
                ((used[indices] ? Mark(source.template at<indices>(), completion) : void()), ...);
            };
        }

        template<class Schema, class Set, ResourceScope scope>
        void StaticPlacement::ConnectBlock(ResourceUseGroup::FixedRecording& recording, const BufferBlock& block) {
            static constexpr auto COUNT = scope == ResourceScope::SHARED ? Schema::PLACEMENT.shared : Schema::PLACEMENT.per_frame;
            // set 内の複数の接続先が同じ物理世代を指しても、一度だけ登録する。
            static constexpr auto USED = [] {
                std::array<bool, COUNT> result{};
                for (const auto& connection : Schema::PLACEMENT.connections)
                    if (connection.key.set == Set::SET && connection.slot.scope == scope)
                        result[connection.slot.index] = true;
                return result;
            }();
            if constexpr (std::ranges::count(USED, true) != 0) {
                if (!block._owner || block._count != COUNT)
                    throw std::logic_error("Static bundle block does not match its schema");
                recording.blocks.push_back({block._owner, Marker<USED>(std::make_index_sequence<COUNT>{})});
            }
        }

        template<class Schema, class Set>
        void StaticPlacement::Connect(ResourceUseGroup& use, const BufferBlock& frame, const BufferBlock& shared) {
            auto recording = std::make_unique<ResourceUseGroup::FixedRecording>();
            ConnectBlock<Schema, Set, ResourceScope::SHARED>(*recording, shared);
            ConnectBlock<Schema, Set, ResourceScope::PER_FRAME>(*recording, frame);
            if (recording->blocks.empty())
                return;
            for (const auto& entry : Schema::ENTRIES)
                if (entry.set == Set::SET && entry.external)
                    recording->external.push_back(Set::Layout::BindingIndex(entry.binding));
            use._fixed = std::move(recording);
        }
    } // namespace detail

    using StaticBufferPlacement = detail::StaticPlacement;
} // namespace VSL_NAMESPACE::typed
