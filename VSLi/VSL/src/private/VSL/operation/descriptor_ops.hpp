#pragma once
#include <VSL/vulkan/_pimpls.hpp>

namespace VSL_NAMESPACE::graphic_resource {
    struct BindingPoint;
}

// 公開facadeと寿命管理から独立したdescriptorのnative操作。
// 親ownerはたどらず、引数で渡したDeviceを使う。引数の検査・資源保持は呼び出し側で行う。
namespace VSL_NAMESPACE::operation {
    // lifetime::construct_with/destroy_withへ渡すrecipe。contextは親Device。
    // 実体はbindingの並びから構築しておく。Finalizeは部分初期化の状態からも呼ばれる。
    struct BindingLayoutRecipe {
        static void Initialize(impl::ResourceBindingLayoutImpl& value, impl::LogicalDeviceImpl& device);
        static void Finalize(impl::ResourceBindingLayoutImpl& value, impl::LogicalDeviceImpl& device) noexcept;
    };
    std::vector<vk::DescriptorSetLayoutBinding> layout_bindings(std::span<const graphic_resource::BindingPoint> points);

    vk::DescriptorPool create_descriptor_pool(vk::Device device, std::uint32_t max_sets, std::span<const vk::DescriptorPoolSize> sizes);
    void destroy_descriptor_pool(vk::Device device, vk::DescriptorPool& pool) noexcept;
    vk::Result allocate_descriptor_sets(vk::Device device, vk::DescriptorPool pool, std::span<const vk::DescriptorSetLayout> layouts,
                                        std::span<vk::DescriptorSet> sets);
    void free_descriptor_set(vk::Device device, vk::DescriptorPool pool, vk::DescriptorSet& set) noexcept;
    void write_descriptor(vk::Device device, const vk::WriteDescriptorSet& write) noexcept;

    // target.layout_bindingsからdescriptor set layoutを作る。
    void create_binding_layout(vk::Device device, impl::ResourceBindingLayoutImpl& target);
    // descriptor set layoutを破棄してhandleを空にする。
    void destroy_binding_layout(vk::Device device, impl::ResourceBindingLayoutImpl& target) noexcept;
} // namespace VSL_NAMESPACE::operation
