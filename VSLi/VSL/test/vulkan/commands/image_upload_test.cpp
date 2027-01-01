#include "support/vulkan_fixture.hpp"
#include <VSL/vulkan/commands/image_upload.hpp>
#include <VSL/vulkan/commands/image_readback.hpp>
#include <optional>
#include <array>

namespace {
    class ImageUploadVulkanIntegrationTest : public vsl_test::VulkanIntegrationTest {
        bool validate_vulkan() const override;
    };

    bool ImageUploadVulkanIntegrationTest::validate_vulkan() const {
        return true;
    }

    TEST_F(ImageUploadVulkanIntegrationTest, OwnsMappedSourceAfterTheCallerDropsItAndCopiesAnOffsetRegion) {
        using Image = vsl::Image<vsl::ImageType::SAMPLED | vsl::ImageType::TRANSFER_DST | vsl::ImageType::TRANSFER_SRC>;
        auto manager = make_manager();
        std::optional<Image> image(std::in_place, device, 2, 2, vsl::data_format::UNSIGNED_NORMALIZED8_RGBA);
        vsl::Buffer<vsl::MemoryType::TRANSFER_DESTINATION, vsl::MemoryProperty::HOST_VISIBLE> destination(device, std::size_t{16});
        auto destination_mapping = destination.data();
        std::weak_ptr<vsl::impl::ResourceHeader> weak_source;
        std::weak_ptr<vsl::impl::ResourceHeader> weak_image = image->data_.owner();
        {
            auto phase = manager.start_phase<vsl::ComputePhase>();
            {
                vsl::Buffer<vsl::MemoryType::TRANSFER_SOURCE, vsl::MemoryProperty::HOST_VISIBLE> source(device, std::size_t{8});
                const std::array<std::uint8_t, 8> data{0, 0, 0, 0, 19, 37, 73, 255};

                source.data().write(std::as_bytes(std::span(data)));
                weak_source = source.backend().owner();
                phase << vsl::command::ImageUpload(&source, *image, vsl::ImageLayout::UNDEFINED,
                                                   {.x = 1, .y = 1, .width = 1, .height = 1}, 4);
                EXPECT_TRUE(source.backend().use_state()->busy());
            }
            EXPECT_FALSE(weak_source.expired());
            phase << vsl::command::ImageReadback(&destination, *image, vsl::ImageLayout::SHADER_READ_ONLY_OPTIMAL);
            EXPECT_TRUE(destination.backend().use_state()->busy());
            image.reset();
            EXPECT_FALSE(weak_image.expired());
            ASSERT_EQ(phase.submit(), vsl::ComputePhase::SubmitResult::SUCCESS);
            ASSERT_TRUE(phase.completion().wait());
            EXPECT_TRUE(weak_source.expired());
            EXPECT_TRUE(weak_image.expired());
            EXPECT_FALSE(destination.backend().use_state()->busy());
        }

        const auto bytes = destination_mapping.read(16);
        for (std::size_t i = 0; i < 12; ++i)
            EXPECT_EQ(bytes[i], std::byte{});
        EXPECT_EQ(bytes[12], std::byte{19});
        EXPECT_EQ(bytes[13], std::byte{37});
        EXPECT_EQ(bytes[14], std::byte{73});
        EXPECT_EQ(bytes[15], std::byte{255});
        {
            auto phase = manager.start_phase<vsl::ComputePhase>();
            phase.submit();
            ASSERT_TRUE(phase.completion().wait());
        }
        EXPECT_TRUE(weak_source.expired());
        EXPECT_TRUE(weak_image.expired());
    }

    TEST_F(ImageUploadVulkanIntegrationTest, CancellationReleasesOnlyTheCapturedGenerations) {
        using Image = vsl::Image<vsl::ImageType::SAMPLED | vsl::ImageType::TRANSFER_DST | vsl::ImageType::TRANSFER_SRC>;
        Image image(device, 2, 2, vsl::data_format::UNSIGNED_NORMALIZED8_RGBA);
        using Storage = vsl::StagingBuffer<vsl::MemoryType::TRANSFER_DESTINATION>;
        Storage source(device, 16), destination(device, 16);
        auto manager = make_manager();
        auto phase = manager.start_phase<vsl::ComputePhase>();
        const auto work = manager.get_buffer().data_->recording_submission;
        const auto before = work->completion_resources.size();
        const auto legacy = work->resources.size();
        auto upload = vsl::command::ImageUpload(&source, image, vsl::ImageLayout::UNDEFINED);
        auto readback = vsl::command::ImageReadback(&destination, image, vsl::ImageLayout::SHADER_READ_ONLY_OPTIMAL);
        auto old_source = source;
        auto old_destination = destination;
        source = Storage(device, 16);
        destination = Storage(device, 16);
        phase << upload << readback;
        EXPECT_THROW(old_source.copy(0u), std::logic_error);
        EXPECT_THROW(old_destination.copy(0u), std::logic_error);
        EXPECT_TRUE(source.copy(0u));
        EXPECT_TRUE(destination.copy(0u));
        EXPECT_EQ(work->completion_resources.size(), before + 3);
        EXPECT_EQ(work->resources.size(), legacy);
        phase.cancel();
        EXPECT_TRUE(old_source.copy(0u));
        EXPECT_TRUE(old_destination.copy(0u));
        EXPECT_TRUE(work->completion_resources.empty());
    }

    TEST_F(ImageUploadVulkanIntegrationTest, RejectsInvalidUsageLayoutAndRangesBeforeRecording) {
        using Image = vsl::Image<vsl::ImageType::SAMPLED | vsl::ImageType::TRANSFER_DST>;
        Image image(device, 2, 2, vsl::data_format::UNSIGNED_NORMALIZED8_RGBA);
        vsl::Buffer<vsl::MemoryType::TRANSFER_SOURCE, vsl::MemoryProperty::HOST_VISIBLE> source(device, std::size_t{16});
        vsl::Buffer<vsl::MemoryType::TRANSFER_DESTINATION, vsl::MemoryProperty::HOST_VISIBLE> wrong(device, std::size_t{16});
        EXPECT_THROW((vsl::command::ImageUpload(&wrong, image, vsl::ImageLayout::UNDEFINED).copy.description()), std::invalid_argument);
        auto manager = make_manager();
        auto phase = manager.start_phase<vsl::ComputePhase>();
        EXPECT_THROW(phase << vsl::command::ImageUpload(&source, image, vsl::ImageLayout::GENERAL), std::invalid_argument);
        EXPECT_THROW(phase << vsl::command::ImageUpload(&source, image, vsl::ImageLayout::UNDEFINED, {.x = 2, .width = 1, .height = 1}), std::out_of_range);
        EXPECT_THROW(phase << vsl::command::ImageUpload(&source, image, vsl::ImageLayout::UNDEFINED, {}, 4), std::out_of_range);
        EXPECT_THROW(phase << vsl::command::ImageUpload(&source, image, vsl::ImageLayout::UNDEFINED, {.width = 1, .height = 1}, 1), std::invalid_argument);
        EXPECT_FALSE(source.backend().use_state()->busy());
        EXPECT_TRUE(manager.get_buffer().data_->recording_submission->completion_resources.empty());
        phase.cancel();
    }
} // namespace
