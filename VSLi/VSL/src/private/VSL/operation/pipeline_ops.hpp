#pragma once
#include <VSL/vulkan/_pimpls.hpp>

#include <cstdint>
#include <span>

// pipeline layout・pipeline・framebufferのnative操作と破棄recipe。
// 親ownerはたどらず、引数で渡したDeviceを使う。Deviceの一致の検査と資源保持は呼び出し側で行う。
// これらのnative資源は、所有単位の構築後に作成情報から作る(layoutは編集後に作り直す)。
// recipeは所有単位の破棄時に、作成済みのnative資源だけを回収する。
namespace VSL_NAMESPACE::operation {
    struct PipelineLayoutRecipe {
        static void Initialize(impl::PipelineLayoutImpl& value, impl::LogicalDeviceImpl& device) noexcept;
        static void Finalize(impl::PipelineLayoutImpl& value, impl::LogicalDeviceImpl& device) noexcept;
    };
    struct FrameBufferRecipe {
        static void Initialize(impl::FrameBufferImpl& value, impl::LogicalDeviceImpl& device) noexcept;
        static void Finalize(impl::FrameBufferImpl& value, impl::LogicalDeviceImpl& device) noexcept;
    };
    struct PipelineRecipe {
        static void Initialize(impl::PipelineImpl& value, impl::LogicalDeviceImpl& device) noexcept;
        static void Finalize(impl::PipelineImpl& value, impl::LogicalDeviceImpl& device) noexcept;
    };

    // 作成情報から新しいnative layoutを作り、成功した後に以前のlayoutと置き換える。失敗時は以前のlayoutを残す。
    // 作成情報を複製した後でも使えるよう、先に可変長データへの参照を自身の領域へ張り直す。target.infoが必要。
    void rebuild_pipeline_layout(impl::PipelineLayoutImpl& target, vk::Device device);
    void push_constants(const impl::PipelineLayoutImpl& layout, vk::CommandBuffer command, vk::ShaderStageFlags stages,
                        std::uint32_t offset, std::uint32_t size, const void* value);

    // layoutの作成情報と、render passのsubpassが要求する出力・sample数の一致を検査する。layout.infoが必要。
    void validate_graphics_pipeline(const impl::PipelineLayoutImpl& layout, const impl::RenderPassImpl& pass, std::uint32_t subpass);
    // layoutがcompute shaderを一つだけ持つことを検査する。layout.infoが必要。
    void validate_compute_pipeline(const impl::PipelineLayoutImpl& layout);
    // 検査済みのlayoutからnative pipelineを作り、bind pointとともにtargetへ設定する。targetは未作成であること。
    // layoutの保持は呼び出し側で行う。失敗時はtargetのpipelineを空のまま残す。
    void create_graphics_pipeline(impl::PipelineImpl& target, vk::Device device, const impl::PipelineLayoutImpl& layout,
                                  const impl::RenderPassImpl& pass, std::uint32_t subpass);
    void create_compute_pipeline(impl::PipelineImpl& target, vk::Device device, const impl::PipelineLayoutImpl& layout);

    // target.render_passのattachmentと同じ順序の画像について、個数・形式・大きさ・用途を検査する。
    void validate_framebuffer_images(const impl::FrameBufferImpl& target, std::span<const impl::ImageImpl* const> images);
    // 検査済みの画像からnative framebufferを一つ作り、targetの末尾へ加える。画像の保持は呼び出し側で行う。
    void append_framebuffer(impl::FrameBufferImpl& target, vk::Device device, std::span<const impl::ImageImpl* const> images);

    // 解決済みのpipelineを、実体が持つbind pointへbindするcommandを記録する。資源保持は呼び出し側で行う。
    void bind_pipeline(const impl::PipelineImpl& pipeline, vk::CommandBuffer command);
} // namespace VSL_NAMESPACE::operation
