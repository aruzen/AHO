#include <VSL/define.hpp>
#include <VSL/vulkan/_pimpls.hpp>

#include <VSL/vulkan/surface.hpp>
#include <VSL/lifetime/native_window.hpp>

#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>

#include <memory>

#include <VSL/exceptions.hpp>

VSL_NAMESPACE::Surface::Surface(VSL_NAMESPACE::PureWindow* window, VSL_NAMESPACE::VulkanAccessor instance) {
    if (!window || !window->data_ || !window->data_->window_handle || !window->data_->native)
        throw VSL_NAMESPACE::exceptions::RuntimeException("Surface", "A live window is required");
    if (!instance.accessor || !instance.accessor->instance)
        throw VSL_NAMESPACE::exceptions::RuntimeException("Surface", "A Vulkan instance is required");
    data_ = std::make_shared<VSL_NAMESPACE::impl::SurfaceImpl>();
    data_->vulkan = instance.accessor;
    data_->window = window->data_->native;

    VkSurfaceKHR surface = VK_NULL_HANDLE;
    const auto result = glfwCreateWindowSurface(data_->vulkan->instance, data_->window->handle, nullptr, &surface);
    if (result != VK_SUCCESS) {
        const char* description = nullptr;
        const int error = glfwGetError(&description);
        throw VSL_NAMESPACE::exceptions::RuntimeException(
            "Surface", "Failed to create GLFW window surface: " + std::string(description ? description : "Unknown GLFW error") +
                           " (VkResult " + std::to_string(result) + ", GLFW " + std::to_string(error) + ")");
    }
    data_->surface = vk::SurfaceKHR(surface);
}

VSL_NAMESPACE::impl::SurfaceImpl::~SurfaceImpl() {
    if (vulkan && surface)
        vulkan->instance.destroySurfaceKHR(surface);
}
