#include <VSL/operation/descriptor_ops.hpp>
#include <VSL/vulkan/descriptor_set_manager.hpp>
#include <array>
#include <exception>

namespace VSL_NAMESPACE::impl {
    GraphicResourceManagerImpl::~GraphicResourceManagerImpl() = default;

    bool GraphicResourcePoolImpl::allocate(std::span<const std::shared_ptr<GraphicResourceImpl>> sets) {
        if (sets.empty())
            return true;
        std::erase_if(resources, [](const auto& entry) { return entry.expired(); });
        constexpr auto capacity = graphic_resource::MAX_POOL_SIZE;
        if (sets.size() > capacity || resources.size() > capacity - sets.size())
            return false;

        // 出力と追跡領域を先に確保し、成功後は例外を送出しない操作だけで全件を公開する。
        std::array<vk::DescriptorSetLayout, capacity> layouts;
        std::array<vk::DescriptorSet, capacity> handles;
        for (size_t i = 0; i < sets.size(); ++i) {
            if (!sets[i] || sets[i]->pool.get() != this || sets[i]->descriptor_set || !sets[i]->layout)
                throw std::invalid_argument("Descriptor allocation requires unallocated sets from this pool");
            layouts[i] = sets[i]->layout->layout;
        }
        resources.reserve(resources.size() + sets.size());
        const auto result = operation::allocate_descriptor_sets(device->device, descriptor_pool,
                                                                std::span(layouts).first(sets.size()), std::span(handles).first(sets.size()));
        if (result != vk::Result::eSuccess)
            return false;
        for (size_t i = 0; i < sets.size(); ++i) {
            sets[i]->descriptor_set = handles[i];
            resources.emplace_back(sets[i]);
        }
        return true;
    }

    void GraphicResourcePoolImpl::require_idle() const {
        for (const auto& entry : resources)
            if (auto set = entry.lock())
                set->use.require_idle();
    }

    void GraphicResourcePoolImpl::invalidate() noexcept {
        // pool の破棄で全 set が解放される。別名が残っていても個別に解放し直さない。
        operation::destroy_descriptor_pool(device->device, descriptor_pool);
        for (const auto& entry : resources)
            if (auto set = entry.lock())
                set->invalidate();
        resources.clear();
    }

    GraphicResourcePoolImpl::~GraphicResourcePoolImpl() {
        if (descriptor_pool)
            operation::destroy_descriptor_pool(device->device, descriptor_pool);
    }

    GraphicResourceImpl::GraphicResourceImpl(std::shared_ptr<GraphicResourcePoolImpl> parent, BindingLayoutRef schema)
        : pool(std::move(parent)), layout(std::move(schema)), use(*layout) {}

    std::shared_ptr<GraphicResourceImpl> GraphicResourceImpl::Create(std::shared_ptr<GraphicResourcePoolImpl> parent, BindingLayoutRef schema) {
        auto set = std::make_shared<GraphicResourceImpl>(std::move(parent), std::move(schema));
        set->use._set = set;
        return set;
    }

    void GraphicResourceImpl::invalidate() noexcept {
        descriptor_set = nullptr;
        use._fixed.reset();
        use._bindings.clear();
    }

    GraphicResourceImpl::~GraphicResourceImpl() {
        if (descriptor_set)
            operation::free_descriptor_set(pool->device->device, pool->descriptor_pool, descriptor_set);
    }
} // namespace VSL_NAMESPACE::impl

namespace VSL_NAMESPACE::graphic_resource {
    ManagerInterface::AllocationScope::AllocationScope(ManagerInterface& manager)
        : _manager(manager), _count(manager.data_ ? manager.data_->pools.size() : 0), _exceptions(std::uncaught_exceptions()) {}

    ManagerInterface::AllocationScope::~AllocationScope() {
        if (std::uncaught_exceptions() > _exceptions)
            _manager.rollback_pools(_count);
    }

    void ManagerInterface::rollback_pools(size_t count) noexcept {
        if (!data_)
            return;
        while (data_->pools.size() > count)
            data_->pools.pop_back();
    }

    void OverAllocateManager::rollback_pools(size_t count) noexcept {
        // make() の途中ではまだ再利用用の一覧に追加されていない場合がある。
        while (data_->pools.size() > count) {
            if (!pools.empty() && pools.back().data_ == data_->pools.back())
                pools.pop_back();
            data_->pools.pop_back();
        }
    }
} // namespace VSL_NAMESPACE::graphic_resource
