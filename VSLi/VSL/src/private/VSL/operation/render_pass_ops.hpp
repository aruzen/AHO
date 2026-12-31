#pragma once
#include <VSL/vulkan/_pimpls.hpp>

// 公開facadeと寿命管理から独立したrender passのnative操作。親ownerはたどらず、引数で渡したDeviceを使う。
namespace VSL_NAMESPACE::operation {
    // lifetime::construct_with/destroy_withへ渡すrecipe。contextは親Device。
    // 実体は検査済みの記述から構築しておく。Finalizeは部分初期化の状態からも呼ばれる。
    struct RenderPassRecipe {
        static void Initialize(impl::RenderPassImpl& value, impl::LogicalDeviceImpl& device);
        static void Finalize(impl::RenderPassImpl& value, impl::LogicalDeviceImpl& device) noexcept;
    };

    // target.descriptionのattachment・subpass・依存からrender passを作る。
    void create_render_pass(vk::Device device, impl::RenderPassImpl& target);
    // render passを破棄してhandleを空にする。
    void destroy_render_pass(vk::Device device, impl::RenderPassImpl& target) noexcept;
} // namespace VSL_NAMESPACE::operation
