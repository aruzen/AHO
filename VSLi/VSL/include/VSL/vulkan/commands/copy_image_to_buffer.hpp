#ifndef AHO_ALL_COPY_IMAGE_TO_BUFFER_H
#define AHO_ALL_COPY_IMAGE_TO_BUFFER_H

#include "../../define.hpp"
#include "../pv.hpp"
#include "../command.hpp"

#include "../descriptor.hpp"
#include "../pipeline.hpp"

#include "../image.hpp"
#include "../buffer.hpp"

namespace VSL_NAMESPACE::command {
    struct ImageCopyInfo {
        ImageRegion region;
        data_format::Format format = data_format::UNDEFINED;
        std::size_t row_stride = 0, byte_size = 0;
    };

    struct CopyImageToBuffer : public Command {
        CopyImageToBuffer(const BufferAccessor* buffer, ImageAccessor image);
        // ミップレベル0の画素をバッファの先頭へ隙間なくコピーするコマンドを記録する。送信やCPU待機は行わない。
        // hostReadはCPUへの可視性を確保する。読み取り前には別途GPUの完了待ちが必要。
        CopyImageToBuffer(const BufferAccessor* buffer, ImageAccessor image, ImageLayout layout,
                          ImageRegion region = {}, bool host_read = false);
        CopyImageToBuffer(impl::BufferRef buffer, ImageAccessor image, ImageLayout layout,
                          ImageRegion region = {}, bool host_read = false);
        // コピー先を指定範囲に限定する。offsetは画像のtexelサイズの倍数にする。
        CopyImageToBuffer(impl::BufferRef buffer, ImageAccessor image, ImageLayout layout,
                          ImageRegion region, bool host_read, std::size_t offset, std::size_t size);

        template<MemoryType mem_type, MemoryProperty buf_mem_prop, SharingMode share_mode,
                 VSL_NAMESPACE::ImageType img_type, VSL_NAMESPACE::MemoryProperty img_mem_prop, VSL_NAMESPACE::ImageLayout layout_>
        CopyImageToBuffer(const Buffer<mem_type, buf_mem_prop, share_mode>& buffer, Image<img_type, img_mem_prop, layout_>& image,
                          ImageLayout layout = ImageLayout::GENERAL, ImageRegion region = {}, bool host_read = false);

        ImageAccessor image;
        ImageLayout layout = ImageLayout::GENERAL;
        ImageRegion region;
        bool host_read = false;

        const impl::BufferRef& destination() const& { return _destination; }
        const impl::BufferRef& destination() const&& = delete;
        static ImageCopyInfo Describe(ImageAccessor image, ImageRegion region = {});
        ImageCopyInfo description() const;
        void invoke(CommandPool pool, CommandBuffer buffer, CommandManager manager);

    private:
        friend struct ImageReadback;
        void record(CommandBuffer& buffer, const ImageCopyInfo& info) const;
        impl::BufferRef _destination;
        std::size_t _destination_offset = 0, _destination_size = 0;
    };

    template<MemoryType mem_type, MemoryProperty buf_mem_prop, SharingMode share_mode,
             VSL_NAMESPACE::ImageType img_type, VSL_NAMESPACE::MemoryProperty img_mem_prop, VSL_NAMESPACE::ImageLayout layout_>
    CopyImageToBuffer::CopyImageToBuffer(const Buffer<mem_type, buf_mem_prop, share_mode>& buffer, Image<img_type, img_mem_prop, layout_>& image,
                                         ImageLayout layout, ImageRegion region, bool host_read)
        : CopyImageToBuffer(&buffer, image, layout, region, host_read) {}
} // namespace VSL_NAMESPACE::command

#endif
