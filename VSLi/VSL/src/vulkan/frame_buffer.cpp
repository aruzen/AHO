#include <VSL/vulkan/frame_buffer.hpp>
#include <VSL/vulkan/_pimpls.hpp>
#include <VSL/lifetime/direct.hpp>
#include <VSL/operation/pipeline_ops.hpp>
#include <stdexcept>

namespace VSL_NAMESPACE {
    namespace {
        impl::FrameBufferRef make_data(RenderPassAccessor pass, std::uint32_t width, std::uint32_t height, std::uint32_t layers) {
            if (!pass.data_ || !width || !height || !layers)
                throw std::invalid_argument("Invalid framebuffer pass/extent/layers");
            // 親Deviceを持つheaderと実体1つを1回の確保で作る。native framebufferはappendが作る。
            auto placed = lifetime::make_direct<impl::FrameBufferImpl, operation::FrameBufferRecipe>(impl::ResourceHeader{pass.data_.owner()->device});
            impl::FrameBufferRef data(*placed.value, std::move(placed.owner));
            data->render_pass = pass.data_;
            data->extent = vk::Extent2D{width, height};
            data->layers = layers;
            return data;
        }
        // 画像を検査して保持し、native framebufferを一つ加える。失敗時は呼び出し側が所有単位ごと破棄する。
        void append(const impl::FrameBufferRef& target, const std::vector<ImageAccessor>& images) {
            std::vector<const impl::ImageImpl*> resolved;
            std::vector<impl::ImageRef> retained;
            for (const auto& image : images) {
                if (!image.data_ || image.data_.owner()->device != target.owner()->device)
                    throw std::invalid_argument("Framebuffer attachment device mismatch");
                resolved.push_back(image.data_.get());
                retained.push_back(image.data_);
            }
            operation::validate_framebuffer_images(*target, resolved);
            target->attachments.push_back(std::move(retained));
            operation::append_framebuffer(*target, target.owner()->device->device, resolved);
        }
    } // namespace
    FrameBuffer::FrameBuffer(RenderPassAccessor pass, std::uint32_t width, std::uint32_t height,
                             std::vector<ImageAccessor> images, std::uint32_t layers) {
        data_ = make_data(pass, width, height, layers);
        append(data_, images);
    }
    FrameBuffer FrameBuffer::FromAttachments(RenderPassAccessor pass, std::uint32_t width, std::uint32_t height,
                                             std::vector<AttachmentImage> bindings, std::uint32_t layers) {
        const auto count = pass.description().attachments.size();
        if (bindings.size() != count)
            throw std::invalid_argument("Every framebuffer attachment must be bound");
        std::vector<ImageAccessor> images(count);
        std::vector<bool> bound(count);
        for (auto& binding : bindings) {
            if (binding.attachment >= count)
                throw std::out_of_range("Framebuffer attachment id");
            if (bound[binding.attachment])
                throw std::invalid_argument("Duplicate framebuffer attachment id");
            bound[binding.attachment] = true;
            images[binding.attachment] = std::move(binding.image);
        }
        return FrameBuffer(pass, width, height, std::move(images), layers);
    }
    FrameBuffer::FrameBuffer(SwapchainAccessor swapchain, RenderPass pass) {
        if (!swapchain.data_)
            throw std::invalid_argument("Swapchain required");
        data_ =
            make_data(pass, swapchain.data_->swap_chain_extent.width, swapchain.data_->swap_chain_extent.height, 1);
        data_->swapchain = swapchain.data_;
        for (auto image : swapchain.images)
            append(data_, {image});
    }
    FrameBuffer::FrameBuffer(SwapchainAccessor swapchain, IDPickingRenderPass pass) {
        if (!swapchain.data_ || swapchain.images.size() != pass.picking_buffer.size())
            throw std::invalid_argument("Picking image count must match swapchain");
        data_ =
            make_data(pass, swapchain.data_->swap_chain_extent.width, swapchain.data_->swap_chain_extent.height, 1);
        data_->swapchain = swapchain.data_;
        for (std::size_t i = 0; i < swapchain.images.size(); ++i)
            append(data_, {swapchain.images[i], pass.picking_buffer[i]});
    }
} // namespace VSL_NAMESPACE
