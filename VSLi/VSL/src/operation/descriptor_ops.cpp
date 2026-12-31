#include <VSL/operation/descriptor_ops.hpp>
#include <VSL/vulkan/descriptor.hpp>

namespace VSL_NAMESPACE::operation {
    std::vector<vk::DescriptorSetLayoutBinding> layout_bindings(std::span<const graphic_resource::BindingPoint> points) {
        std::vector<vk::DescriptorSetLayoutBinding> bindings(points.size());
        for (size_t i = 0; i < points.size(); ++i) {
            const auto& point = points[i];
            bindings[i].binding = point.binding == UINT32_MAX ? static_cast<std::uint32_t>(i) : point.binding;
            bindings[i].descriptorType = static_cast<vk::DescriptorType>(point.binding_type);
            bindings[i].stageFlags = static_cast<vk::ShaderStageFlagBits>(point.shader_type);
            bindings[i].descriptorCount = point.amount;
        }
        return bindings;
    }

    void BindingLayoutRecipe::Initialize(impl::ResourceBindingLayoutImpl& value, impl::LogicalDeviceImpl& device) {
        create_binding_layout(device.device, value);
    }

    void BindingLayoutRecipe::Finalize(impl::ResourceBindingLayoutImpl& value, impl::LogicalDeviceImpl& device) noexcept {
        destroy_binding_layout(device.device, value);
    }

    vk::DescriptorPool create_descriptor_pool(vk::Device device, std::uint32_t max_sets, std::span<const vk::DescriptorPoolSize> sizes) {
        vk::DescriptorPoolCreateInfo info{};
        info.flags = vk::DescriptorPoolCreateFlagBits::eFreeDescriptorSet;
        info.maxSets = max_sets;
        info.poolSizeCount = static_cast<std::uint32_t>(sizes.size());
        info.pPoolSizes = sizes.data();
        return device.createDescriptorPool(info);
    }

    void destroy_descriptor_pool(vk::Device device, vk::DescriptorPool& pool) noexcept {
        if (pool)
            device.destroyDescriptorPool(pool);
        pool = nullptr;
    }

    vk::Result allocate_descriptor_sets(vk::Device device, vk::DescriptorPool pool, std::span<const vk::DescriptorSetLayout> layouts,
                                        std::span<vk::DescriptorSet> sets) {
        if (layouts.empty() || layouts.size() != sets.size() || layouts.size() > UINT32_MAX)
            throw std::invalid_argument("Invalid descriptor allocation batch");
        vk::DescriptorSetAllocateInfo info{};
        info.descriptorPool = pool;
        info.descriptorSetCount = static_cast<std::uint32_t>(layouts.size());
        info.pSetLayouts = layouts.data();
        return device.allocateDescriptorSets(&info, sets.data());
    }

    void free_descriptor_set(vk::Device device, vk::DescriptorPool pool, vk::DescriptorSet& set) noexcept {
        if (pool && set)
            (void)device.freeDescriptorSets(pool, 1, &set);
        set = nullptr;
    }

    void write_descriptor(vk::Device device, const vk::WriteDescriptorSet& write) noexcept {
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
