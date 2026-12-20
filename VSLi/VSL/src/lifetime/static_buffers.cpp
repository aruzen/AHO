#include <VSL/utils/typed_static_buffers.hpp>
#include <VSL/lifetime/placement.hpp>
#include <VSL/operation/buffer_ops.hpp>

#include <stdexcept>

namespace VSL_NAMESPACE::lifetime::detail {
    impl::BufferImpl& SlotOperations::Resolve(storage::BufferLayout, std::byte* address) noexcept {
        return *std::launder(reinterpret_cast<impl::BufferImpl*>(address));
    }

    void SlotOperations::Finalize(storage::BufferLayout layout, impl::ResourceHeader& header, std::span<std::byte> bytes) noexcept {
        while (!bytes.empty()) {
            auto* slot = bytes.last(sizeof(impl::BufferImpl)).data();
            destroy_with<operation::BufferRecipe>(Resolve(layout, slot), header.context());
            bytes = bytes.first(bytes.size() - sizeof(impl::BufferImpl));
        }
    }

    void SlotOperations::Initialize(storage::BufferLayout layout, impl::ResourceHeader& header, std::span<std::byte> bytes, std::span<const impl::BufferRequest> requests) {
        if (!header.device || !header.device->device)
            throw std::invalid_argument("Resource arena requires a device");
        if (bytes.size() % sizeof(impl::BufferImpl) || bytes.size() / sizeof(impl::BufferImpl) != requests.size() ||
            reinterpret_cast<std::uintptr_t>(bytes.data()) % alignof(impl::BufferImpl))
            throw std::invalid_argument("Invalid static buffer storage");

        std::size_t constructed_bytes = 0;
        try {
            for (const auto& request : requests) {
                operation::BufferRecipe::Validate(request);
                construct_with<impl::BufferImpl, operation::BufferRecipe>(bytes.data() + constructed_bytes, header.context(), request);
                constructed_bytes += sizeof(impl::BufferImpl);
            }
        } catch (...) {
            // 失敗した要素は construct_with が回収済み。先に完成した範囲だけを戻す。
            Finalize(layout, header, bytes.first(constructed_bytes));
            throw;
        }
    }
} // namespace VSL_NAMESPACE::lifetime::detail
