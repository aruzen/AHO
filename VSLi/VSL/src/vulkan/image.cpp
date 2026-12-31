#include <VSL/define.hpp>

#include <VSL/vulkan/_pimpls.hpp>
#include <VSL/exceptions.hpp>

#include <VSL/vulkan/image.hpp>

#include <utility>
#include <stdexcept>
#include "image_format.hpp"
#include <VSL/operation/image_ops.hpp>
#include <VSL/lifetime/direct.hpp>
#include <VSL/vulkan/phase.hpp>
#include <VSL/vulkan/command.hpp>
#include <VSL/vulkan/commands/change_image_barrier.hpp>
#include <VSL/vulkan/commands/copy_buffer_to_image.hpp>
#include <VSL/vulkan/buffer_and_image_accessor.hpp>

size_t VSL_NAMESPACE::ImageAccessor::size() {
    return std::size_t(data_->width) * data_->height * data_->count * convert((data_format::FormatTypes)data_->format).size();
}

VSL_NAMESPACE::impl::ImageRef
VSL_NAMESPACE::ImageAccessor::MakeImage(VSL_NAMESPACE::ImageType type,
                                        VSL_NAMESPACE::MemoryProperty prop,
                                        VSL_NAMESPACE::ImageLayout layout,
                                        VSL_NAMESPACE::LogicalDeviceAccessor device,
                                        std::uint32_t width,
                                        std::uint32_t height,
                                        VSL_NAMESPACE::data_format::Format format,
                                        std::uint32_t count, SampleCount samples) {
    if (!device.data_ || !width || !height || !count || format.type() == data_format::FormatTypes::UNDEFINED)
        throw std::invalid_argument("Invalid image device/extent/format");
    const auto sample_bits = static_cast<std::uint32_t>(samples);
    if (!sample_bits || sample_bits > 64 || (sample_bits & (sample_bits - 1)))
        throw std::invalid_argument("Invalid image sample count");
    const impl::ImageRequest request{.usage = type, .properties = prop, .layout = layout, .width = width, .height = height, .count = count, .format = static_cast<vk::Format>(format.type()), .samples = samples};
    // 親Deviceを持つheaderと実体1つを1回の確保で作る。初期化の失敗は同じrecipeで回収する。
    auto placed = lifetime::make_direct<impl::ImageImpl, operation::ImageRecipe>(impl::ResourceHeader{device.data_}, request);
    return impl::ImageRef(*placed.value, std::move(placed.owner));
}

void VSL_NAMESPACE::ImageAccessor::TransformLayout(VSL_NAMESPACE::CommandManager manager, impl::ImageRef data,
                                                   VSL_NAMESPACE::ImageLayout old_layout, VSL_NAMESPACE::ImageLayout new_layout) {
    auto phase = manager.start_phase<ComputePhase>();
    phase << command::ChangeImageBarrier(ImageAccessor{std::move(data)}, old_layout, new_layout);
}

bool VSL_NAMESPACE::ImageAccessor::copy_by_buffer(CommandManager manager, BufferAccessor* buf, VSL_NAMESPACE::ImageLayout layout, std::uint32_t target_idx) {
    auto phase = manager.start_phase<ComputePhase>();
    phase << command::CopyBufferToArrayImage(*this, buf, layout, target_idx);
    return true;
}

VSL_NAMESPACE::data_format::Format VSL_NAMESPACE::ImageAccessor::get_format() const {
    const auto type = static_cast<data_format::FormatTypes>(data_->format);
    const auto format = data_format::convert(type);
    return format.type() == data_format::FormatTypes::UNDEFINED ? data_format::Format(type, 0) : format;
}

VSL_NAMESPACE::LogicalDeviceAccessor VSL_NAMESPACE::ImageAccessor::get_device() const {
    if (!data_)
        throw std::invalid_argument("Image is empty");
    // headerのDeviceだけを複製し、所有単位への参照は渡さない。
    return {data_.owner()->device};
}

VSL_NAMESPACE::ImageType VSL_NAMESPACE::ImageAccessor::get_usage() const {
    if (!data_)
        throw std::invalid_argument("Image is empty");
    return data_->usage;
}
