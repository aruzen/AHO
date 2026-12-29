#include <VSL/vulkan/commands/image_readback.hpp>
#include <VSL/vulkan/commands/change_image_barrier.hpp>
#include <stdexcept>
#include <VSL/vulkan/_pimpls.hpp>
#include "../submission.hpp"

namespace VSL_NAMESPACE::command {
    ImageReadback::ImageReadback(const BufferAccessor* destination, ImageAccessor image, ImageLayout current_layout,
                                 ImageRegion region)
        : copy(destination, image, ImageLayout::TRANSFER_SRC_OPTIMAL, region, true), current_layout(current_layout) {}

    ImageReadback::ImageReadback(impl::BufferRef destination, ImageAccessor image,
                                 ImageLayout current_layout, ImageRegion region)
        : copy(destination, image, ImageLayout::TRANSFER_SRC_OPTIMAL, region, true), current_layout(current_layout) {}

    static void validate_readback_layout(ImageLayout layout) {
        switch (layout) {
            case ImageLayout::GENERAL:
            case ImageLayout::COLOR_ATTACHMENT_OPTIMAL:
            case ImageLayout::SHADER_READ_ONLY_OPTIMAL:
            case ImageLayout::TRANSFER_SRC_OPTIMAL:
            case ImageLayout::TRANSFER_DST_OPTIMAL:
            case ImageLayout::PRESENT:
                return;
            default:
                throw std::invalid_argument("Readback requires defined color image contents");
        }
    }

    ImageCopyInfo ImageReadback::Describe(ImageAccessor image, ImageLayout layout, ImageRegion region) {
        validate_readback_layout(layout);
        return CopyImageToBuffer::Describe(std::move(image), region);
    }

    void ImageReadback::invoke(CommandPool pool, CommandBuffer buffer, CommandManager manager) {
        validate_readback_layout(current_layout);
        const auto info = copy.description();
        if (copy.layout != ImageLayout::TRANSFER_SRC_OPTIMAL || !copy.host_read)
            throw std::invalid_argument("Readback copy must use TransferSrcOptimal and host visibility");
        impl::prepare_image_transfer(buffer, manager, copy.image.data_, copy.destination());
        ChangeImageBarrier(copy.image, current_layout, ImageLayout::TRANSFER_SRC_OPTIMAL, info.region.layer, 1)
            .invoke(pool, buffer, manager);
        copy.record(buffer, info);
        ChangeImageBarrier(copy.image, ImageLayout::TRANSFER_SRC_OPTIMAL, current_layout, info.region.layer, 1)
            .invoke(pool, buffer, manager);
    }
} // namespace VSL_NAMESPACE::command
