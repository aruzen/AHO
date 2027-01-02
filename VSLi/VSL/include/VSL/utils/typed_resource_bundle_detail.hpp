#pragma once
#include "typed_resource_allocation.hpp"
#include "typed_resources.hpp"
#include "typed_frame_resources.hpp"
#include "typed_buffer_placement.hpp"
#include <limits>
#include <optional>
#include <stdexcept>

namespace VSL_NAMESPACE::typed {
    template<std::uint32_t set, std::uint32_t binding, typename Value_, size_t count>
    struct ResourceInput {
        using Value = Value_;
        static constexpr std::uint32_t SET = set, BINDING = binding;
        static constexpr size_t COUNT = count;
        std::array<Value, count> values;
    };
    template<std::uint32_t set, std::uint32_t binding, typename Value>
    auto external_resource(const Value& value);
    template<std::uint32_t set, std::uint32_t binding, typename Value, size_t count>
    auto external_resource(const std::array<Value, count>& values);

    namespace detail {
        size_t bundle_frame_count(CommandManager manager);
        void validate_bundle_plan(LogicalDeviceAccessor device, graphic_resource::ManagerInterface* manager, std::span<const ResourceAllocationRecord> entries);

        // 寿命群ごとの構築中だけ使う。manager 指定時は従来の割り当てを委ねる。
        class BundleDescriptors {
            graphic_resource::ManagerInterface* _manager;
            std::vector<GraphicResource> _sets;

        public:
            using Points = std::span<const graphic_resource::BindingPoint>;
            explicit BundleDescriptors(graphic_resource::ManagerInterface* manager) : _manager(manager) {}
            bool automatic() const noexcept { return !_manager; }
            std::vector<impl::BufferRef> place(LogicalDeviceAccessor device, std::span<const impl::BufferRequest> buffers, std::span<const Points> layouts);
            template<typename Schema, typename Set>
            TypedDescriptorSet<typename Set::Layout> make(LogicalDeviceAccessor device);
        };

        template<typename T>
        struct IsResourceInput : std::false_type {};
        template<std::uint32_t set, std::uint32_t binding, typename Value, size_t count>
        struct IsResourceInput<ResourceInput<set, binding, Value, count>> : std::true_type {};
        template<typename Schema, typename... Inputs>
        consteval bool bundle_inputs_match();
        template<typename Tuple, typename Function>
        constexpr void bundle_for_each(Function&& function);
        template<typename Tuple>
        consteval size_t bundle_input_index(std::uint32_t set, std::uint32_t binding);

        template<typename Binding>
        struct BundleExternalValue {
            using Payload = typename Binding::Payload;
            static constexpr auto KIND = Binding::POINT.binding_type;
            DescriptorValue value;
            DescriptorValue descriptor() const { return value; }
        };
        template<typename Schema, typename Spec, bool external = Spec::EXTERNAL>
        struct BundleValue {
            using Binding = typename Schema::template Binding<Spec::SET, Spec::BINDING>;
            using Element = TypedResourceBuffer<typename Binding::Payload, Binding::POINT.binding_type>;
            static constexpr size_t COUNT = Schema::PLACEMENT.counts[Schema::Index(Spec::SET, Spec::BINDING)];
            using Type = std::array<Element, COUNT>;
        };
        template<typename Schema, typename Spec>
        struct BundleValue<Schema, Spec, true> {
            using Binding = typename Schema::template Binding<Spec::SET, Spec::BINDING>;
            using Element = BundleExternalValue<Binding>;
            static constexpr size_t COUNT = Binding::POINT.amount;
            using Type = std::array<Element, COUNT>;
        };
        template<typename Schema, typename Tuple>
        struct BundleStorage;
        template<typename Schema, typename... Specs>
        struct BundleStorage<Schema, std::tuple<Specs...>> {
            using Type = std::tuple<std::optional<typename BundleValue<Schema, Specs>::Type>...>;
        };
        template<typename Schema>
        struct BundleStorageType {
            typename BundleStorage<Schema, typename Schema::Allocations>::Type values;
            BufferBlock block;
        };
        template<typename Tuple>
        struct BundleSets;
        template<typename... Sets>
        struct BundleSets<std::tuple<Sets...>> {
            using Type = std::tuple<TypedDescriptorSet<typename Sets::Layout>...>;
            using Optional = std::tuple<std::optional<TypedDescriptorSet<typename Sets::Layout>>...>;
        };
        template<typename Schema>
        struct BundleSharedState {
            BundleStorageType<Schema> resources;
            typename BundleSets<typename Schema::Resources::Sets>::Optional sets;
        };
        template<typename Schema, typename Spec, typename Inputs>
        auto make_bundle_values(std::span<impl::BufferRef>& placed, const ResourceAllocationPlan<Schema>& plan, const Inputs& inputs);
        struct RuntimeBufferPlacement {
            static auto Place(const LogicalDeviceAccessor& device, std::span<const impl::BufferRequest> requests) { return place_buffers(device, requests); }
        };

        // slot 数は schema から決まり、RuntimeElements は各 Buffer の容量だけを変える。
        template<ResourceScope scope, typename Schema>
        consteval size_t bundle_slot_count();
        template<ResourceScope scope, typename Schema>
        auto bundle_buffer_requests(const ResourceAllocationPlan<Schema>& plan);
        template<ResourceScope scope, typename Placement, typename Schema, typename Inputs>
        auto make_bundle_storage(LogicalDeviceAccessor device, const ResourceAllocationPlan<Schema>& plan, const Inputs& inputs, BundleDescriptors& descriptors);
        template<typename Schema, BindingKey key, typename Storage>
        decltype(auto) bundle_value(Storage& storage);
        template<typename Schema, typename Set, typename Placement>
        void connect_bundle_set(TypedDescriptorSet<typename Set::Layout>& set, const BundleStorageType<Schema>& frame, const BundleSharedState<Schema>& shared);
        template<typename Schema, typename Set, typename Placement>
        auto make_bundle_set(LogicalDeviceAccessor device, BundleDescriptors& descriptors, const BundleStorageType<Schema>& frame, const BundleSharedState<Schema>& shared);
        template<typename Schema, typename Placement>
        auto make_bundle_sets(LogicalDeviceAccessor device, BundleDescriptors& descriptors, const BundleStorageType<Schema>& frame, const BundleSharedState<Schema>& shared);
        template<typename Placement, typename Schema, typename Inputs>
        auto make_bundle_shared(LogicalDeviceAccessor device, graphic_resource::ManagerInterface* manager, const ResourceAllocationPlan<Schema>& plan, const Inputs& inputs);
    } // namespace detail

    template<std::uint32_t set, std::uint32_t binding, typename Value>
    auto external_resource(const Value& value) {
        return ResourceInput<set, binding, Value, 1>{{value}};
    }
    template<std::uint32_t set, std::uint32_t binding, typename Value, size_t count>
    auto external_resource(const std::array<Value, count>& values) {
        return ResourceInput<set, binding, Value, count>{values};
    }

    namespace detail {
        // schema の先頭から end の直前までに、同じ寿命群に属する set がいくつあるか。
        template<typename Schema>
        consteval size_t bundle_set_count(bool per_frame, size_t end = Schema::Resources::COUNT) {
            size_t count = 0;
            for (size_t i = 0; i < end; ++i)
                if (Schema::SetIsPerFrame(Schema::Resources::SET_NUMBERS[i]) == per_frame)
                    ++count;
            return count;
        }

        template<typename Schema, typename Set>
        TypedDescriptorSet<typename Set::Layout> BundleDescriptors::make(LogicalDeviceAccessor device) {
            using Result = TypedDescriptorSet<typename Set::Layout>;
            if (_manager)
                return Result(device, *_manager);
            constexpr auto index = bundle_set_count<Schema>(Schema::SetIsPerFrame(Set::SET), Schema::SetIndex(Set::SET));
            auto& resource = _sets.at(index);
            if (!resource.data_)
                throw std::logic_error("Typed bundle descriptor already consumed");
            return Result(device, std::move(resource));
        }

        template<typename Schema, typename... Inputs>
        consteval bool bundle_inputs_match() {
            if constexpr (!(IsResourceInput<Inputs>::value && ...))
                return false;
            else {
                size_t expected = 0;
                for (const auto& entry : Schema::ENTRIES)
                    expected += entry.external;
                if (expected != sizeof...(Inputs))
                    return false;
                constexpr std::array<std::pair<std::uint32_t, std::uint32_t>, sizeof...(Inputs)> keys{{{Inputs::SET, Inputs::BINDING}...}};
                for (size_t i = 0; i < keys.size(); ++i)
                    for (size_t j = 0; j < i; ++j)
                        if (keys[i] == keys[j])
                            return false;
                return ([]<typename Input>() {
                    using Spec = typename Schema::template Spec<Input::SET, Input::BINDING>;
                    using Binding = typename Schema::template Binding<Input::SET, Input::BINDING>;
                    if constexpr (std::is_void_v<Spec> || std::is_void_v<Binding>)
                        return false;
                    else
                        return Spec::EXTERNAL && descriptor_matches<Binding, typename Input::Value>() && Binding::POINT.amount == Input::COUNT;
                }.template operator()<Inputs>() &&
                        ...);
            }
        }
        template<typename Tuple, typename Function>
        constexpr void bundle_for_each(Function&& function) {
            [&]<size_t... indices>(std::index_sequence<indices...>) {
                (function.template operator()<std::tuple_element_t<indices, Tuple>>(), ...);
            }(std::make_index_sequence<std::tuple_size_v<Tuple>>{});
        }
        template<typename Tuple>
        consteval size_t bundle_input_index(std::uint32_t set, std::uint32_t binding) {
            return [&]<size_t... indices>(std::index_sequence<indices...>) {
                constexpr std::array<std::pair<std::uint32_t, std::uint32_t>, sizeof...(indices)> keys{{{std::remove_cvref_t<std::tuple_element_t<indices, Tuple>>::SET, std::remove_cvref_t<std::tuple_element_t<indices, Tuple>>::BINDING}...}};
                for (size_t index = 0; index < keys.size(); ++index)
                    if (keys[index] == std::pair{set, binding})
                        return index;
                throw "Missing typed allocation input";
            }(std::make_index_sequence<std::tuple_size_v<Tuple>>{});
        }
        template<typename Schema, typename Spec, typename Inputs>
        auto make_bundle_values(std::span<impl::BufferRef>& placed, const ResourceAllocationPlan<Schema>& plan, const Inputs& inputs) {
            using Value = BundleValue<Schema, Spec>;
            return [&]<size_t... indices>(std::index_sequence<indices...>) {
                if constexpr (Spec::EXTERNAL) {
                    const auto& input = std::get<bundle_input_index<Inputs>(Spec::SET, Spec::BINDING)>(inputs);
                    return typename Value::Type{{typename Value::Element{input.values[indices].descriptor()}...}};
                } else {
                    const auto count = plan.template entry<Spec::SET, Spec::BINDING>().elements;
                    // 配置済みの実体を要求と同じ順に受け取る。
                    auto storage = placed.first<Value::COUNT>();
                    placed = placed.subspan(Value::COUNT);
                    return typename Value::Type{{typename Value::Element(std::move(storage[indices]), count)...}};
                }
            }(std::make_index_sequence<Value::COUNT>{});
        }
        template<ResourceScope scope, typename Schema>
        consteval size_t bundle_slot_count() {
            return scope == ResourceScope::SHARED ? Schema::PLACEMENT.shared : Schema::PLACEMENT.per_frame;
        }
        template<ResourceScope scope, typename Schema>
        auto bundle_buffer_requests(const ResourceAllocationPlan<Schema>& plan) {
            std::array<impl::BufferRequest, bundle_slot_count<scope, Schema>()> requests{};
            size_t slot = 0;
            bundle_for_each<typename Schema::Allocations>([&]<typename Spec>() {
                if constexpr (Spec::SCOPE == scope && !Spec::EXTERNAL) {
                    using Value = BundleValue<Schema, Spec>;
                    const auto count = plan.template entry<Spec::SET, Spec::BINDING>().elements;
                    for (size_t element = 0; element < Value::COUNT; ++element)
                        requests[slot++] = Value::Element::Request(count);
                }
            });
            return requests;
        }
        // set 番号は疎でもよい。生成と接続を同じ schema の宣言順で行う。
        template<ResourceScope scope, typename Schema>
        consteval auto bundle_layouts() {
            constexpr auto per_frame = scope == ResourceScope::PER_FRAME;
            constexpr auto count = bundle_set_count<Schema>(per_frame);
            std::array<BundleDescriptors::Points, count> layouts{};
            size_t index = 0;
            bundle_for_each<typename Schema::Resources::Sets>([&]<typename Set>() {
                if constexpr (Schema::SetIsPerFrame(Set::SET) == per_frame)
                    layouts[index++] = Set::POINTS;
            });
            return layouts;
        }

        // 動的配置は同じ寿命群の Buffer と set を同居させる。固定配置は既存の offset を維持する。
        template<ResourceScope scope, typename Placement, typename Schema, typename Inputs>
        auto make_bundle_storage(LogicalDeviceAccessor device, const ResourceAllocationPlan<Schema>& plan, const Inputs& inputs, BundleDescriptors& descriptors) {
            BundleStorageType<Schema> storage;
            const auto requests = bundle_buffer_requests<scope>(plan);
            auto buffers = [&] {
                if (descriptors.automatic()) {
                    static constexpr auto LAYOUTS = bundle_layouts<scope, Schema>();
                    if constexpr (std::same_as<Placement, RuntimeBufferPlacement>)
                        return descriptors.place(device, requests, LAYOUTS);
                    else
                        descriptors.place(device, {}, LAYOUTS);
                }
                if constexpr (std::same_as<Placement, StaticPlacement>)
                    return Placement::PlaceBundle(device, requests, &storage.block);
                else
                    return Placement::Place(device, requests);
            }();
            std::span<impl::BufferRef> placed(buffers);
            if (placed.size() != bundle_slot_count<scope, Schema>())
                throw std::logic_error("Typed buffer placement returned the wrong slot count");
            bundle_for_each<typename Schema::Allocations>([&]<typename Spec>() {
                if constexpr (Spec::SCOPE == scope)
                    std::get<Schema::Index(Spec::SET, Spec::BINDING)>(storage.values).emplace(make_bundle_values<Schema, Spec>(placed, plan, inputs));
            });
            return storage;
        }
        template<typename Schema, BindingKey key, typename Storage>
        decltype(auto) bundle_value(Storage& storage) {
            constexpr auto source = Schema::PLACEMENT.resolve(key);
            return std::get<source.entry>(storage.values).value()[source.local];
        }
        template<typename Schema, typename Set, typename Placement>
        void connect_bundle_set(TypedDescriptorSet<typename Set::Layout>& set, const BundleStorageType<Schema>& frame, const BundleSharedState<Schema>& shared) {
            bundle_for_each<typename Set::Bindings>([&]<typename Binding>() {
                using Spec = typename Schema::template Spec<Set::SET, Binding::POINT.binding>;
                constexpr auto binding = Binding::POINT.binding;
                const auto& storage = Spec::SCOPE == ResourceScope::PER_FRAME ? frame : shared.resources;
                if constexpr (Spec::EXTERNAL) {
                    const auto& values = std::get<Schema::Index(Set::SET, binding)>(storage.values).value();
                    if constexpr (Binding::POINT.amount == 1)
                        set.template write<binding>(values[0]);
                    else
                        set.template write<binding>(values);
                } else if constexpr (Binding::POINT.amount == 1) {
                    set.template write<binding>(bundle_value<Schema, BindingKey{Set::SET, binding}>(storage));
                } else {
                    [&]<size_t... indices>(std::index_sequence<indices...>) {
                        using Value = BundleExternalValue<Binding>;
                        set.template write<binding>(std::array{Value{bundle_value<Schema, BindingKey{Set::SET, binding, indices}>(storage).descriptor()}...});
                    }(std::make_index_sequence<Binding::POINT.amount>{});
                }
            });
            if constexpr (std::same_as<Placement, StaticPlacement>)
                Placement::template Connect<Schema, Set>(*set.resource_use(), frame.block, shared.resources.block);
        }
        template<typename Schema, typename Set, typename Placement>
        auto make_bundle_set(LogicalDeviceAccessor device, BundleDescriptors& descriptors, const BundleStorageType<Schema>& frame, const BundleSharedState<Schema>& shared) {
            if constexpr (Schema::SetIsPerFrame(Set::SET)) {
                auto result = descriptors.make<Schema, Set>(device);
                connect_bundle_set<Schema, Set, Placement>(result, frame, shared);
                return result;
            } else
                return std::get<Schema::SetIndex(Set::SET)>(shared.sets).value();
        }
        template<typename Schema, typename Placement>
        auto make_bundle_sets(LogicalDeviceAccessor device, BundleDescriptors& descriptors, const BundleStorageType<Schema>& frame, const BundleSharedState<Schema>& shared) {
            return [&]<size_t... indices>(std::index_sequence<indices...>) {
                return typename BundleSets<typename Schema::Resources::Sets>::Type{make_bundle_set<Schema, typename Schema::Resources::template Set<indices>, Placement>(device, descriptors, frame, shared)...};
            }(std::make_index_sequence<Schema::Resources::COUNT>{});
        }
        template<typename Placement, typename Schema, typename Inputs>
        auto make_bundle_shared(LogicalDeviceAccessor device, graphic_resource::ManagerInterface* manager, const ResourceAllocationPlan<Schema>& plan, const Inputs& inputs) {
            validate_bundle_plan(device, manager, plan.entries());
            BundleDescriptors descriptors(manager);
            auto shared = std::make_shared<BundleSharedState<Schema>>();
            shared->resources = make_bundle_storage<ResourceScope::SHARED, Placement>(device, plan, inputs, descriptors);
            bundle_for_each<typename Schema::Resources::Sets>([&]<typename Set>() {
                if constexpr (!Schema::SetIsPerFrame(Set::SET)) {
                    auto& target = std::get<Schema::SetIndex(Set::SET)>(shared->sets);
                    target.emplace(descriptors.make<Schema, Set>(device));
                    connect_bundle_set<Schema, Set, Placement>(*target, shared->resources, *shared);
                }
            });
            return shared;
        }
    } // namespace detail
} // namespace VSL_NAMESPACE::typed
