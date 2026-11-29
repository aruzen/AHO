#include <VSL/operation/render_pass_ops.hpp>
#include <VSL/vulkan/render_pass.hpp>

#include <vector>

namespace VSL_NAMESPACE::operation {
    void RenderPassRecipe::Initialize(impl::RenderPassImpl& value, impl::LogicalDeviceImpl& device) {
        create_render_pass(device.device, value);
    }

    void RenderPassRecipe::Finalize(impl::RenderPassImpl& value, impl::LogicalDeviceImpl& device) noexcept {
        destroy_render_pass(device.device, value);
    }

    void create_render_pass(vk::Device device, impl::RenderPassImpl& target) {
        std::vector<vk::AttachmentDescription> attachments;
        for (const auto& a : target.description->attachments)
            attachments.push_back({.format = static_cast<vk::Format>(a.format.type()),
                                   .samples = static_cast<vk::SampleCountFlagBits>(a.samples),
                                   .loadOp = static_cast<vk::AttachmentLoadOp>(a.load),
                                   .storeOp = static_cast<vk::AttachmentStoreOp>(a.store),
                                   .stencilLoadOp = static_cast<vk::AttachmentLoadOp>(a.stencil_load),
                                   .stencilStoreOp = static_cast<vk::AttachmentStoreOp>(a.stencil_store),
                                   .initialLayout = static_cast<vk::ImageLayout>(a.initial_layout),
                                   .finalLayout = static_cast<vk::ImageLayout>(a.final_layout)});
        struct References {
            std::vector<vk::AttachmentReference> colors, inputs, resolves;
            vk::AttachmentReference depth;
        };
        std::vector<References> refs(target.description->subpasses.size());
        std::vector<vk::SubpassDescription> subpasses;
        for (std::size_t i = 0; i < refs.size(); ++i) {
            const auto& s = target.description->subpasses[i];
            auto& r = refs[i];
            auto convert = [](const auto& src, auto& dst) {
                for (auto ref : src)
                    dst.push_back(vk::AttachmentReference{.attachment = ref.attachment,
                                                          .layout = static_cast<vk::ImageLayout>(ref.layout)});
            };
            convert(s.colors, r.colors);
            convert(s.inputs, r.inputs);
            convert(s.resolves, r.resolves);
            if (s.depth_stencil)
                r.depth = {.attachment = s.depth_stencil->attachment,
                           .layout = static_cast<vk::ImageLayout>(s.depth_stencil->layout)};
            subpasses.push_back({.pipelineBindPoint = vk::PipelineBindPoint::eGraphics,
                                 .inputAttachmentCount = static_cast<std::uint32_t>(r.inputs.size()),
                                 .pInputAttachments = r.inputs.data(),
                                 .colorAttachmentCount = static_cast<std::uint32_t>(r.colors.size()),
                                 .pColorAttachments = r.colors.data(),
                                 .pResolveAttachments = r.resolves.empty() ? nullptr : r.resolves.data(),
                                 .pDepthStencilAttachment = s.depth_stencil ? &r.depth : nullptr,
                                 .preserveAttachmentCount = static_cast<std::uint32_t>(s.preserve.size()),
                                 .pPreserveAttachments = s.preserve.data()});
        }
        std::vector<vk::SubpassDependency> dependencies;
        for (const auto& d : target.description->dependencies)
            dependencies.push_back(
                {.srcSubpass = d.source,
                 .dstSubpass = d.destination,
                 .srcStageMask = vk::PipelineStageFlags(static_cast<std::uint32_t>(d.source_stage)),
                 .dstStageMask = vk::PipelineStageFlags(static_cast<std::uint32_t>(d.destination_stage)),
                 .srcAccessMask = vk::AccessFlags(static_cast<std::uint32_t>(d.source_access)),
                 .dstAccessMask = vk::AccessFlags(static_cast<std::uint32_t>(d.destination_access)),
                 .dependencyFlags = d.by_region ? vk::DependencyFlagBits::eByRegion : vk::DependencyFlags{}});
        vk::RenderPassCreateInfo info{.attachmentCount = static_cast<std::uint32_t>(attachments.size()),
                                      .pAttachments = attachments.data(),
                                      .subpassCount = static_cast<std::uint32_t>(subpasses.size()),
                                      .pSubpasses = subpasses.data(),
                                      .dependencyCount = static_cast<std::uint32_t>(dependencies.size()),
                                      .pDependencies = dependencies.data()};
        target.render_pass = device.createRenderPass(info);
    }

    void destroy_render_pass(vk::Device device, impl::RenderPassImpl& target) noexcept {
        if (target.render_pass)
            device.destroyRenderPass(target.render_pass);
        target.render_pass = nullptr;
    }
} // namespace VSL_NAMESPACE::operation
