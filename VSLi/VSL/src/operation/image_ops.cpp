#include <VSL/operation/image_ops.hpp>

#include "../vulkan/image_format.hpp"

#include <bit>
#include <cstdint>
#include <stdexcept>

namespace VSL_NAMESPACE::operation {
    void ImageRecipe::Validate(const Request& request) {
        if (!request.width || !request.height || !request.count || request.format == vk::Format::eUndefined)
            throw std::invalid_argument("Invalid image extent/format");
        const auto samples = static_cast<std::uint32_t>(request.samples);
        if (!std::has_single_bit(samples) || samples > 64)
            throw std::invalid_argument("Invalid image sample count");
    }

    void ImageRecipe::Initialize(impl::ImageImpl& value, impl::LogicalDeviceImpl& device) {
        allocate_image(value, device, value.usage, value.layout, value.properties);
        create_image_view(device.device, value);
    }

    void ImageRecipe::Finalize(impl::ImageImpl& value, impl::LogicalDeviceImpl& device) noexcept {
        destroy_image(device.device, value);
    }

    void SwapchainImageRecipe::Validate(const Request& request) {
        if (!request.image || !request.swapchain || !request.width || !request.height || request.format == vk::Format::eUndefined)
            throw std::invalid_argument("Invalid swapchain image request");
    }

    void SwapchainImageRecipe::Initialize(impl::ImageImpl& value, impl::LogicalDeviceImpl& device) {
        create_image_view(device.device, value);
    }

    void SwapchainImageRecipe::Finalize(impl::ImageImpl& value, impl::LogicalDeviceImpl& device) noexcept {
        // memoryを持たない実体ではnative Imageを破棄せず、viewだけを破棄する。
        destroy_image(device.device, value);
    }

    void SamplerRecipe::Validate(const Request& request) {
        if (request.sampling < SamplingMode::NEAREST || request.sampling > SamplingMode::LINEAR ||
            request.edge < EdgeMode::REPEAT || request.edge > EdgeMode::MIRROR_CLAMP_TO_EDGE)
            throw std::invalid_argument("Invalid sampler request");
    }

    void SamplerRecipe::Initialize(impl::SamplerImpl& value, impl::LogicalDeviceImpl& device) {
        create_sampler(value, device, value.sampling, value.edge);
    }

    void SamplerRecipe::Finalize(impl::SamplerImpl& value, impl::LogicalDeviceImpl& device) noexcept {
        destroy_sampler(device.device, value);
    }

    void allocate_image(impl::ImageImpl& target, impl::LogicalDeviceImpl& device, ImageType type,
                        ImageLayout layout, MemoryProperty mem_property) {
        vk::ImageCreateInfo image_info;
        image_info.imageType = vk::ImageType::e2D;
        image_info.format = target.format;
        image_info.extent = vk::Extent3D{target.width, target.height, 1};
        image_info.mipLevels = 1;
        image_info.arrayLayers = target.count;
        image_info.samples = static_cast<vk::SampleCountFlagBits>(target.samples);
        image_info.tiling = vk::ImageTiling::eOptimal;
        image_info.usage = static_cast<vk::ImageUsageFlagBits>(type);
        image_info.initialLayout = static_cast<vk::ImageLayout>(layout);

        auto image = device.device.createImageUnique(image_info);
        const auto requirements = device.device.getImageMemoryRequirements(*image);

        vk::MemoryAllocateInfo alloc_info;
        alloc_info.allocationSize = requirements.size;
        alloc_info.memoryTypeIndex = impl::helper::find_memory_type(device, requirements.memoryTypeBits,
                                                                    static_cast<vk::MemoryPropertyFlagBits>(mem_property));
        target.memory = device.device.allocateMemory(alloc_info);
        device.device.bindImageMemory(*image, target.memory, 0);
        target.image = image.release();
    }

    void create_image_view(vk::Device device, impl::ImageImpl& target) {
        vk::ImageViewCreateInfo view_info;
        view_info.image = target.image;
        view_info.viewType = target.count == 1 ? vk::ImageViewType::e2D : vk::ImageViewType::e2DArray;
        view_info.format = target.format;
        view_info.components.r = vk::ComponentSwizzle::eIdentity;
        view_info.components.g = vk::ComponentSwizzle::eIdentity;
        view_info.components.b = vk::ComponentSwizzle::eIdentity;
        view_info.components.a = vk::ComponentSwizzle::eIdentity;
        view_info.subresourceRange.aspectMask = impl::helper::image_aspects(target.format);
        view_info.subresourceRange.baseMipLevel = 0;
        view_info.subresourceRange.levelCount = 1;
        view_info.subresourceRange.baseArrayLayer = 0;
        view_info.subresourceRange.layerCount = target.count;
        target.view = device.createImageView(view_info);
    }

    void destroy_image(vk::Device device, impl::ImageImpl& target) noexcept {
        device.destroy(target.view);
        if (target.memory) {
            device.destroy(target.image);
            device.free(target.memory);
        }
        target.view = nullptr;
        target.image = nullptr;
        target.memory = nullptr;
    }

    void create_sampler(impl::SamplerImpl& target, impl::LogicalDeviceImpl& device, SamplingMode sampling, EdgeMode edge) {
        vk::SamplerCreateInfo sampler_info;
        sampler_info.magFilter = static_cast<vk::Filter>(sampling);
        sampler_info.minFilter = static_cast<vk::Filter>(sampling);
        sampler_info.addressModeU = static_cast<vk::SamplerAddressMode>(edge);
        sampler_info.addressModeV = static_cast<vk::SamplerAddressMode>(edge);
        sampler_info.addressModeW = static_cast<vk::SamplerAddressMode>(edge);

        sampler_info.anisotropyEnable = sampling != SamplingMode::NEAREST;
        if (not device.parent_device->props)
            device.parent_device->make_props();
        sampler_info.maxAnisotropy = device.parent_device->props->limits.maxSamplerAnisotropy;

        // FIXME: Formatで変えないと
        sampler_info.borderColor = vk::BorderColor::eFloatTransparentBlack;
        sampler_info.unnormalizedCoordinates = false;

        sampler_info.compareEnable = false;
        sampler_info.compareOp = vk::CompareOp::eAlways;

        sampler_info.mipmapMode = vk::SamplerMipmapMode::eLinear;
        sampler_info.mipLodBias = 0.0f;
        sampler_info.minLod = 0.0f;
        sampler_info.maxLod = 0.0f;

        target.sampler = device.device.createSampler(sampler_info);
    }

    void destroy_sampler(vk::Device device, impl::SamplerImpl& target) noexcept {
        device.destroy(target.sampler);
        target.sampler = nullptr;
    }
} // namespace VSL_NAMESPACE::operation
