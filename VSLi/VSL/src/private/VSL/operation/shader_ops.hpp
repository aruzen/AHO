#pragma once
#include <VSL/vulkan/_pimpls.hpp>

// 公開facadeと寿命管理から独立したshader moduleのnative操作。親ownerはたどらず、引数で渡したDeviceを使う。
namespace VSL_NAMESPACE::operation {
    // lifetime::construct_with/destroy_withへ渡すrecipe。contextは親Device。
    // 実体は検査済みの要求から構築しておく。Finalizeは部分初期化の状態からも呼ばれる。
    struct ShaderRecipe {
        static void Initialize(impl::ShaderImpl& value, impl::LogicalDeviceImpl& device);
        static void Finalize(impl::ShaderImpl& value, impl::LogicalDeviceImpl& device) noexcept;
    };

    // target.codeからshader moduleを作り、stageの作成情報をtarget自身のnameとmoduleへ向ける。
    void create_shader_module(vk::Device device, impl::ShaderImpl& target);
    // shader moduleを破棄してhandleを空にする。
    void destroy_shader_module(vk::Device device, impl::ShaderImpl& target) noexcept;
} // namespace VSL_NAMESPACE::operation
