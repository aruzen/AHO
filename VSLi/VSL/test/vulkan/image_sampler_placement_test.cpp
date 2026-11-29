#include "support/vulkan_fixture.hpp"
#include <VSL/lifetime/resource_arena.hpp>
#include <VSL/operation/image_ops.hpp>
#include <VSL/storage/layout.hpp>
#include <VSL/vulkan/image.hpp>
#include <VSL/vulkan/sampler.hpp>

#include <array>

namespace {
    namespace lifetime = vsl::lifetime;
    namespace storage = vsl::storage;

    class ImageSamplerPlacementVulkanIntegrationTest : public vsl_test::VulkanIntegrationTest {
        bool validate_vulkan() const override;
    };

    // 同じDeviceで一緒に破棄するImageとSamplerを一つのarenaへ置いた構成。
    struct PlacedPair {
        lifetime::PublishedArena arena;
        vsl::ImageAccessor image;
        vsl::SamplerAccessor sampler;
    };

    PlacedPair place_pair(const vsl::LogicalDeviceAccessor& device);

    bool ImageSamplerPlacementVulkanIntegrationTest::validate_vulkan() const {
        return true;
    }

    PlacedPair place_pair(const vsl::LogicalDeviceAccessor& device) {
        const auto layout = storage::plan_layout(std::array{storage::footprint_of<vsl::impl::ImageImpl>(), storage::footprint_of<vsl::impl::SamplerImpl>()});
        if (!layout)
            throw std::logic_error("Image and sampler plan failed");
        auto builder = lifetime::ArenaBuilder::Create(device.data_, layout->slots);
        if (!builder)
            throw std::logic_error("Image and sampler arena reservation failed");
        const vsl::impl::ImageRequest request{.usage = vsl::ImageType::SAMPLED | vsl::ImageType::TRANSFER_DST, .properties = vsl::MemoryProperty::DEVICE_LOCAL, .layout = vsl::ImageLayout::UNDEFINED, .width = 4, .height = 4, .count = 1, .format = vk::Format::eR8G8B8A8Unorm};
        if (!builder->emplace<vsl::impl::ImageImpl, vsl::operation::ImageRecipe>(0, request) ||
            !builder->emplace<vsl::impl::SamplerImpl, vsl::operation::SamplerRecipe>(1, vsl::impl::SamplerRequest{vsl::SamplingMode::NEAREST}))
            throw std::logic_error("Image and sampler arena construction failed");
        auto published = std::move(*builder).publish();
        if (!published)
            throw std::logic_error("Image and sampler arena publication failed");
        const auto block = published->block(layout->slots);
        if (!block)
            throw std::logic_error("Image and sampler arena plan mismatch");
        PlacedPair result{.arena = std::move(*published)};
        result.image.data_ = vsl::impl::ImageRef(block->at<vsl::impl::ImageImpl>(layout->slots[0].offset), result.arena.owner());
        result.sampler.data_ = vsl::impl::SamplerRef(block->at<vsl::impl::SamplerImpl>(layout->slots[1].offset), result.arena.owner());
        return result;
    }

    TEST_F(ImageSamplerPlacementVulkanIntegrationTest, DirectImagesAndSamplersKeepOnlyTheirDeviceInTheHeader) {
        std::weak_ptr<vsl::impl::ResourceHeader> owner;
        vsl::LogicalDeviceAccessor parent;
        {
            vsl::Image<vsl::ImageType::SAMPLED | vsl::ImageType::TRANSFER_DST> image(device, 4, 4, vsl::data_format::UNSIGNED_INT8_RGBA);
            vsl::Sampler sampler(device, vsl::SamplingMode::NEAREST);
            ASSERT_TRUE(image.data_->image && image.data_->view && sampler.data_->sampler);
            EXPECT_NE(image.data_.owner(), sampler.data_.owner());
            EXPECT_EQ(sampler.data_.owner()->device, device.data_);
            owner = image.data_.owner();
            parent = image.get_device();
        }
        // 親Deviceだけを取り出した値は、Imageの所有単位を延命しない。
        EXPECT_TRUE(owner.expired());
        EXPECT_EQ(parent.data_, device.data_);
    }

    TEST_F(ImageSamplerPlacementVulkanIntegrationTest, ImagesAndSamplersShareOneArenaOwner) {
        std::weak_ptr<vsl::impl::ResourceHeader> owner;
        vsl::SamplerAccessor kept;
        {
            auto pair = place_pair(device);
            ASSERT_TRUE(pair.image.data_->image && pair.image.data_->view && pair.sampler.data_->sampler);
            EXPECT_EQ(pair.image.data_.owner(), pair.sampler.data_.owner());
            EXPECT_EQ(pair.image.get_device().data_, device.data_);
            EXPECT_EQ(pair.image.get_usage(), vsl::ImageType::SAMPLED | vsl::ImageType::TRANSFER_DST);
            owner = pair.arena.owner();
            kept = pair.sampler;
        }
        // 一つの実体への参照が残る間は、arena全体を保持する。
        EXPECT_FALSE(owner.expired());
        kept = {};
        EXPECT_TRUE(owner.expired());
    }
} // namespace
