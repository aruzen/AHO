#pragma once
#include "typed_descriptor_schema.hpp"
#include "typed_buffer_view.hpp"
#include "../vulkan/descriptor_set_manager.hpp"
#include "../vulkan/resource_use.hpp"
#include "../vulkan/_pimpls.hpp"
#include <algorithm>
#include <concepts>
#include <cstring>
#include <span>
#include <stdexcept>

namespace VSL_NAMESPACE::typed {
    namespace detail {
        struct DescriptorValue {
            impl::BufferRef buffer;
            impl::ImageRef image;
            impl::SamplerRef sampler;
            size_t bytes = 0;
            size_t offset = 0;
            ResourceUse use;
        };
        void write_descriptor(GraphicResource resource, graphic_resource::BindingPoint point, std::span<const DescriptorValue> values);
        template<typename Binding, typename Value>
        consteval bool descriptor_matches();
    } // namespace detail

    template<typename Payload_, graphic_resource::Type kind, MemoryProperty property>
    class TypedResourceBuffer;
    template<typename Payload_, graphic_resource::Type kind>
    class TypedResourceBufferView {
        template<typename, graphic_resource::Type, MemoryProperty>
        friend class TypedResourceBuffer;
        detail::DescriptorValue _value;
        size_t _count;
        TypedResourceBufferView(detail::DescriptorValue value, size_t count) : _value(std::move(value)), _count(count) {}

    public:
        using Payload = typename PayloadLayout<Payload_>::Payload;
        static constexpr auto KIND = kind;
        static_assert(kind == graphic_resource::Type::UNIFORM_BUFFER || kind == graphic_resource::Type::STORAGE_BUFFER);
        static_assert(std::is_standard_layout_v<Payload> && std::is_trivially_copyable_v<Payload>);
        static TypedResourceBufferView FromBuffer(const BufferAccessor& source, size_t count, size_t byte_offset = 0, ResourceUse use = {});
        size_t size() const { return _count; }
        size_t byte_offset() const { return _value.offset; }
        detail::DescriptorValue descriptor() const { return _value; }
        TypedResourceBufferView view(size_t first, size_t count) const;
    };

    template<typename Payload_, graphic_resource::Type kind, MemoryProperty property = MemoryProperty::HOST_VISIBLE | MemoryProperty::HOST_COHERENT>
    class TypedResourceBuffer {
    public:
        using Payload = typename PayloadLayout<Payload_>::Payload;

    private:
        static_assert(kind == graphic_resource::Type::UNIFORM_BUFFER || kind == graphic_resource::Type::STORAGE_BUFFER);
        static_assert(std::is_trivially_copyable_v<Payload> && std::is_standard_layout_v<Payload>);
        static constexpr MemoryType USAGE = kind == graphic_resource::Type::UNIFORM_BUFFER ? MemoryType::UNIFORM_BUFFER : MemoryType::STORAGE_BUFFER;
        using Storage = Buffer<USAGE | MemoryType::TRANSFER_DESTINATION, property>;
        Storage _buffer;
        size_t _count;

    public:
        static constexpr auto KIND = kind;
        TypedResourceBuffer(LogicalDeviceAccessor device, std::in_place_t, size_t count)
        requires(contain<property, MemoryProperty::HOST_VISIBLE>());
        // 配置済みのBufferを受け取り、0で初期化する。storageはRequest(count)で作った実体であること。
        TypedResourceBuffer(impl::BufferRef storage, size_t count)
        requires(contain<property, MemoryProperty::HOST_VISIBLE>());
        // count個のPayloadを置くBufferの生成要求。
        static impl::BufferRequest Request(size_t count);
        TypedResourceBuffer(LogicalDeviceAccessor device, std::span<const Payload> values)
        requires(contain<property, MemoryProperty::HOST_VISIBLE>());
        TypedResourceBuffer(LogicalDeviceAccessor device, const Payload& value)
        requires(contain<property, MemoryProperty::HOST_VISIBLE>())
            : TypedResourceBuffer(device, std::span<const Payload>(&value, 1)) {}
        TypedResourceBuffer(LogicalDeviceAccessor device, CommandManager manager, std::span<const Payload> values)
        requires(!contain<property, MemoryProperty::HOST_VISIBLE>())
            : _buffer(device, manager, values.data(), values.size()), _count(values.size()) {}
        Storage& backend() { return _buffer; }
        const Storage& backend() const { return _buffer; }
        size_t size() const { return _count; }
        TypedResourceBufferView<Payload_, kind> view(size_t first, size_t count) const;
        void copy(std::span<const Payload> values)
        requires(contain<property, MemoryProperty::HOST_VISIBLE>());
        detail::DescriptorValue descriptor() const { return {_buffer.backend(), {}, {}, _count * sizeof(Payload), 0, {_buffer.backend().use_state(), _buffer.backend().owner()}}; }
    };
    template<typename Payload, MemoryProperty property = MemoryProperty::HOST_VISIBLE | MemoryProperty::HOST_COHERENT>
    using TypedUniformBuffer = TypedResourceBuffer<Payload, graphic_resource::Type::UNIFORM_BUFFER, property>;
    template<typename Payload, MemoryProperty property = MemoryProperty::HOST_VISIBLE | MemoryProperty::HOST_COHERENT>
    using TypedStorageBuffer = TypedResourceBuffer<Payload, graphic_resource::Type::STORAGE_BUFFER, property>;

    template<graphic_resource::Type kind>
    class TypedImageResource {
        detail::DescriptorValue _value;

    public:
        using Payload = void;
        static constexpr auto KIND = kind;
        TypedImageResource(ImageAccessor image, SamplerAccessor sampler, ResourceUse use = {})
        requires(kind == graphic_resource::Type::COMBINED_IMAGE_SAMPLER)
            : _value{{}, image.data_, sampler.data_, 0, 0, std::move(use)} {}
        explicit TypedImageResource(ImageAccessor image, ResourceUse use = {})
        requires(kind == graphic_resource::Type::SAMPLED_IMAGE || kind == graphic_resource::Type::STORAGE_IMAGE)
            : _value{{}, image.data_, {}, 0, 0, std::move(use)} {}
        explicit TypedImageResource(SamplerAccessor sampler, ResourceUse use = {})
        requires(kind == graphic_resource::Type::SAMPLER)
            : _value{{}, {}, sampler.data_, 0, 0, std::move(use)} {}
        detail::DescriptorValue descriptor() const { return _value; }
    };
    using TypedTexture = TypedImageResource<graphic_resource::Type::COMBINED_IMAGE_SAMPLER>;
    using TypedSampledImage = TypedImageResource<graphic_resource::Type::SAMPLED_IMAGE>;
    using TypedStorageImage = TypedImageResource<graphic_resource::Type::STORAGE_IMAGE>;
    using TypedSampler = TypedImageResource<graphic_resource::Type::SAMPLER>;

    template<typename Spec_>
    class TypedDescriptorSet {
        GraphicResource _resource;
        std::shared_ptr<std::array<bool, Spec_::BINDING_COUNT>> _initialized;
        LogicalDeviceAccessor _device;
        std::shared_ptr<ResourceUseGroup> _use;

    public:
        using Spec = Spec_;
        using Layout = typename Spec::Layout;
        TypedDescriptorSet(LogicalDeviceAccessor device, graphic_resource::ManagerInterface& manager);
        const GraphicResource& backend() const { return _resource; }
        LogicalDeviceAccessor device() const { return _device; }
        const std::shared_ptr<ResourceUseGroup>& resource_use() const { return _use; }
        void require_complete() const;
        template<std::uint32_t binding, typename Value>
        requires(detail::descriptor_matches<typename Spec_::template Binding<binding>, Value>() && Spec_::template Binding<binding>::POINT.amount == 1)
        void write(const Value& value);
        template<std::uint32_t binding, typename Value, size_t count>
        requires(detail::descriptor_matches<typename Spec_::template Binding<binding>, Value>() && Spec_::template Binding<binding>::POINT.amount == count)
        void write(const std::array<Value, count>& values);
    };

    namespace detail {
        template<typename T>
        struct IsDescriptorSet : std::false_type {};
        template<typename Spec>
        struct IsDescriptorSet<TypedDescriptorSet<Spec>> : std::true_type {};
        template<typename Schema, typename... Sets, size_t... indices>
        consteval bool descriptor_sets_match(std::index_sequence<indices...>);
        template<typename Binding, typename Value>
        consteval bool descriptor_matches() {
            if constexpr (std::is_void_v<Binding> || !requires { typename Value::Payload; Value::KIND; })
                return false;
            else
                return std::same_as<typename Binding::Payload, typename Value::Payload> && Binding::POINT.binding_type == Value::KIND;
        }
        template<typename Schema, typename... Sets, size_t... indices>
        consteval bool descriptor_sets_match(std::index_sequence<indices...>) {
            if constexpr (sizeof...(Sets) != Schema::COUNT || !(IsDescriptorSet<std::remove_cvref_t<Sets>>::value && ...))
                return false;
            else
                return (std::same_as<typename std::remove_cvref_t<Sets>::Layout, typename Schema::template Set<indices>::Layout> && ...);
        }
    } // namespace detail
    template<typename Schema, typename... Sets>
    concept compatible_descriptor_sets = detail::descriptor_sets_match<Schema, Sets...>(std::index_sequence_for<Sets...>{});

    template<typename Payload_, graphic_resource::Type kind>
    TypedResourceBufferView<Payload_, kind> TypedResourceBufferView<Payload_, kind>::FromBuffer(const BufferAccessor& source, size_t count, size_t byte_offset, ResourceUse use) {
        constexpr auto usage = kind == graphic_resource::Type::UNIFORM_BUFFER ? MemoryType::UNIFORM_BUFFER : MemoryType::STORAGE_BUFFER;
        detail::validate_buffer_view(source, usage, byte_offset, count, sizeof(Payload), alignof(Payload));
        return TypedResourceBufferView({source.backend(), {}, {}, count * sizeof(Payload), byte_offset, detail::buffer_view_use(source.backend(), std::move(use))}, count);
    }
    template<typename Payload_, graphic_resource::Type kind>
    TypedResourceBufferView<Payload_, kind> TypedResourceBufferView<Payload_, kind>::view(size_t first, size_t count) const {
        auto value = _value;
        value.offset = detail::checked_view_offset(value.offset, first, count, _count, sizeof(Payload));
        value.bytes = count * sizeof(Payload);
        return TypedResourceBufferView(value, count);
    }
    template<typename Payload_, graphic_resource::Type kind, MemoryProperty property>
    TypedResourceBufferView<Payload_, kind> TypedResourceBuffer<Payload_, kind, property>::view(size_t first, size_t count) const {
        auto value = descriptor();
        value.offset = detail::checked_view_offset(0, first, count, _count, sizeof(Payload));
        value.bytes = count * sizeof(Payload);
        return TypedResourceBufferView<Payload_, kind>(value, count);
    }
    template<typename PayloadTag, graphic_resource::Type kind, MemoryProperty property>
    TypedResourceBuffer<PayloadTag, kind, property>::TypedResourceBuffer(LogicalDeviceAccessor device, std::in_place_t, size_t count)
    requires(contain<property, MemoryProperty::HOST_VISIBLE>())
        : _buffer(device, helper::checked_buffer_array_size<Payload>(count)), _count(count) {
        const auto bytes = helper::checked_buffer_array_size<Payload>(count);
        auto mapped = _buffer.data(bytes);
        std::memset(mapped.data, 0, bytes);
        _buffer.flush(mapped);
    }
    template<typename PayloadTag, graphic_resource::Type kind, MemoryProperty property>
    TypedResourceBuffer<PayloadTag, kind, property>::TypedResourceBuffer(impl::BufferRef storage, size_t count)
    requires(contain<property, MemoryProperty::HOST_VISIBLE>())
        : _buffer(std::move(storage)), _count(count) {
        const auto bytes = helper::checked_buffer_array_size<Payload>(count);
        if (_buffer.requested_size() != bytes)
            throw std::invalid_argument("Placed typed buffer size does not match its record count");
        auto mapped = _buffer.data(bytes);
        std::memset(mapped.data, 0, bytes);
        _buffer.flush(mapped);
    }
    template<typename PayloadTag, graphic_resource::Type kind, MemoryProperty property>
    impl::BufferRequest TypedResourceBuffer<PayloadTag, kind, property>::Request(size_t count) {
        return {.size = helper::checked_buffer_array_size<Payload>(count), .usage = USAGE | MemoryType::TRANSFER_DESTINATION, .properties = property};
    }
    template<typename PayloadTag, graphic_resource::Type kind, MemoryProperty property>
    TypedResourceBuffer<PayloadTag, kind, property>::TypedResourceBuffer(LogicalDeviceAccessor device, std::span<const Payload> values)
    requires(contain<property, MemoryProperty::HOST_VISIBLE>())
        : _buffer(device, helper::checked_buffer_array_size<Payload>(values.size())), _count(values.size()) {
        copy(values);
    }
    template<typename PayloadTag, graphic_resource::Type kind, MemoryProperty property>
    void TypedResourceBuffer<PayloadTag, kind, property>::copy(std::span<const Payload> values)
    requires(contain<property, MemoryProperty::HOST_VISIBLE>())
    {
        _buffer.backend().use_state()->require_idle();
        if (values.size() != _count)
            throw std::invalid_argument("Typed descriptor buffer update must preserve record count");
        if (!_buffer.copy(values.data(), values.size()))
            throw std::runtime_error("Typed descriptor buffer upload failed");
    }
    template<typename Spec>
    TypedDescriptorSet<Spec>::TypedDescriptorSet(LogicalDeviceAccessor device, graphic_resource::ManagerInterface& manager)
        : _initialized(std::make_shared<std::array<bool, Spec::BINDING_COUNT>>()), _device(device) {
        graphic_resource::BindingLayout layout(device, std::vector<graphic_resource::BindingPoint>(Spec::POINTS.begin(), Spec::POINTS.end()));
        auto [pools, resources] = manager.allocate({layout});
        if (resources.size() != 1)
            throw std::runtime_error("Typed descriptor allocation failed");
        _resource = resources.front();
        _use = std::make_shared<ResourceUseGroup>(Spec::BINDING_COUNT, _resource.data_);
    }
    template<typename Spec>
    void TypedDescriptorSet<Spec>::require_complete() const {
        if (!std::ranges::all_of(*_initialized, [](bool value) { return value; }))
            throw std::logic_error("Typed descriptor set has uninitialized bindings");
    }
    template<typename Spec_>
    template<std::uint32_t binding, typename Value>
    requires(detail::descriptor_matches<typename Spec_::template Binding<binding>, Value>() && Spec_::template Binding<binding>::POINT.amount == 1)
    void TypedDescriptorSet<Spec_>::write(const Value& value) {
        _use->require_idle();
        const auto descriptor = value.descriptor();
        std::vector<ResourceUse> uses{descriptor.use};
        detail::write_descriptor(_resource, Spec::template Binding<binding>::POINT, std::span(&descriptor, 1));
        _use->replace(Spec::BindingIndex(binding), std::move(uses));
        (*_initialized)[Spec::BindingIndex(binding)] = true;
    }
    template<typename Spec_>
    template<std::uint32_t binding, typename Value, size_t count>
    requires(detail::descriptor_matches<typename Spec_::template Binding<binding>, Value>() && Spec_::template Binding<binding>::POINT.amount == count)
    void TypedDescriptorSet<Spec_>::write(const std::array<Value, count>& values) {
        _use->require_idle();
        std::array<detail::DescriptorValue, count> descriptors{};
        std::vector<ResourceUse> uses;
        uses.reserve(count);
        for (size_t i = 0; i < count; ++i) {
            descriptors[i] = values[i].descriptor();
            uses.push_back(descriptors[i].use);
        }
        detail::write_descriptor(_resource, Spec::template Binding<binding>::POINT, descriptors);
        _use->replace(Spec::BindingIndex(binding), std::move(uses));
        (*_initialized)[Spec::BindingIndex(binding)] = true;
    }
} // namespace VSL_NAMESPACE::typed
