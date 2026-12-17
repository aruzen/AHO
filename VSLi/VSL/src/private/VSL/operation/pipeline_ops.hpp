#pragma once
#include <VSL/vulkan/_pimpls.hpp>

// pipeline layout・pipeline・framebufferの破棄recipeと、pipelineのbind操作。
// 親ownerはたどらず、recipeは引数で渡したDeviceを使う。
// これらのnative資源は、所有単位の構築後に呼び出し側が作成情報から作る(layoutは編集後に作り直す)。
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

    // 解決済みのpipelineを、実体が持つbind pointへbindするcommandを記録する。資源保持は呼び出し側で行う。
    void bind_pipeline(const impl::PipelineImpl& pipeline, vk::CommandBuffer command);
} // namespace VSL_NAMESPACE::operation
