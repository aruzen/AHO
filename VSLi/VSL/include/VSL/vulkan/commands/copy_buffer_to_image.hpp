//
// Created by morimoto_hibiki on 2025/10/22.
//

#ifndef AHO_ALL_COPY_BUFFER_TO_IMAGE_H
#define AHO_ALL_COPY_BUFFER_TO_IMAGE_H

#include "../../define.hpp"
#include "../pv.hpp"
#include "../command.hpp"

#include "../pipeline.hpp"

#include "../image.hpp"
#include "../buffer.hpp"
#include "copy_image_to_buffer.hpp"

namespace VSL_NAMESPACE::command {
    struct CopyBufferToImage : public Command {
        CopyBufferToImage(ImageAccessor image, const BufferAccessor* buffer, VSL_NAMESPACE::ImageLayout layout);
        CopyBufferToImage(ImageAccessor image, const BufferAccessor* buffer, ImageLayout layout, ImageRegion region, std::size_t offset = 0);

        template<VSL_NAMESPACE::ImageType img_type, VSL_NAMESPACE::MemoryProperty img_mem_prop, VSL_NAMESPACE::ImageLayout layout_,
                 MemoryType mem_type, MemoryProperty buf_mem_prop, SharingMode share_mode>
        CopyBufferToImage(Image<img_type, img_mem_prop, layout_>& image, const Buffer<mem_type, buf_mem_prop, share_mode>& buffer);

        VSL_NAMESPACE::ImageLayout layout;
        ImageAccessor image;
        ImageRegion region;
        std::size_t offset = 0;

        const impl::BufferRef& source() const& { return _source; }
        const impl::BufferRef& source() const&& = delete;
        ImageCopyInfo description() const;
        void invoke(CommandPool pool, CommandBuffer buffer, CommandManager manager);

    private:
        friend struct ImageUpload;
        void record(CommandBuffer& buffer, const ImageCopyInfo& info) const;
        impl::BufferRef _source;
    };

    struct CopyBufferToArrayImage : public Command {
        CopyBufferToArrayImage(ImageAccessor image, const BufferAccessor* buffer, VSL_NAMESPACE::ImageLayout layout, std::uint32_t target_idx);

        template<VSL_NAMESPACE::ImageType img_type, VSL_NAMESPACE::MemoryProperty img_mem_prop, VSL_NAMESPACE::ImageLayout layout_,
                 MemoryType mem_type, MemoryProperty buf_mem_prop, SharingMode share_mode>
        CopyBufferToArrayImage(Image<img_type, img_mem_prop, layout_>& image, const Buffer<mem_type, buf_mem_prop, share_mode>& buffer, std::uint32_t target_idx);

        VSL_NAMESPACE::ImageLayout layout;
        ImageAccessor image;
        std::uint32_t target_idx{};

        const impl::BufferRef& source() const& { return _source; }
        const impl::BufferRef& source() const&& = delete;
        void invoke(CommandPool pool, CommandBuffer buffer, CommandManager manager);

    private:
        impl::BufferRef _source;
    };

    template<VSL_NAMESPACE::ImageType img_type, VSL_NAMESPACE::MemoryProperty img_mem_prop, VSL_NAMESPACE::ImageLayout layout_,
             MemoryType mem_type, MemoryProperty buf_mem_prop, SharingMode share_mode>
    CopyBufferToImage::CopyBufferToImage(Image<img_type, img_mem_prop, layout_>& image, const Buffer<mem_type, buf_mem_prop, share_mode>& buffer)
        : CopyBufferToImage(image, &buffer, layout_) {}

    template<VSL_NAMESPACE::ImageType img_type, VSL_NAMESPACE::MemoryProperty img_mem_prop, VSL_NAMESPACE::ImageLayout layout_,
             MemoryType mem_type, MemoryProperty buf_mem_prop, SharingMode share_mode>
    CopyBufferToArrayImage::CopyBufferToArrayImage(Image<img_type, img_mem_prop, layout_>& image, const Buffer<mem_type, buf_mem_prop, share_mode>& buffer, std::uint32_t target_idx)
        : CopyBufferToArrayImage(image, &buffer, layout_, target_idx) {}
} // namespace VSL_NAMESPACE::command

#endif //AHO_ALL_COPY_BUFFER_TO_IMAGE_H
