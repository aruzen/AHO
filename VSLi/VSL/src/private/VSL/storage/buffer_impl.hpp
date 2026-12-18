#pragma once
#include <VSL/vulkan/_pimpls.hpp>

namespace VSL_NAMESPACE::impl {
    // Bufferの実体。親Deviceは所有単位のheaderが保持し、native資源の破棄はrecipeが行う。
    // 構築時のpropertiesは要求値で、初期化後は選択したmemory typeの値になる。
    // 使用状態は物理世代ごとに一つで、同じ実体を参照する全てのAccessor・view・記録が共有する。
    struct BufferImpl {
        explicit BufferImpl(const BufferRequest& request) noexcept
            : requirement_size(request.size), usage(request.usage), properties(request.properties), sharing(request.sharing) {}
        BufferImpl(const BufferImpl&) = delete;
        BufferImpl& operator=(const BufferImpl&) = delete;

        vk::Buffer buffer;
        vk::DeviceMemory device_mem;
        size_t requirement_size = 0, allocated_size = 0;
        MemoryType usage = MemoryType::NONE;
        MemoryProperty properties = MemoryProperty::NONE;
        SharingMode sharing = SharingMode::EXCLUSIVE;
        void* mapped = nullptr;
        vk::DeviceSize atom_size = 1;
        ResourceUseState use;
    };
} // namespace VSL_NAMESPACE::impl
