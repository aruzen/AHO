#include <VSL/operation/descriptor_ops.hpp>
#include <VSL/lifetime/descriptor_placement.hpp>
#include <VSL/vulkan/descriptor_set_manager.hpp>
#include <algorithm>
#include <array>
#include <exception>
#include <set>

namespace VSL_NAMESPACE::lifetime {
    std::expected<SlotKey<DescriptorPlacement::Pool>, LifetimeError>
    DescriptorPlacement::EmplacePool(ArenaBuilder& builder, size_t index, std::span<const vk::DescriptorPoolSize> sizes) {
        auto& arena = *builder._arena;
        return arena._ledger.emplace<Pool>(index, arena._header.device, sizes);
    }

    std::expected<SlotKey<DescriptorPlacement::Set>, LifetimeError>
    DescriptorPlacement::EmplaceSet(ArenaBuilder& builder, size_t index, SlotKey<Pool> pool, SlotKey<Layout> layout) {
        auto& ledger = builder._arena->_ledger;
        auto* parent = ledger.find(pool);
        auto* schema = ledger.find(layout);
        if (!parent || !parent->descriptor_pool || !schema || !schema->layout)
            return std::unexpected(LifetimeError::PLAN_MISMATCH);
        return ledger.emplace<Set>(index, *parent, *schema, builder._arena);
    }
} // namespace VSL_NAMESPACE::lifetime

namespace VSL_NAMESPACE::impl {
    void OwnershipGraph::erase(const Owner& source, const void* key) noexcept {
        const auto [begin, end] = _edges.equal_range(source);
        for (auto it = begin; it != end; ++it)
            if (it->second.key == key) {
                _edges.erase(it);
                return;
            }
    }

    void OwnershipGraph::remove(const Owner& source, const void* key) noexcept {
        const std::lock_guard lock(_mutex);
        erase(source, key);
    }

    void OwnershipGraph::replace(const Owner& source, const void* key, std::vector<Owner> targets) {
        const std::lock_guard lock(_mutex);
        // 追加先から所有元に到達する場合だけ循環する。実体も強参照も取得しない。
        std::set<Owner, std::owner_less<>> visited;
        auto pending = targets;
        while (!pending.empty()) {
            auto current = std::move(pending.back());
            pending.pop_back();
            if (!current.owner_before(source) && !source.owner_before(current))
                throw std::invalid_argument("Descriptor ownership cycle");
            if (!visited.insert(current).second)
                continue;
            const auto [begin, end] = _edges.equal_range(current);
            for (auto it = begin; it != end; ++it) {
                const auto& next = it->second.targets;
                pending.insert(pending.end(), next.begin(), next.end());
            }
        }

        const auto [begin, end] = _edges.equal_range(source);
        for (auto it = begin; it != end; ++it)
            if (it->second.key == key) {
                if (targets.empty())
                    _edges.erase(it);
                else
                    it->second.targets.swap(targets);
                return;
            }
        if (!targets.empty())
            _edges.emplace(source, Edges{key, std::move(targets)});
    }

    GraphicResourceManagerImpl::~GraphicResourceManagerImpl() = default;

    GraphicResourcePoolImpl::GraphicResourcePoolImpl(std::shared_ptr<LogicalDeviceImpl> parent, std::span<const vk::DescriptorPoolSize> sizes)
        : device(std::move(parent)) {
        if (!device || !device->device || sizes.size() > UINT32_MAX)
            throw std::invalid_argument("Invalid descriptor pool request");
        for (const auto& size : sizes)
            if (!size.descriptorCount)
                throw std::invalid_argument("Empty descriptor pool size");
        descriptor_pool = operation::create_descriptor_pool(device->device, graphic_resource::MAX_POOL_SIZE, sizes);
    }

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
            if (!sets[i] || sets[i]->pool != this || sets[i]->descriptor_set || !sets[i]->layout)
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

    GraphicResourceImpl::GraphicResourceImpl(GraphicResourcePoolImpl& parent, ResourceBindingLayoutImpl& schema)
        : pool(&parent), layout(&schema), use(schema) {}

    GraphicResourceImpl::GraphicResourceImpl(GraphicResourcePoolImpl& parent, ResourceBindingLayoutImpl& schema, const std::shared_ptr<void>& arena)
        : GraphicResourceImpl(parent, schema) {
        const std::shared_ptr<GraphicResourceImpl> self(arena, this);
        use._set = self;
        if (!pool->allocate({&self, 1}))
            throw std::runtime_error("Descriptor arena allocation failed");
    }

    std::shared_ptr<GraphicResourceImpl> GraphicResourceImpl::Create(std::shared_ptr<GraphicResourcePoolImpl> parent, BindingLayoutRef schema) {
        auto set = std::make_shared<GraphicResourceImpl>(*parent, *schema);
        set->pool_owner = std::move(parent);
        set->layout_owner = schema.owner();
        set->use._set = set;
        set->pool->device->descriptor_owners.replace(set, set.get(), {set->pool_owner, set->layout_owner});
        return set;
    }

    void GraphicResourceImpl::write(vk::WriteDescriptorSet write, std::vector<DescriptorElement> elements) {
        use.require_idle();
        if (!descriptor_set || !pool || !pool->descriptor_pool)
            throw std::logic_error("Descriptor resource has been destroyed");
        const auto binding = std::ranges::find(use._bindings, write.dstBinding, &ResourceUseGroup::Binding::number);
        if (binding == use._bindings.end() || vk::DescriptorType(binding->type) != write.descriptorType || elements.size() > binding->count)
            throw std::invalid_argument("Descriptor binding does not match layout");
        if (elements.empty() || elements.size() != write.descriptorCount || write.dstArrayElement)
            throw std::invalid_argument("Invalid descriptor array write");
        // 通常の update は配列の先頭だけを書き換える。残りの要素の所有と状態を維持する。
        auto& current = binding->elements;
        if (elements.size() < current.size())
            elements.insert(elements.end(), current.begin() + elements.size(), current.end());
        const auto local = [&](const auto& owner) {
            return !pool_owner && !owner.owner_before(use._set) && !use._set.owner_before(owner);
        };
        std::vector<OwnershipGraph::Owner> owners;
        const auto retain = [&](const auto& owner) {
            if (owner.use_count())
                owners.emplace_back(owner);
        };
        for (auto& entry : elements) {
            // 同じブロックの実体は set の保持で生存する。明示された追加 owner は借用に変換しない。
            if (local(entry.use.state)) {
                entry.local = entry.use.state.get();
                entry.use.state.reset();
            }
            if (local(entry.storage))
                entry.storage.reset();
            if (local(entry.sampler))
                entry.sampler.reset();
            retain(entry.use.state);
            retain(entry.use.owner);
            retain(entry.storage);
            retain(entry.sampler);
        }
        pool->device->descriptor_owners.replace(use._set, &*binding, std::move(owners));
        write.dstSet = descriptor_set;
        operation::write_descriptor(pool->device->device, write);
        current.swap(elements);
        use._fixed.reset();
    }

    void GraphicResourceImpl::invalidate() noexcept {
        descriptor_set = nullptr;
        for (auto& binding : use._bindings)
            pool->device->descriptor_owners.remove(use._set, &binding);
        use._fixed.reset();
        use._bindings.clear();
    }

    GraphicResourceImpl::~GraphicResourceImpl() {
        if (descriptor_set)
            operation::free_descriptor_set(pool->device->device, pool->descriptor_pool, descriptor_set);
        invalidate();
        if (pool_owner)
            pool->device->descriptor_owners.remove(use._set, this);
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
