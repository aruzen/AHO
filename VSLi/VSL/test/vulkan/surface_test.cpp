#include "support/window_fixture.hpp"
#include <thread>

namespace {
    using SurfaceWindowIntegrationTest = vsl_test::WindowIntegrationTest;
    TEST_F(SurfaceWindowIntegrationTest, CreatesSurfaceForWindowAndRetainsInstance) {
        make_surface();
        ASSERT_FALSE(HasFatalFailure());
        EXPECT_EQ(surface->data_->vulkan, instance);
        EXPECT_EQ(surface->data_->window, window->data_->native);
        const auto capabilities = physical.data_->device.getSurfaceCapabilitiesKHR(surface->data_->surface);
        EXPECT_GE(capabilities.maxImageExtent.width, 64u);
        EXPECT_GE(capabilities.maxImageExtent.height, 48u);
        EXPECT_FALSE(physical.data_->device.getSurfaceFormatsKHR(surface->data_->surface).empty());
    }

    TEST_F(SurfaceWindowIntegrationTest, ClosingDropsRegistrationWithoutKeepingTheWindowDataAlive) {
        make_surface();
        ASSERT_FALSE(HasFatalFailure());
        const std::weak_ptr data = window->data_;
        const std::weak_ptr native = window->data_->native;
        auto* handle = static_cast<GLFWwindow*>(window->data_->window_handle);
        ASSERT_TRUE(window->close());
        EXPECT_FALSE(*window);
        EXPECT_TRUE(window->data_->plugins.empty());
        EXPECT_TRUE(vsl::PureWindow::WINDOWS.empty());
        window.reset();
        EXPECT_TRUE(data.expired());
        ASSERT_FALSE(native.expired());
        EXPECT_EQ(vsl::PureWindow::CollectClosedWindows(), 0u);
        EXPECT_EQ(glfwGetWindowAttrib(handle, GLFW_VISIBLE), GLFW_FALSE);
        EXPECT_THROW((vsl::Swapchain(device, surface)), std::invalid_argument);
        surface.reset();
        EXPECT_TRUE(native.expired());
        EXPECT_EQ(vsl::PureWindow::CollectClosedWindows(), 0u);
    }

    TEST_F(SurfaceWindowIntegrationTest, WorkerReleaseIsCollectedOnceOnTheWindowThread) {
        make_surface();
        ASSERT_FALSE(HasFatalFailure());
        const std::weak_ptr native = window->data_->native;
        ASSERT_TRUE(window->close());
        ASSERT_FALSE(native.expired());
        std::size_t worker_count = 0;
        std::thread worker([held = std::move(surface), &worker_count]() mutable {
            held.reset();
            worker_count = vsl::PureWindow::CollectClosedWindows();
        });
        worker.join();
        EXPECT_TRUE(native.expired());
        EXPECT_EQ(worker_count, 0u);
        EXPECT_EQ(vsl::PureWindow::CollectClosedWindows(), 1u);
        EXPECT_EQ(vsl::PureWindow::CollectClosedWindows(), 0u);
    }
} // namespace

namespace {
    TEST(SurfaceDataTest, EmptySurfaceDataCanBeDestroyedWithoutCallingVulkan) {
        auto empty = std::make_shared<vsl::impl::SurfaceImpl>();
        EXPECT_NO_THROW(empty.reset());
    }
    TEST_F(SurfaceWindowIntegrationTest, NullWindowIsRejectedBeforeNativeAccess) {
        EXPECT_THROW((vsl::Surface(nullptr, vsl::VulkanAccessor{instance})), vsl::exceptions::RuntimeException);
    }
    TEST_F(SurfaceWindowIntegrationTest, EmptyWindowDataIsRejectedBeforeGlfwAccess) {
        vsl::PureWindow empty(std::shared_ptr<vsl::PureWindow::WindowData>{});
        EXPECT_THROW((vsl::Surface(&empty, vsl::VulkanAccessor{instance})), vsl::exceptions::RuntimeException);
    }
    TEST_F(SurfaceWindowIntegrationTest, ClosedWindowIsRejectedBeforeGlfwAccess) {
        ASSERT_TRUE(window->close());
        EXPECT_THROW((vsl::Surface(&*window, vsl::VulkanAccessor{instance})), vsl::exceptions::RuntimeException);
    }
    TEST_F(SurfaceWindowIntegrationTest, EmptyInstanceIsRejectedBeforeNativeAccess) {
        EXPECT_THROW((vsl::Surface(&*window, vsl::VulkanAccessor{})), vsl::exceptions::RuntimeException);
    }
    TEST_F(SurfaceWindowIntegrationTest, NullNativeInstanceIsRejectedBeforeGlfwAccess) {
        auto empty = std::make_shared<vsl::impl::VulkanImpl<false>>();
        EXPECT_THROW((vsl::Surface(&*window, vsl::VulkanAccessor{empty})), vsl::exceptions::RuntimeException);
    }
    TEST_F(SurfaceWindowIntegrationTest, MissingPlatformExtensionThrowsWithReasonAndDoesNotRegisterAPlugin) {
        auto unsupported = std::make_shared<vsl::impl::VulkanImpl<false>>();
        std::vector<const char*> extensions{VK_KHR_SURFACE_EXTENSION_NAME};
        vk::InstanceCreateInfo info{};
#ifdef __APPLE__
        extensions.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
        info.flags = vk::InstanceCreateFlagBits::eEnumeratePortabilityKHR;
#endif
        info.enabledExtensionCount = static_cast<std::uint32_t>(extensions.size());
        info.ppEnabledExtensionNames = extensions.data();
        unsupported->instance = vk::createInstance(info);
        const auto previous_count = window->data_->plugins.size();
        const auto previous_id = window->data_->plugins_next_id;
        try {
            window->add_plugin<vsl::Surface>(vsl::VulkanAccessor{unsupported});
            ADD_FAILURE() << "Failed surface creation returned a registered plugin";
        } catch (const vsl::exceptions::RuntimeException& error) {
            const std::string reason = error.what();
            EXPECT_NE(reason.find("Surface"), std::string::npos);
            EXPECT_NE(reason.find("VkResult"), std::string::npos);
            EXPECT_NE(reason.find(std::to_string(VK_ERROR_EXTENSION_NOT_PRESENT)), std::string::npos);
            EXPECT_NE(reason.find("GLFW"), std::string::npos);
        }
        EXPECT_EQ(window->data_->plugins.size(), previous_count);
        EXPECT_EQ(window->data_->plugins_next_id, previous_id);
        make_surface();
        ASSERT_FALSE(HasFatalFailure());
        EXPECT_TRUE(static_cast<bool>(surface->data_->surface));
    }
} // namespace
