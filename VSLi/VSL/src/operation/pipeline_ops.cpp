#include <VSL/operation/pipeline_ops.hpp>
#include <VSL/vulkan/render_pass.hpp>

#include <any>
#include <stdexcept>
#include <vector>

namespace VSL_NAMESPACE::operation {
    namespace {
        template<typename T>
        void rebind(const impl::CreateInfo& info, const char* key, const T*& pointer, std::uint32_t& count) {
            if (auto it = info.pool.find(key); it != info.pool.end()) {
                const auto& values = std::any_cast<const std::vector<T>&>(it->second);
                pointer = values.empty() ? nullptr : values.data();
                count = static_cast<std::uint32_t>(values.size());
            }
        }

        void rebind_storage(impl::CreateInfo& info) {
            info.viewport.viewportCount = static_cast<std::uint32_t>(info.viewports.size());
            info.viewport.pViewports = info.viewports.empty() ? nullptr : info.viewports.data();
            info.viewport.scissorCount = static_cast<std::uint32_t>(info.scissors.size());
            info.viewport.pScissors = info.scissors.empty() ? nullptr : info.scissors.data();
            info.dynamic_state.dynamicStateCount = static_cast<std::uint32_t>(info.enabled_dynamic_states.size());
            info.dynamic_state.pDynamicStates = info.enabled_dynamic_states.empty() ? nullptr : info.enabled_dynamic_states.data();
            rebind(info, "DescriptorSetLayouts", info.pipeline_layout.pSetLayouts, info.pipeline_layout.setLayoutCount);
            rebind(info, "colorBlendAttachment", info.pipeline_layout.pPushConstantRanges, info.pipeline_layout.pushConstantRangeCount);
            rebind(info, "vertexBindingDescriptions", info.vertex_input.pVertexBindingDescriptions, info.vertex_input.vertexBindingDescriptionCount);
            rebind(info, "vertexAttributeDescriptions", info.vertex_input.pVertexAttributeDescriptions, info.vertex_input.vertexAttributeDescriptionCount);
            rebind(info, "colorBlendAttachments", info.color_blend.pAttachments, info.color_blend.attachmentCount);
        }

        // subpassがattachmentをimageの用途として使う箇所ごとに、その用途を持つことを検査する。
        void validate_attachment_usage(const RenderPassDescription& description, std::size_t attachment, ImageType usage) {
            auto require = [&](const auto& reference, ImageType required) {
                if (reference.attachment == attachment && !contain(usage, required))
                    throw std::invalid_argument("Framebuffer image missing required usage");
            };
            for (const auto& subpass : description.subpasses) {
                for (const auto& reference : subpass.colors)
                    require(reference, ImageType::COLOR_ATTACHMENT);
                for (const auto& reference : subpass.resolves)
                    require(reference, ImageType::COLOR_ATTACHMENT);
                for (const auto& reference : subpass.inputs)
                    require(reference, ImageType::INPUT_ATTACHMENT);
                if (subpass.depth_stencil)
                    require(*subpass.depth_stencil, ImageType::DEPTH_STENCIL_ATTACHMENT);
            }
        }
    } // namespace

    void PipelineLayoutRecipe::Initialize(impl::PipelineLayoutImpl&, impl::LogicalDeviceImpl&) noexcept {}

    void PipelineLayoutRecipe::Finalize(impl::PipelineLayoutImpl& value, impl::LogicalDeviceImpl& device) noexcept {
        if (value.pipeline_layout)
            device.device.destroyPipelineLayout(value.pipeline_layout);
        value.pipeline_layout = nullptr;
    }

    void FrameBufferRecipe::Initialize(impl::FrameBufferImpl&, impl::LogicalDeviceImpl&) noexcept {}

    void FrameBufferRecipe::Finalize(impl::FrameBufferImpl& value, impl::LogicalDeviceImpl& device) noexcept {
        for (auto framebuffer : value.swap_chain_framebuffers)
            device.device.destroyFramebuffer(framebuffer);
        value.swap_chain_framebuffers.clear();
    }

    void PipelineRecipe::Initialize(impl::PipelineImpl&, impl::LogicalDeviceImpl&) noexcept {}

    void PipelineRecipe::Finalize(impl::PipelineImpl& value, impl::LogicalDeviceImpl& device) noexcept {
        if (value.pipeline)
            device.device.destroyPipeline(value.pipeline);
        value.pipeline = nullptr;
    }

    void rebuild_pipeline_layout(impl::PipelineLayoutImpl& target, vk::Device device) {
        rebind_storage(*target.info);
        const auto handle = device.createPipelineLayout(target.info->pipeline_layout);
        device.destroyPipelineLayout(target.pipeline_layout);
        target.pipeline_layout = handle;
    }

    void push_constants(const impl::PipelineLayoutImpl& layout, vk::CommandBuffer command, vk::ShaderStageFlags stages,
                        std::uint32_t offset, std::uint32_t size, const void* value) {
        command.pushConstants(layout.pipeline_layout, stages, offset, size, value);
    }

    void validate_graphics_pipeline(const impl::PipelineLayoutImpl& layout, const impl::RenderPassImpl& pass, std::uint32_t subpass) {
        const auto& description = *pass.description;
        if (subpass >= description.subpasses.size())
            throw std::out_of_range("Pipeline subpass index");
        const auto& outputs = description.subpasses[subpass];
        if (layout.info->color_blend.attachmentCount != outputs.colors.size())
            throw std::invalid_argument("Pipeline color blend count does not match subpass outputs");
        const auto samples_match = [&](std::uint32_t attachment) {
            return attachment == UNUSED_ATTACHMENT ||
                   layout.info->multisample.rasterizationSamples == static_cast<vk::SampleCountFlagBits>(description.attachments[attachment].samples);
        };
        for (const auto& reference : outputs.colors)
            if (!samples_match(reference.attachment))
                throw std::invalid_argument("Pipeline sample count does not match subpass");
        if (outputs.depth_stencil && !samples_match(outputs.depth_stencil->attachment))
            throw std::invalid_argument("Pipeline depth sample count does not match subpass");
    }

    void validate_compute_pipeline(const impl::PipelineLayoutImpl& layout) {
        const auto& stages = layout.info->shader_stages;
        if (stages.size() != 1 || stages.front().stage != vk::ShaderStageFlagBits::eCompute)
            throw std::invalid_argument("ComputePipeline requires exactly one compute shader");
    }

    void create_graphics_pipeline(impl::PipelineImpl& target, vk::Device device, const impl::PipelineLayoutImpl& layout,
                                  const impl::RenderPassImpl& pass, std::uint32_t subpass) {
        const auto& state = *layout.info;
        const vk::GraphicsPipelineCreateInfo info{.stageCount = static_cast<std::uint32_t>(state.shader_stages.size()),
                                                  .pStages = state.shader_stages.data(),
                                                  .pVertexInputState = &state.vertex_input,
                                                  .pInputAssemblyState = &state.input_assembly,
                                                  .pViewportState = &state.viewport,
                                                  .pRasterizationState = &state.rasterization,
                                                  .pMultisampleState = &state.multisample,
                                                  .pDepthStencilState = state.depth_stencil ? &*state.depth_stencil : nullptr,
                                                  .pColorBlendState = &state.color_blend,
                                                  .pDynamicState = &state.dynamic_state,
                                                  .layout = layout.pipeline_layout,
                                                  .renderPass = pass.render_pass,
                                                  .subpass = subpass,
                                                  .basePipelineIndex = -1};
        target.bind_point = vk::PipelineBindPoint::eGraphics;
        target.pipeline = device.createGraphicsPipeline(nullptr, info).value;
    }

    void create_compute_pipeline(impl::PipelineImpl& target, vk::Device device, const impl::PipelineLayoutImpl& layout) {
        const vk::ComputePipelineCreateInfo info{.stage = layout.info->shader_stages.front(), .layout = layout.pipeline_layout};
        target.bind_point = vk::PipelineBindPoint::eCompute;
        target.pipeline = device.createComputePipeline(nullptr, info).value;
    }

    void validate_framebuffer_images(const impl::FrameBufferImpl& target, std::span<const impl::ImageImpl* const> images) {
        const auto& description = *target.render_pass->description;
        if (images.size() != description.attachments.size())
            throw std::invalid_argument("Framebuffer attachment count mismatch");
        for (std::size_t index = 0; index < images.size(); ++index) {
            const auto* image = images[index];
            const auto& attachment = description.attachments[index];
            if (!image || !image->view || image->format != static_cast<vk::Format>(attachment.format.type()) ||
                image->samples != attachment.samples || image->width < target.extent.width ||
                image->height < target.extent.height || image->count < target.layers)
                throw std::invalid_argument("Framebuffer attachment format/sample/extent mismatch");
            validate_attachment_usage(description, index, image->usage);
        }
    }

    void append_framebuffer(impl::FrameBufferImpl& target, vk::Device device, std::span<const impl::ImageImpl* const> images) {
        std::vector<vk::ImageView> views;
        views.reserve(images.size());
        for (const auto* image : images)
            views.push_back(image->view);
        const vk::FramebufferCreateInfo info{.renderPass = target.render_pass->render_pass,
                                             .attachmentCount = static_cast<std::uint32_t>(views.size()),
                                             .pAttachments = views.data(),
                                             .width = target.extent.width,
                                             .height = target.extent.height,
                                             .layers = target.layers};
        // 作成したhandleを必ず記録できるよう、native資源より先に領域を確保する。
        target.swap_chain_framebuffers.emplace_back();
        try {
            target.swap_chain_framebuffers.back() = device.createFramebuffer(info);
        } catch (...) {
            target.swap_chain_framebuffers.pop_back();
            throw;
        }
    }

    void bind_pipeline(const impl::PipelineImpl& pipeline, vk::CommandBuffer command) {
        command.bindPipeline(pipeline.bind_point, pipeline.pipeline);
    }
} // namespace VSL_NAMESPACE::operation
