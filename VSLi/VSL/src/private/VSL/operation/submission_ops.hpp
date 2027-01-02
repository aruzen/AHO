#pragma once
#include <VSL/vulkan/_pimpls.hpp>

#include <cstdint>

// 送信と完了観測のnative操作。結果は例外にせずvk::Resultで返す。
// 結果からの状態の確定と資源保持の解放は呼び出し側で行う。
namespace VSL_NAMESPACE::operation {
    // fenceを待たずに一度だけ照会する。
    vk::Result poll_fence(vk::Device device, vk::Fence fence) noexcept;
    // fenceのsignalを最大timeoutナノ秒待つ。
    vk::Result wait_fence(vk::Device device, vk::Fence fence, std::uint64_t timeout) noexcept;
    // fenceで完了を確認できない場合に、device全体の完了を待つ。
    vk::Result wait_device_idle(vk::Device device) noexcept;
    // queueへ投入済みのすべての処理の完了を待つ。device全体には広げない。
    vk::Result wait_queue_idle(vk::Queue queue) noexcept;
    // 1件のbatchをqueueへ投入する。
    vk::Result submit_queue(vk::Queue queue, const vk::SubmitInfo& info, vk::Fence fence) noexcept;
    // GPUが使用していない記録を破棄する。
    vk::Result reset_command_buffer(vk::CommandBuffer command) noexcept;
} // namespace VSL_NAMESPACE::operation
