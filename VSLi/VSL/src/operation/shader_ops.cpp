#include <VSL/operation/shader_ops.hpp>

namespace VSL_NAMESPACE::operation {
    void ShaderRecipe::Initialize(impl::ShaderImpl& value, impl::LogicalDeviceImpl& device) {
        create_shader_module(device.device, value);
    }

    void ShaderRecipe::Finalize(impl::ShaderImpl& value, impl::LogicalDeviceImpl& device) noexcept {
        destroy_shader_module(device.device, value);
    }

    void create_shader_module(vk::Device device, impl::ShaderImpl& target) {
        vk::ShaderModuleCreateInfo info;
        info.codeSize = target.code.size() * sizeof(std::uint32_t);
        info.pCode = target.code.data();
        target.shader_module = device.createShaderModule(info);
        target.shader_stage_create_info.pName = target.name.c_str();
        target.shader_stage_create_info.module = target.shader_module;
    }

    void destroy_shader_module(vk::Device device, impl::ShaderImpl& target) noexcept {
        if (target.shader_module)
            device.destroyShaderModule(target.shader_module);
        target.shader_module = nullptr;
    }
} // namespace VSL_NAMESPACE::operation
