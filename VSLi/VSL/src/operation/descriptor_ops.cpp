#include <VSL/operation/descriptor_ops.hpp>

namespace VSL_NAMESPACE::operation {
    void BindingLayoutRecipe::Initialize(impl::ResourceBindingLayoutImpl& value, impl::LogicalDeviceImpl& device) {
        create_binding_layout(device.device, value);
    }

    void BindingLayoutRecipe::Finalize(impl::ResourceBindingLayoutImpl& value, impl::LogicalDeviceImpl& device) noexcept {
        destroy_binding_layout(device.device, value);
    }

    void write_descriptor(vk::Device device, const vk::WriteDescriptorSet& write) {
        device.updateDescriptorSets(write, {});
    }

    void create_binding_layout(vk::Device device, impl::ResourceBindingLayoutImpl& target) {
        vk::DescriptorSetLayoutCreateInfo info;
        info.bindingCount = static_cast<std::uint32_t>(target.layout_bindings.size());
        info.pBindings = target.layout_bindings.data();
        target.layout = device.createDescriptorSetLayout(info);
    }

    void destroy_binding_layout(vk::Device device, impl::ResourceBindingLayoutImpl& target) noexcept {
        if (target.layout)
            device.destroyDescriptorSetLayout(target.layout);
        target.layout = nullptr;
    }
} // namespace VSL_NAMESPACE::operation
