//
// Created by morimoto_hibiki on 2025/10/24.
//

#include <VSL/define.hpp>
#include <VSL/operation/descriptor_ops.hpp>

#include <VSL/vulkan/_pimpls.hpp>
#include <VSL/exceptions.hpp>
#include <limits>

#include <VSL/vulkan/descriptor_set_manager.hpp>

namespace VSL_NAMESPACE::graphic_resource {
    ManagerInterface::ManagerInterface()
        : _identity(std::make_shared<impl::GraphicResourceManagerIdentity>()) {
        _identity->manager = this;
    }
    ManagerInterface::~ManagerInterface() = default;
    ManagerInterface::ManagerInterface(const ManagerInterface& other) : ManagerInterface() {
        data_ = other.data_;
    }
    ManagerInterface& ManagerInterface::operator=(const ManagerInterface& other) {
        if (this != &other) {
            auto identity = std::make_shared<impl::GraphicResourceManagerIdentity>();
            identity->manager = this;
            data_ = other.data_;
            _identity = std::move(identity);
        }
        return *this;
    }
    ManagerInterface::ManagerInterface(ManagerInterface&& other) noexcept
        : data_(std::move(other.data_)), _identity(std::move(other._identity)) {
        if (_identity)
            _identity->manager = this;
    }
    ManagerInterface& ManagerInterface::operator=(ManagerInterface&& other) noexcept {
        if (this != &other) {
            data_ = std::move(other.data_);
            _identity = std::move(other._identity);
            if (_identity)
                _identity->manager = this;
        }
        return *this;
    }
} // namespace VSL_NAMESPACE::graphic_resource

std::tuple<VSL_NAMESPACE::graphic_resource::Pool, std::vector<VSL_NAMESPACE::graphic_resource::Resource>>
VSL_NAMESPACE::graphic_resource::ManagerInterface::make(std::vector<BindingLayout> layouts,
                                                        std::map<Type, size_t> size,
                                                        size_t other) {
    if (layouts.size() > MAX_POOL_SIZE)
        throw VSL_NAMESPACE::exceptions::RuntimeException("DescriptorPool", "Too many sets for a single descriptor pool");
    for (const auto& layout : layouts) {
        if (!layout.data_ || !layout.data_->layout || !layout.data_.owner() || layout.data_.owner()->device != data_->device)
            throw std::invalid_argument("Descriptor layout device mismatch");
        for (const auto& bp : layout.get_binding_points()) {
            auto& count = size[bp.binding_type];
            constexpr auto maximum = std::numeric_limits<std::uint32_t>::max();
            if (count > maximum || bp.amount > maximum - count)
                throw VSL_NAMESPACE::exceptions::RuntimeException("DescriptorPool", "Descriptor count exceeds uint32_t");
            count += bp.amount;
        }
    }
    AllocationScope scope(*this);
    auto pool = make(std::move(size), other);
    auto [success, resources] = pool.bind(std::move(layouts));
    if (!success)
        throw VSL_NAMESPACE::exceptions::RuntimeException("DescriptorPool", "Descriptor set allocation failed");
    return {std::move(pool), std::move(resources)};
}

VSL_NAMESPACE::graphic_resource::Pool
VSL_NAMESPACE::graphic_resource::ManagerInterface::make(std::map<Type, size_t> count, size_t other) {
    constexpr auto maximum = std::numeric_limits<std::uint32_t>::max();
    if (other > maximum)
        throw VSL_NAMESPACE::exceptions::RuntimeException("DescriptorPool", "Fallback descriptor count exceeds uint32_t");
    for (const auto& [type, amount] : count)
        if (amount > maximum)
            throw VSL_NAMESPACE::exceptions::RuntimeException("DescriptorPool", "Descriptor count exceeds uint32_t");

    GraphicResourcePool pool;
    pool.data_ = std::make_shared<impl::GraphicResourcePoolImpl>();
    pool.data_->manager = _identity;
    pool.data_->device = data_->device;

    std::vector<vk::DescriptorPoolSize> pool_sizes;
    for (const auto& type : {Type::SAMPLER,
                             Type::COMBINED_IMAGE_SAMPLER,
                             Type::SAMPLED_IMAGE,
                             Type::STORAGE_IMAGE,
                             Type::UNIFORM_TEXEL_BUFFER,
                             Type::STORAGE_TEXEL_BUFFER,
                             Type::UNIFORM_BUFFER,
                             Type::STORAGE_BUFFER,
                             Type::UNIFORM_BUFFER_DYNAMIC,
                             Type::STORAGE_BUFFER_DYNAMIC,
                             Type::INPUT_ATTACHMENT,
                             Type::INLINE_UNIFORM_BLOCK,
                             Type::ACCELERATION_STRUCTURE,
                             Type::ACCELERATION_STRUCTURE_NV,
                             Type::SAMPLE_WEIGHT_IMAGE_QCOM,
                             Type::BLOCK_MATCH_IMAGE_QCOM,
                             Type::MUTABLE_VALVE,
                             Type::PARTITIONED_ACCELERATION_STRUCTURE_NV}) {
        vk::DescriptorPoolSize pool_size;
        pool_size.type = (vk::DescriptorType)type;
        if (count.contains(type))
            pool_size.descriptorCount = static_cast<uint32_t>(count[type]);
        else
            pool_size.descriptorCount = other;
        if (pool_size.descriptorCount != 0)
            pool_sizes.push_back(pool_size);
    }
    pool.data_->descriptor_pool = operation::create_descriptor_pool(data_->device->device, MAX_POOL_SIZE, pool_sizes);
    data_->pools.push_back(pool.data_);
    return pool;
}

VSL_NAMESPACE::graphic_resource::ExactAllocateManager::ExactAllocateManager(LogicalDeviceAccessor device) {
    data_ = std::make_shared<impl::GraphicResourceManagerImpl>();
    data_->device = device.data_;
}

std::tuple<std::vector<VSL_NAMESPACE::graphic_resource::Pool>, std::vector<VSL_NAMESPACE::graphic_resource::Resource>>
VSL_NAMESPACE::graphic_resource::ExactAllocateManager::allocate(std::vector<BindingLayout> layouts) {
    AllocationScope scope(*this);
    std::vector<Pool> pools;
    std::vector<Resource> resources;
    pools.reserve(layouts.size());
    resources.reserve(layouts.size());
    for (auto& layout : layouts) {
        auto [pool, allocated] = make(std::vector{layout});
        pools.push_back(std::move(pool));
        resources.push_back(std::move(allocated.front()));
    }
    return {std::move(pools), std::move(resources)};
}

void VSL_NAMESPACE::graphic_resource::ExactAllocateManager::destroy(const VSL_NAMESPACE::GraphicResourcePool& pool) {
    if (!pool.data_)
        return;
    const auto data = pool.data_;
    if (std::ranges::find(data_->pools, data) == data_->pools.end())
        return;
    data->require_idle();
    if (std::erase(data_->pools, data) != 0)
        data->invalidate();
}

VSL_NAMESPACE::graphic_resource::OverAllocateManager::OverAllocateManager(VSL_NAMESPACE::LogicalDeviceAccessor device,
                                                                          std::map<Type, size_t> count, size_t other)
    : size(count), other(other) {
    data_ = std::make_shared<impl::GraphicResourceManagerImpl>();
    data_->device = device.data_;
    pools.push_back(make(count, other));
}

VSL_NAMESPACE::graphic_resource::OverAllocateManager::OverAllocateManager(VSL_NAMESPACE::LogicalDeviceAccessor device) {
    data_ = std::make_shared<impl::GraphicResourceManagerImpl>();
    data_->device = device.data_;
}

std::tuple<std::vector<VSL_NAMESPACE::graphic_resource::Pool>, std::vector<VSL_NAMESPACE::graphic_resource::Resource>>
VSL_NAMESPACE::graphic_resource::OverAllocateManager::allocate(std::vector<BindingLayout> layouts) {
    AllocationScope scope(*this);
    std::vector<Pool> used;
    std::vector<Resource> resources;
    used.reserve(layouts.size());
    resources.reserve(layouts.size());
    for (const auto& layout : layouts) {
        Resource allocated;
        for (auto& pool : pools) {
            auto [success, resource] = pool.bind(layout);
            if (success) {
                allocated = std::move(resource);
                break;
            }
        }
        if (!allocated.data_) {
            auto [pool, batch] = make({layout}, size, other);
            pools.push_back(std::move(pool));
            allocated = std::move(batch.front());
        }
        used.push_back(allocated.get_pool());
        resources.push_back(std::move(allocated));
    }
    return {std::move(used), std::move(resources)};
}

void VSL_NAMESPACE::graphic_resource::OverAllocateManager::destroy(const VSL_NAMESPACE::graphic_resource::Pool& pool) {
    if (!pool.data_)
        return;
    const auto data = pool.data_;
    if (std::ranges::find(data_->pools, data) == data_->pools.end())
        return;
    data->require_idle();
    if (std::erase(data_->pools, data) == 0)
        return;
    std::erase_if(pools, [&](const auto& owned) { return owned.data_ == data; });
    data->invalidate();
}
