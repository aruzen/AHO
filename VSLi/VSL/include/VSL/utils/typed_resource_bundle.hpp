#pragma once
#include "typed_resource_bundle_detail.hpp"

namespace VSL_NAMESPACE::typed {
    template<typename Schema, typename Placement = detail::RuntimeBufferPlacement>
    class TypedResourceBundle;

    template<typename Schema>
    class TypedResourceFrame {
        std::shared_ptr<detail::BundleSharedState<Schema>> _shared;
        detail::BundleStorageType<Schema> _resources;
        typename detail::BundleSets<typename Schema::Resources::Sets>::Type _sets;
        template<typename, typename>
        friend class TypedResourceBundle;
        template<typename Placement>
        TypedResourceFrame(Placement, LogicalDeviceAccessor device, detail::BundleDescriptors descriptors,
                           std::shared_ptr<detail::BundleSharedState<Schema>> shared, const ResourceAllocationPlan<Schema>& plan);

    public:
        TypedResourceFrame(const TypedResourceFrame&) = delete;
        TypedResourceFrame& operator=(const TypedResourceFrame&) = delete;
        TypedResourceFrame(TypedResourceFrame&&) noexcept = default;
        TypedResourceFrame& operator=(TypedResourceFrame&&) noexcept = default;
        template<std::uint32_t set, std::uint32_t binding, size_t element = 0>
        requires(!std::is_void_v<typename Schema::template Spec<set, binding>> &&
                 !Schema::template Spec<set, binding>::EXTERNAL && element < Schema::template Binding<set, binding>::POINT.amount)
        const auto& buffer() const;
        template<std::uint32_t set, std::uint32_t binding, size_t element = 0>
        requires(!std::is_void_v<typename Schema::template Spec<set, binding>> &&
                 !Schema::template Spec<set, binding>::EXTERNAL && Schema::template Spec<set, binding>::SCOPE == ResourceScope::PER_FRAME &&
                 element < Schema::template Binding<set, binding>::POINT.amount)
        auto& buffer();
        template<std::uint32_t set_number>
        const auto& set() const { return std::get<Schema::SetIndex(set_number)>(_sets); }
        template<typename Binding>
        auto bind_resources(const Binding& binding) const;
    };

    template<typename Schema>
    class TypedSharedResources {
        std::shared_ptr<detail::BundleSharedState<Schema>> _shared;
        template<typename, typename>
        friend class TypedResourceBundle;
        explicit TypedSharedResources(std::shared_ptr<detail::BundleSharedState<Schema>> shared) : _shared(std::move(shared)) {}

    public:
        template<std::uint32_t set, std::uint32_t binding, size_t element = 0>
        requires(!std::is_void_v<typename Schema::template Spec<set, binding>> &&
                 !Schema::template Spec<set, binding>::EXTERNAL && Schema::template Spec<set, binding>::SCOPE == ResourceScope::SHARED &&
                 element < Schema::template Binding<set, binding>::POINT.amount)
        auto& buffer() { return detail::bundle_value<Schema, BindingKey{set, binding, element}>(_shared->resources); }
    };

    template<typename Schema, typename Placement>
    class TypedResourceBundle {
        ResourceAllocationPlan<Schema> _plan;
        std::shared_ptr<detail::BundleSharedState<Schema>> _shared;
        TypedFrameResources<TypedResourceFrame<Schema>, FrameRetention::COMPLETION> _frames;
        bool _started = false, _initializing = false, _initialization_failed = false, _shared_initialized = false;
        void require_available() const;
        template<typename... Inputs>
        requires(detail::bundle_inputs_match<Schema, Inputs...>())
        TypedResourceBundle(CommandManager manager, graphic_resource::ManagerInterface* descriptors, const ResourceAllocationSizes<Schema>& sizes, const Inputs&... inputs);

    public:
        using Resources = typename Schema::Resources;
        using Frame = TypedResourceFrame<Schema>;
        using Shared = TypedSharedResources<Schema>;
        template<typename... Inputs>
        requires(detail::bundle_inputs_match<Schema, Inputs...>())
        TypedResourceBundle(CommandManager manager, graphic_resource::ManagerInterface& descriptors, const ResourceAllocationSizes<Schema>& sizes, const Inputs&... inputs)
            : TypedResourceBundle(std::move(manager), &descriptors, sizes, inputs...) {}
        template<typename... Inputs>
        requires(detail::bundle_inputs_match<Schema, Inputs...>())
        TypedResourceBundle(CommandManager manager, graphic_resource::ManagerInterface& descriptors, const Inputs&... inputs)
            : TypedResourceBundle(std::move(manager), descriptors, ResourceAllocationSizes<Schema>{}, inputs...) {}
        // descriptor manager を省略すると schema から pool、layout、set を配置する。
        template<typename... Inputs>
        requires(detail::bundle_inputs_match<Schema, Inputs...>())
        TypedResourceBundle(CommandManager manager, const ResourceAllocationSizes<Schema>& sizes, const Inputs&... inputs)
            : TypedResourceBundle(std::move(manager), nullptr, sizes, inputs...) {}
        template<typename... Inputs>
        requires(detail::bundle_inputs_match<Schema, Inputs...>())
        explicit TypedResourceBundle(CommandManager manager, const Inputs&... inputs)
            : TypedResourceBundle(std::move(manager), nullptr, ResourceAllocationSizes<Schema>{}, inputs...) {}
        TypedResourceBundle(const TypedResourceBundle&) = delete;
        TypedResourceBundle& operator=(const TypedResourceBundle&) = delete;
        TypedResourceBundle(TypedResourceBundle&&) noexcept = default;
        TypedResourceBundle& operator=(TypedResourceBundle&&) noexcept = default;
        const ResourceAllocationPlan<Schema>& plan() const { return _plan; }
        size_t frame_count() const { return _frames.frame_count(); }
        template<typename Initialize>
        requires std::invocable<Initialize&, TypedSharedResources<Schema>&> && std::same_as<std::invoke_result_t<Initialize&, TypedSharedResources<Schema>&>, void>
        void initialize_shared(Initialize&& initialize);
        template<typename Update>
        requires std::invocable<Update&, TypedResourceFrame<Schema>&> && std::same_as<std::invoke_result_t<Update&, TypedResourceFrame<Schema>&>, void>
        void update(const ComputePhase& phase, Update&& update);
        const Frame& get(const ComputePhase& phase);
    };

    template<typename Schema>
    template<typename Placement>
    TypedResourceFrame<Schema>::TypedResourceFrame(Placement, LogicalDeviceAccessor device, detail::BundleDescriptors descriptors,
                                                   std::shared_ptr<detail::BundleSharedState<Schema>> shared, const ResourceAllocationPlan<Schema>& plan)
        : _shared(std::move(shared)), _resources(detail::make_bundle_storage<ResourceScope::PER_FRAME, Placement>(device, plan, std::tuple<>{}, descriptors)),
          _sets(detail::make_bundle_sets<Schema, Placement>(device, descriptors, _resources, *_shared)) {}

    template<typename Schema>
    template<std::uint32_t set, std::uint32_t binding, size_t element>
    requires(!std::is_void_v<typename Schema::template Spec<set, binding>> &&
             !Schema::template Spec<set, binding>::EXTERNAL && element < Schema::template Binding<set, binding>::POINT.amount)
    const auto& TypedResourceFrame<Schema>::buffer() const {
        using Spec = typename Schema::template Spec<set, binding>;
        return detail::bundle_value<Schema, BindingKey{set, binding, element}>(Spec::SCOPE == ResourceScope::PER_FRAME ? _resources : _shared->resources);
    }
    template<typename Schema>
    template<std::uint32_t set, std::uint32_t binding, size_t element>
    requires(!std::is_void_v<typename Schema::template Spec<set, binding>> &&
             !Schema::template Spec<set, binding>::EXTERNAL && Schema::template Spec<set, binding>::SCOPE == ResourceScope::PER_FRAME &&
             element < Schema::template Binding<set, binding>::POINT.amount)
    auto& TypedResourceFrame<Schema>::buffer() {
        return detail::bundle_value<Schema, BindingKey{set, binding, element}>(_resources);
    }
    template<typename Schema>
    template<typename Binding>
    auto TypedResourceFrame<Schema>::bind_resources(const Binding& binding) const {
        return std::apply([&](const auto&... sets) { return binding.bind_resources(sets...); }, _sets);
    }

    template<typename Schema, typename Placement>
    template<typename... Inputs>
    requires(detail::bundle_inputs_match<Schema, Inputs...>())
    TypedResourceBundle<Schema, Placement>::TypedResourceBundle(CommandManager manager, graphic_resource::ManagerInterface* descriptors,
                                                                const ResourceAllocationSizes<Schema>& sizes, const Inputs&... inputs)
        : _plan(detail::bundle_frame_count(manager), sizes),
          _shared(detail::make_bundle_shared<Placement>(manager.get_device(), descriptors, _plan, std::tie(inputs...))),
          _frames(manager, [&](size_t) { return Frame(Placement{}, manager.get_device(), detail::BundleDescriptors(descriptors), _shared, _plan); }) {}

    template<typename Schema, typename Placement>
    void TypedResourceBundle<Schema, Placement>::require_available() const {
        if (!_shared || _initializing || _initialization_failed)
            throw std::logic_error("Typed resource bundle is moved, initializing, or has a failed shared initialization");
    }
    template<typename Schema, typename Placement>
    template<typename Initialize>
    requires std::invocable<Initialize&, TypedSharedResources<Schema>&> && std::same_as<std::invoke_result_t<Initialize&, TypedSharedResources<Schema>&>, void>
    void TypedResourceBundle<Schema, Placement>::initialize_shared(Initialize&& initialize) {
        require_available();
        if (_started || _shared_initialized)
            throw std::logic_error("Shared typed resources must be initialized once before frame use");
        _initializing = true;
        try {
            Shared shared(_shared);
            std::invoke(initialize, shared);
        } catch (...) {
            _initializing = false;
            _initialization_failed = true;
            throw;
        }
        _initializing = false;
        _shared_initialized = true;
    }
    template<typename Schema, typename Placement>
    template<typename Update>
    requires std::invocable<Update&, TypedResourceFrame<Schema>&> && std::same_as<std::invoke_result_t<Update&, TypedResourceFrame<Schema>&>, void>
    void TypedResourceBundle<Schema, Placement>::update(const ComputePhase& phase, Update&& update) {
        require_available();
        _frames.update(phase, [&](Frame& frame) {
            _started = true;
            std::invoke(update, frame);
        });
    }
    template<typename Schema, typename Placement>
    const TypedResourceFrame<Schema>& TypedResourceBundle<Schema, Placement>::get(const ComputePhase& phase) {
        require_available();
        const auto& frame = _frames.get(phase);
        _started = true;
        return frame;
    }
} // namespace VSL_NAMESPACE::typed
