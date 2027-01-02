#pragma once
#include <VSL/storage/buffer_impl.hpp>

#include <cstddef>

// 公開facadeと寿命管理から独立したBufferのnative操作。
// 親ownerはたどらず、引数で渡したDeviceを使う。引数の検査・親の設定・資源保持は呼び出し側で行う。
namespace VSL_NAMESPACE::operation {
    // lifetime::construct_with/destroy_withへ渡すBufferのrecipe。contextは親Device。
    // 実体はsize・usage・要求properties・sharingを設定した状態で構築しておく。
    // Finalizeは部分初期化の状態からも呼ばれ、作成済みのnative資源だけを回収する。
    struct BufferRecipe {
        using Impl = impl::BufferImpl;
        using Ref = impl::BufferRef;
        using Request = impl::BufferRequest;
        // size 0とusageなしを拒否する。
        static void Validate(const Request& request);
        static void Initialize(impl::BufferImpl& value, impl::LogicalDeviceImpl& device);
        static void Finalize(impl::BufferImpl& value, impl::LogicalDeviceImpl& device) noexcept;
    };

    // native Buffer・device memoryを作成して結合する。
    // 例外時は作成済みのhandleをtargetに残し、所有側の破棄で回収する。
    void initialize_buffer(impl::BufferImpl& target, impl::LogicalDeviceImpl& device, std::size_t size,
                           MemoryType mem_type, MemoryProperty mem_property, SharingMode sharing_mode);
    // mapを解除し、native Buffer・device memoryを破棄してhandleを空にする。
    void destroy_buffer(vk::Device device, impl::BufferImpl& target) noexcept;

    // device memory全体を初回だけmapし、その先頭を返す。
    std::byte* map_buffer(vk::Device device, impl::BufferImpl& target);
    // map済みの[offset, offset + bytes)をnonCoherentAtomSizeの境界へ広げて同期する。
    // 範囲は呼び出し側で検査する。サイズ0とcoherentなメモリでは何もしない。
    void flush_buffer(vk::Device device, const impl::BufferImpl& target, vk::DeviceSize offset, vk::DeviceSize bytes);
    void invalidate_buffer(vk::Device device, const impl::BufferImpl& target, vk::DeviceSize offset, vk::DeviceSize bytes);

    // Buffer間コピーの用途・範囲・重なり・host readを検査する。
    // native handleの有無とDeviceの一致は呼び出し側で検査する。
    void validate_buffer_copy(const impl::BufferImpl& source, const impl::BufferImpl& destination, std::size_t bytes,
                              std::size_t source_offset, std::size_t destination_offset, bool host_read);
    // 検査済みのコピーを前後のbarrierとともに記録する。送信・資源保持は行わない。
    void record_buffer_copy(vk::CommandBuffer command, const impl::BufferImpl& source, const impl::BufferImpl& destination,
                            std::size_t bytes, std::size_t source_offset, std::size_t destination_offset, bool host_read);
    // 検査済みのコピーを初期状態のcommandへ記録してqueueへ送信し、queueがidleになるまで待つ。
    // commandの確保と寿命、使用状態の登録・資源保持は呼び出し側で行う。Vulkanの失敗はそのまま伝播する。
    void submit_buffer_copy_and_wait(vk::CommandBuffer command, vk::Queue queue, const impl::BufferImpl& source,
                                     const impl::BufferImpl& destination, std::size_t bytes, std::size_t source_offset,
                                     std::size_t destination_offset, bool host_read);
} // namespace VSL_NAMESPACE::operation
