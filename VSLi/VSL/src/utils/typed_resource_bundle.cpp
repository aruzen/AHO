#include <VSL/utils/typed_resource_bundle.hpp>
#include <VSL/lifetime/descriptor_placement.hpp>
#include <VSL/lifetime/resource_placement.hpp>
#include <VSL/operation/buffer_ops.hpp>
#include <VSL/operation/descriptor_ops.hpp>
#include <VSL/vulkan/_pimpls.hpp>
#include <map>

namespace VSL_NAMESPACE::typed::detail {
    size_t bundle_frame_count(CommandManager manager) {
        return FrameResourceDomain(std::move(manager)).count;
    }
    void validate_bundle_plan(LogicalDeviceAccessor device, graphic_resource::ManagerInterface* manager, std::span<const ResourceAllocationRecord> entries) {
        if (!device.data_ || (manager && (!manager->data_ || manager->data_->device != device.data_)))
            throw std::invalid_argument("Typed bundle descriptor manager device mismatch");
        const auto limits = device.data_->parent_device->device.getProperties().limits;
        for (const auto& entry : entries) {
            if (entry.declaration.external)
                continue;
            const auto bytes = allocation_multiply(entry.elements, entry.declaration.payload_size);
            const auto maximum = entry.declaration.kind == graphic_resource::Type::UNIFORM_BUFFER ? limits.maxUniformBufferRange : limits.maxStorageBufferRange;
            if (bytes > maximum)
                throw std::out_of_range("Typed bundle buffer exceeds the device descriptor range limit");
        }
    }

    namespace {
        using Placement = lifetime::DescriptorPlacement;
        std::vector<vk::DescriptorPoolSize> pool_sizes(std::span<const BundleDescriptors::Points> layouts) {
            std::map<vk::DescriptorType, std::uint32_t> counts;
            for (const auto points : layouts)
                for (const auto& point : points) {
                    auto& count = counts[static_cast<vk::DescriptorType>(point.binding_type)];
                    if (point.amount > UINT32_MAX - count)
                        throw std::overflow_error("Typed descriptor pool size overflow");
                    count += point.amount;
                }
            std::vector<vk::DescriptorPoolSize> sizes;
            for (const auto& [type, count] : counts)
                sizes.push_back({type, count});
            return sizes;
        }

        // Buffer → pool → (layout, set) の順で構築し、set から先に解放する。
        auto bundle_slots(size_t buffers, size_t sets) {
            std::vector<storage::Slot> slots;
            storage::LayoutPlanner planner;
            const auto append = [&](auto footprint) {
                const auto slot = planner.place(footprint);
                if (!slot)
                    throw std::length_error("Typed bundle arena layout overflow");
                slots.push_back(*slot);
            };
            for (size_t i = 0; i < buffers; ++i)
                append(storage::footprint_of<impl::BufferImpl>());
            append(storage::footprint_of<Placement::Pool>());
            for (size_t i = 0; i < sets; ++i) {
                append(storage::footprint_of<Placement::Layout>());
                append(storage::footprint_of<Placement::Set>());
            }
            return slots;
        }
    } // namespace

    std::vector<impl::BufferRef> BundleDescriptors::place(LogicalDeviceAccessor device, std::span<const impl::BufferRequest> buffers, std::span<const Points> layouts) {
        if (layouts.empty())
            return place_buffers(device, buffers);
        if (layouts.size() > graphic_resource::MAX_POOL_SIZE)
            throw std::length_error("Too many descriptor sets in one typed resource scope");
        const auto sizes = pool_sizes(layouts);
        const auto slots = bundle_slots(buffers.size(), layouts.size());
        auto builder = lifetime::ArenaBuilder::Create(device.data_, slots);
        if (!builder)
            throw std::length_error("Typed bundle arena reservation failed");
        for (const auto& request : buffers)
            lifetime::emplace_resource<operation::BufferRecipe>(*builder, builder->constructed(), request).value();
        const auto pool = Placement::EmplacePool(*builder, builder->constructed(), sizes).value();
        std::vector<lifetime::SlotKey<Placement::Set>> keys;
        keys.reserve(layouts.size());
        for (const auto points : layouts) {
            const auto layout = builder->emplace<Placement::Layout, operation::BindingLayoutRecipe>(builder->constructed(), operation::layout_bindings(points)).value();
            keys.push_back(Placement::EmplaceSet(*builder, builder->constructed(), pool, layout).value());
        }
        const auto arena = std::move(*builder).publish().value();
        const auto block = arena.block(slots).value();
        std::vector<impl::BufferRef> result;
        result.reserve(buffers.size());
        for (size_t i = 0; i < buffers.size(); ++i)
            result.emplace_back(block.at<impl::BufferImpl>(slots[i].offset), arena.owner());
        _sets.reserve(keys.size());
        for (const auto key : keys)
            _sets.push_back({arena.share(key)});
        return result;
    }
} // namespace VSL_NAMESPACE::typed::detail
