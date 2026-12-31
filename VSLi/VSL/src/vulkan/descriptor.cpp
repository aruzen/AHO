//
// Created by morimoto_hibiki on 2025/06/09.
//
#include <VSL/lifetime/direct.hpp>
#include <VSL/operation/descriptor_ops.hpp>
#include <VSL/define.hpp>

#include <VSL/storage/buffer_impl.hpp>
#include <VSL/exceptions.hpp>

#include <VSL/vulkan/descriptor.hpp>
#include <VSL/vulkan/descriptor_set_manager.hpp>

#include <utility>
#include <ranges>

namespace {
    void validate_pool(const std::shared_ptr<VSL_NAMESPACE::impl::GraphicResourcePoolImpl>& pool) {
        if (!pool || !pool->descriptor_pool)
            throw std::logic_error("Descriptor pool has been destroyed");
        std::erase_if(pool->resources, [](const auto& resource) { return resource.expired(); });
    }
    void validate_layout(const std::shared_ptr<VSL_NAMESPACE::impl::GraphicResourcePoolImpl>& pool,
                         const VSL_NAMESPACE::graphic_resource::BindingLayout& layout) {
        if (!layout.data_ || layout.data_.owner()->device != pool->device)
            throw std::invalid_argument("Descriptor layout device mismatch");
    }
    void validate_resource(const std::shared_ptr<VSL_NAMESPACE::impl::GraphicResourceImpl>& resource) {
        if (!resource || !resource->pool || !resource->pool->descriptor_pool || !resource->descriptor_set)
            throw std::logic_error("Descriptor resource has been destroyed");
    }

    vk::WriteDescriptorSet prepare_write(const std::shared_ptr<VSL_NAMESPACE::impl::GraphicResourceImpl>& resource,
                                         size_t binding, std::optional<VSL_NAMESPACE::graphic_resource::Type> type) {
        validate_resource(resource);
        if (binding > UINT32_MAX)
            throw std::out_of_range("Descriptor binding exceeds uint32_t");
        vk::WriteDescriptorSet write{};
        write.dstBinding = static_cast<std::uint32_t>(binding);
        write.descriptorCount = 1;
        if (type) {
            write.descriptorType = static_cast<vk::DescriptorType>(*type);
        } else {
            if (!resource->layout)
                throw VSL_NAMESPACE::exceptions::RuntimeException("LayoutNotFound", "Layout not found!");
            const auto& bindings = resource->layout->layout_bindings;
            const auto found = std::ranges::find(bindings, binding, &vk::DescriptorSetLayoutBinding::binding);
            if (found == bindings.end())
                throw VSL_NAMESPACE::exceptions::RuntimeException("BindingNotFound", "Descriptor binding not found!");
            write.descriptorType = found->descriptorType;
        }
        return write;
    }
} // namespace

VSL_NAMESPACE::graphic_resource::BindingLayout::BindingLayout(VSL_NAMESPACE::LogicalDeviceAccessor device,
                                                              VSL_NAMESPACE::graphic_resource::Type binding_type,
                                                              VSL_NAMESPACE::ShaderFlag shader_type)
    : BindingLayout(device, 0, binding_type, shader_type, 1) {}

VSL_NAMESPACE::graphic_resource::BindingLayout::BindingLayout(impl::BindingLayoutRef storage) : data_(std::move(storage)) {
    // 実体と所有単位・親Deviceの両方が必要。ownerのない参照は確保時にDeviceを解決できない。
    if (!data_ || !data_->layout || !data_.owner() || !data_.owner()->device)
        throw std::invalid_argument("Placed descriptor layout requires an entity, an owner and a device");
}

VSL_NAMESPACE::graphic_resource::BindingLayout::BindingLayout(LogicalDeviceAccessor device, size_t binding,
                                                              Type binding_type, ShaderFlag shader_type, size_t amount)
    : BindingLayout(device, std::vector<BindingPoint>{{binding == size_t(-1) || binding == UINT32_MAX ? 0u : static_cast<std::uint32_t>(binding),
                                                       binding_type, shader_type, static_cast<std::uint32_t>(amount)}}) {}

VSL_NAMESPACE::graphic_resource::BindingLayout::BindingLayout(VSL_NAMESPACE::LogicalDeviceAccessor device,
                                                              const std::vector<BindingPoint>& points) {
    if (!device.data_ || !device.data_->device)
        throw std::invalid_argument("Descriptor layout requires a device");
    std::vector<vk::DescriptorSetLayoutBinding> bindings(points.size());
    for (size_t i = 0; i < points.size(); i++) {
        auto& point = points[i];
        bindings[i].binding = point.binding == (std::uint32_t)-1 ? (std::uint32_t)i : point.binding;
        bindings[i].descriptorType = (vk::DescriptorType)point.binding_type;
        bindings[i].stageFlags = (vk::ShaderStageFlagBits)point.shader_type;
        bindings[i].descriptorCount = point.amount;
    }
    // 親Deviceを持つheaderと実体1つを1回の確保で作る。初期化の失敗は同じrecipeで回収する。
    auto placed = lifetime::make_direct<impl::ResourceBindingLayoutImpl, operation::BindingLayoutRecipe>(impl::ResourceHeader{device.data_}, std::move(bindings));
    data_ = impl::BindingLayoutRef(*placed.value, std::move(placed.owner));
}

VSL_NAMESPACE::graphic_resource::BindingLayout::BindingLayout(LogicalDeviceAccessor device,
                                                              std::initializer_list<BindingPoint> points)
    : BindingLayout(device, std::vector<BindingPoint>(points.begin(), points.end())) {}

std::vector<VSL_NAMESPACE::graphic_resource::BindingPoint> VSL_NAMESPACE::graphic_resource::BindingLayout::get_binding_points() const {
    std::vector<BindingPoint> result;

    result.resize(this->data_->layout_bindings.size());
    for (size_t i = 0; i < result.size(); i++) {
        auto& binding = this->data_->layout_bindings[i];
        result[i].binding = binding.binding == (std::uint32_t)-1 ? (std::uint32_t)i : binding.binding;
        result[i].binding_type = (Type)binding.descriptorType;
        result[i].shader_type = (ShaderFlag)((uint32_t)binding.stageFlags);
        result[i].amount = binding.descriptorCount;
    }
    return result;
}

VSL_NAMESPACE::graphic_resource::ManagerInterface* VSL_NAMESPACE::graphic_resource::Pool::get_manager() {
    auto identity = data_ ? data_->manager.lock() : nullptr;
    return identity ? identity->manager : nullptr;
}

std::tuple<bool, VSL_NAMESPACE::graphic_resource::Resource>
VSL_NAMESPACE::graphic_resource::Pool::bind(VSL_NAMESPACE::graphic_resource::BindingLayout layout) {
    validate_pool(data_);
    validate_layout(data_, layout);
    auto result = impl::GraphicResourceImpl::Create(data_, layout.data_);
    data_->resources.reserve(data_->resources.size() + 1);
    vk::DescriptorSetAllocateInfo alloc_info;
    alloc_info.descriptorPool = data_->descriptor_pool;
    alloc_info.descriptorSetCount = 1;
    alloc_info.pSetLayouts = &layout.data_->layout;

    if (data_->device->device.allocateDescriptorSets(&alloc_info, &result->descriptor_set) != vk::Result::eSuccess) {
        return {false, {}};
    }
    data_->resources.push_back(result);
    return {true, {result}};
}

std::tuple<bool, std::vector<VSL_NAMESPACE::graphic_resource::Resource>>
VSL_NAMESPACE::graphic_resource::Pool::bind(size_t n, VSL_NAMESPACE::graphic_resource::BindingLayout layout) {
    validate_pool(data_);
    validate_layout(data_, layout);
    return bind(std::vector(n, layout));
}

std::tuple<bool, std::vector<VSL_NAMESPACE::graphic_resource::Resource>>
VSL_NAMESPACE::graphic_resource::Pool::bind(std::vector<VSL_NAMESPACE::graphic_resource::BindingLayout> layouts) {
    validate_pool(data_);
    for (const auto& layout : layouts)
        validate_layout(data_, layout);
    if (layouts.empty())
        return {true, {}};
    std::tuple<bool, std::vector<VSL_NAMESPACE::graphic_resource::Resource>> result{true, {}};
    auto& [check, resources] = result;
    resources.resize(layouts.size());

    for (size_t i = 0; i < resources.size(); i++) {
        auto& r = resources[i];
        r.data_ = impl::GraphicResourceImpl::Create(data_, layouts[i].data_);
    }

    auto vk_layouts = layouts | std::views::transform([](const BindingLayout& layout) { return layout.data_->layout; }) | std::ranges::to<std::vector>();
    vk::DescriptorSetAllocateInfo alloc_info;
    alloc_info.descriptorPool = data_->descriptor_pool;
    alloc_info.descriptorSetCount = vk_layouts.size();
    alloc_info.pSetLayouts = vk_layouts.data();

    data_->resources.reserve(data_->resources.size() + layouts.size());
    std::vector<vk::DescriptorSet> descriptor_sets(vk_layouts.size());
    if (data_->device->device.allocateDescriptorSets(&alloc_info, descriptor_sets.data()) != vk::Result::eSuccess)
        return {false, {}};
    for (size_t i = 0; i < descriptor_sets.size(); i++) {
        resources[i].data_->descriptor_set = descriptor_sets[i];
        data_->resources.push_back(resources[i].data_);
    }
    return result;
}

VSL_NAMESPACE::impl::GraphicResourcePoolImpl::~GraphicResourcePoolImpl() {
    device->device.destroyDescriptorPool(descriptor_pool);
}

VSL_NAMESPACE::graphic_resource::Pool VSL_NAMESPACE::graphic_resource::Resource::get_pool() {
    return {data_->pool};
}

void VSL_NAMESPACE::graphic_resource::Resource::update(const VSL_NAMESPACE::BufferAccessor* buffer, size_t binding, std::optional<Type> type,
                                                       size_t offset, std::optional<size_t> size) {
    auto write = prepare_write(data_, binding, type);
    if (!buffer || !buffer->backend() || !buffer->backend().owner() || buffer->backend().owner()->device != data_->pool->device)
        throw std::invalid_argument("Descriptor buffer device mismatch");
    const auto storage = buffer->backend();
    const bool uniform = write.descriptorType == vk::DescriptorType::eUniformBuffer || write.descriptorType == vk::DescriptorType::eUniformBufferDynamic;
    const bool storage_buffer = write.descriptorType == vk::DescriptorType::eStorageBuffer || write.descriptorType == vk::DescriptorType::eStorageBufferDynamic;
    if ((!uniform && !storage_buffer) || !contain(storage->usage, uniform ? MemoryType::UNIFORM_BUFFER : MemoryType::STORAGE_BUFFER))
        throw std::invalid_argument("Descriptor buffer type/usage mismatch");
    const auto buffer_size = storage->requirement_size;
    if (offset >= buffer_size)
        throw VSL_NAMESPACE::exceptions::RuntimeException("BufferRange", "Buffer descriptor range starts outside the buffer");
    const vk::DeviceSize range = size ? *size : buffer_size - offset;
    if (range == 0 || (range != VK_WHOLE_SIZE && range > buffer_size - offset))
        throw VSL_NAMESPACE::exceptions::RuntimeException("BufferRange", "Buffer descriptor range is empty or exceeds the buffer");

    vk::DescriptorBufferInfo buffer_info;
    buffer_info.buffer = storage->buffer;
    buffer_info.offset = offset;
    buffer_info.range = range;

    write.pBufferInfo = &buffer_info;
    data_->write(write, {{{storage.use_state(), {}}, {}, {}}});
}

void VSL_NAMESPACE::graphic_resource::Resource::update(VSL_NAMESPACE::ImageAccessor image, size_t binding, std::optional<Type> type) {
    auto write = prepare_write(data_, binding, type);
    if (!image.data_ || !image.data_.owner() || image.data_.owner()->device != data_->pool->device)
        throw std::invalid_argument("Descriptor image device mismatch");
    vk::DescriptorImageInfo image_info;
    image_info.imageView = image.data_->view;
    image_info.imageLayout = vk::ImageLayout::eGeneral;

    const bool valid = (write.descriptorType == vk::DescriptorType::eSampledImage && contain(image.data_->usage, ImageType::SAMPLED)) ||
                       (write.descriptorType == vk::DescriptorType::eStorageImage && contain(image.data_->usage, ImageType::STORAGE)) ||
                       (write.descriptorType == vk::DescriptorType::eInputAttachment && contain(image.data_->usage, ImageType::INPUT_ATTACHMENT));
    if (!valid)
        throw std::invalid_argument("Descriptor image type/usage mismatch");
    write.pImageInfo = &image_info;
    data_->write(write, {{{}, image.data_.owner(), {}}});
}

void VSL_NAMESPACE::graphic_resource::Resource::update(VSL_NAMESPACE::ImageAccessor image, SamplerAccessor sampler,
                                                       size_t binding, std::optional<Type> type) {
    auto write = prepare_write(data_, binding, type);
    if (!image.data_ || !image.data_.owner() || image.data_.owner()->device != data_->pool->device)
        throw std::invalid_argument("Descriptor image device mismatch");
    vk::DescriptorImageInfo image_info;
    image_info.imageView = image.data_->view;
    image_info.imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
    if (!sampler.data_ || !sampler.data_.owner() || sampler.data_.owner()->device != data_->pool->device)
        throw std::invalid_argument("Descriptor sampler device mismatch");
    image_info.sampler = sampler.data_->sampler;

    write.pImageInfo = &image_info;
    // 分離した binding でもこの overload を使える。Vulkan が参照する側だけを保持する。
    if (write.descriptorType == vk::DescriptorType::eSampler) {
        data_->write(write, {{{}, {}, sampler.data_.owner()}});
        return;
    }
    if (!contain(image.data_->usage, ImageType::SAMPLED))
        throw std::invalid_argument("Descriptor texture usage mismatch");
    if (write.descriptorType == vk::DescriptorType::eSampledImage)
        data_->write(write, {{{}, image.data_.owner(), {}}});
    else if (write.descriptorType == vk::DescriptorType::eCombinedImageSampler)
        data_->write(write, {{{}, image.data_.owner(), sampler.data_.owner()}});
    else
        throw std::invalid_argument("Descriptor texture type mismatch");
}

namespace VSL_NAMESPACE {
    std::shared_ptr<ResourceUseGroup> graphic_resource::Resource::resource_use() const {
        validate_resource(data_);
        return {data_, &data_->use};
    }

    void graphic_resource::Resource::require_complete() const {
        validate_resource(data_);
        data_->require_complete();
    }

    impl::GraphicResourceImpl::GraphicResourceImpl(std::shared_ptr<GraphicResourcePoolImpl> parent, BindingLayoutRef schema)
        : pool(std::move(parent)), layout(std::move(schema)), use(*layout) {}

    std::shared_ptr<impl::GraphicResourceImpl> impl::GraphicResourceImpl::Create(std::shared_ptr<GraphicResourcePoolImpl> parent, BindingLayoutRef schema) {
        auto set = std::make_shared<GraphicResourceImpl>(std::move(parent), std::move(schema));
        set->use._set = set;
        return set;
    }

    void impl::GraphicResourceImpl::require_complete() const {
        for (const auto& binding : use._bindings)
            if (binding.elements.size() != binding.count)
                throw std::logic_error("Typed descriptor set has uninitialized bindings");
    }

    void impl::GraphicResourceImpl::invalidate() noexcept {
        descriptor_set = nullptr;
        use._fixed.reset();
        use._bindings.clear();
    }

    void impl::GraphicResourceImpl::write(vk::WriteDescriptorSet write, std::vector<DescriptorElement> elements) {
        use.require_idle();
        if (!descriptor_set || !pool || !pool->descriptor_pool)
            throw std::logic_error("Descriptor resource has been destroyed");
        const auto binding = std::ranges::find(use._bindings, write.dstBinding, &ResourceUseGroup::Binding::number);
        if (binding == use._bindings.end() || vk::DescriptorType(binding->type) != write.descriptorType || elements.size() > binding->count)
            throw std::invalid_argument("Descriptor binding does not match layout");
        if (elements.empty() || elements.size() != write.descriptorCount || write.dstArrayElement)
            throw std::invalid_argument("Invalid descriptor array write");
        const auto& self = use._set;
        const auto cyclic = [&](const std::shared_ptr<void>& owner) {
            return !owner.owner_before(self) && !self.owner_before(owner);
        };
        for (const auto& entry : elements)
            if (cyclic(entry.use.owner) || cyclic(entry.use.state) || cyclic(entry.storage) || cyclic(entry.sampler))
                throw std::invalid_argument("Descriptor cannot own itself");

        // 通常の update は配列の先頭だけを書き換える。残りの要素の所有と状態を維持する。
        auto& current = binding->elements;
        if (elements.size() < current.size())
            elements.insert(elements.end(), current.begin() + elements.size(), current.end());
        write.dstSet = descriptor_set;
        operation::write_descriptor(pool->device->device, write);
        current.swap(elements);
        use._fixed.reset();
    }
} // namespace VSL_NAMESPACE

VSL_NAMESPACE::impl::GraphicResourceImpl::~GraphicResourceImpl() {
    if (pool && pool->descriptor_pool && descriptor_set)
        (void)pool->device->device.freeDescriptorSets(pool->descriptor_pool, 1, &descriptor_set);
}
