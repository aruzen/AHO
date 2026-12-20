#pragma once
#include <VSL/utils/static_layout.hpp>
#include <VSL/vulkan/_pimpls.hpp>

#include <array>
#include <limits>
#include <memory>
#include <new>
#include <span>
#include <utility>

namespace VSL_NAMESPACE::lifetime::detail {
    // 配置契約を引数型に含め、実体を一つでも作る前にリンク時の照合を必須にする。
    class SlotOperations {
        template<class, std::size_t>
        friend class FixedBlock;
        static void Initialize(storage::BufferLayout, impl::ResourceHeader& header, std::span<std::byte> bytes, std::span<const impl::BufferRequest> requests);
        static impl::BufferImpl& Resolve(storage::BufferLayout, std::byte* address) noexcept;
        static void Finalize(storage::BufferLayout, impl::ResourceHeader& header, std::span<std::byte> bytes) noexcept;
    };

    // 同じ型・同じ寿命の固定個数の実体。全ての構築が成功するまで外へ参照を渡さない。
    template<class Layout, std::size_t count>
    class FixedBlock {
        static_assert(count > 0 && count <= std::numeric_limits<std::size_t>::max() / Layout::SIZE);
        impl::ResourceHeader _header;
        alignas(Layout::ALIGNMENT) std::byte _bytes[Layout::SIZE * count];

    public:
        template<class Request>
        FixedBlock(impl::ResourceHeader header, const std::array<Request, count>& requests);
        FixedBlock(const FixedBlock&) = delete;
        FixedBlock& operator=(const FixedBlock&) = delete;
        ~FixedBlock();

        template<std::size_t index>
        requires(index < count)
        typename Layout::Impl& at() & noexcept;
        impl::ResourceHeader& header() & noexcept { return _header; }
    };

    template<class Layout, std::size_t count>
    template<class Request>
    FixedBlock<Layout, count>::FixedBlock(impl::ResourceHeader header, const std::array<Request, count>& requests)
        : _header(std::move(header)) {
        SlotOperations::Initialize(Layout{}, _header, _bytes, requests);
    }

    template<class Layout, std::size_t count>
    FixedBlock<Layout, count>::~FixedBlock() {
        SlotOperations::Finalize(Layout{}, _header, _bytes);
    }

    template<class Layout, std::size_t count>
    template<std::size_t index>
    requires(index < count)
    typename Layout::Impl& FixedBlock<Layout, count>::at() & noexcept {
        // offset はコンパイル時に確定する。完全型が必要な参照の復元だけをライブラリに委ねる。
        return SlotOperations::Resolve(Layout{}, _bytes + index * Layout::SIZE);
    }
} // namespace VSL_NAMESPACE::lifetime::detail

namespace VSL_NAMESPACE::typed {
    namespace detail {
        template<class Layout>
        struct StaticPlacement {
            template<std::size_t count>
            static auto Place(const LogicalDeviceAccessor& device, const std::array<impl::BufferRequest, count>& requests);
        };

        template<class Layout>
        template<std::size_t count>
        auto StaticPlacement<Layout>::Place(const LogicalDeviceAccessor& device, const std::array<impl::BufferRequest, count>& requests) {
            if constexpr (count == 0)
                return std::array<impl::BufferRef, 0>{};
            else {
                auto block = std::make_shared<lifetime::detail::FixedBlock<Layout, count>>(impl::ResourceHeader{device.data_}, requests);
                const std::shared_ptr<impl::ResourceHeader> owner(block, &block->header());
                return [&]<std::size_t... indices>(std::index_sequence<indices...>) {
                    return std::array{impl::BufferRef(block->template at<indices>(), owner)...};
                }(std::make_index_sequence<count>{});
            }
        }
    } // namespace detail

    using StaticBufferPlacement = detail::StaticPlacement<storage::BufferLayout>;
} // namespace VSL_NAMESPACE::typed
