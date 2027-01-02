#include "support/compute_fixture.hpp"
namespace {
    using DescriptorManagerVulkanIntegrationTest = vsl_test::ComputeVulkanIntegrationTest;
    TEST_F(DescriptorManagerVulkanIntegrationTest, MakeAndExactAllocateReturnUsableResources) {
        auto [allocated_pool, allocated] = resources->make(std::vector{*binding});
        ASSERT_EQ(allocated.size(), 1u);
        EXPECT_EQ(allocated_pool.get_manager(), &*resources);
        allocated.front().update(&*output);
        resource = allocated.front();
        ExpectSequence(execute(41), 41);
        allocated_pool.data_->resources.clear();
        auto [pools, exact] = resources->allocate(std::vector{*binding, *binding});
        ASSERT_EQ(pools.size(), 2u);
        ASSERT_EQ(exact.size(), 2u);
        EXPECT_NE(pools[0].data_, pools[1].data_);
        EXPECT_EQ(exact[0].get_pool().data_, pools[0].data_);
        EXPECT_EQ(exact[1].get_pool().data_, pools[1].data_);
        for (std::size_t i = 0; i < exact.size(); ++i) {
            exact[i].update(&*output);
            resource = exact[i];
            ExpectSequence(execute(43 + static_cast<std::uint32_t>(i)), 43 + static_cast<std::uint32_t>(i));
        }
        for (auto& entry : pools)
            entry.data_->resources.clear();
    }
    TEST_F(DescriptorManagerVulkanIntegrationTest, DefaultOverAllocatorStartsWithoutPools) {
        vsl::graphic_resource::OverAllocateManager manager(device);
        EXPECT_EQ(manager.data_->device, device.data_);
        EXPECT_TRUE(manager.pools.empty());
        EXPECT_EQ(manager.other, 0u);
    }

    TEST_F(DescriptorManagerVulkanIntegrationTest, FailedInitialWritesRollBackOnlyNewPools) {
        using namespace vsl::graphic_resource;
        auto fail_second_write = [&](ManagerInterface& manager) {
            const auto previous = manager.data_->pools;
            const std::vector layouts{*binding, *binding};
            const std::vector buffers{*output, *output};
            const std::vector<std::size_t> bindings{0, 99};
            EXPECT_THROW(manager.make(layouts, buffers, bindings), vsl::exceptions::RuntimeException);
            EXPECT_EQ(manager.data_->pools, previous);
            EXPECT_THROW(manager.allocate(layouts, buffers, bindings), vsl::exceptions::RuntimeException);
            EXPECT_EQ(manager.data_->pools, previous);
        };
        fail_second_write(*resources);
        ExpectSequence(execute(101), 101);

        OverAllocateManager manager(device);
        manager.size[Type::STORAGE_BUFFER] = 4;
        fail_second_write(manager);
        EXPECT_TRUE(manager.pools.empty());
        auto [owned, sets] = manager.allocate({*binding});
        fail_second_write(manager);
        ASSERT_EQ(manager.pools.size(), 1u);
        EXPECT_EQ(manager.pools.front().data_, owned.front().data_);
        EXPECT_NO_THROW(sets.front().update(&*output));
    }

    TEST_F(DescriptorManagerVulkanIntegrationTest, OversizedBatchDoesNotPublishAPoolOrConsumeSetSlots) {
        using namespace vsl::graphic_resource;
        const auto previous = resources->data_->pools;
        EXPECT_THROW(resources->make(std::vector(MAX_POOL_SIZE + 1, *binding)), vsl::exceptions::RuntimeException);
        EXPECT_EQ(resources->data_->pools, previous);
        auto spare = resources->make(std::map<Type, size_t>{{Type::STORAGE_BUFFER, MAX_POOL_SIZE}});
        auto [ok, first] = spare.bind(*binding);
        ASSERT_TRUE(ok);
        auto [full, rejected] = spare.bind(MAX_POOL_SIZE, *binding);
        EXPECT_FALSE(full);
        EXPECT_TRUE(rejected.empty());
        EXPECT_EQ(spare.data_->resources.size(), 1u);
        EXPECT_FALSE(std::get<0>(spare.bind(SIZE_MAX, *binding)));
        EXPECT_NO_THROW(first.update(&*output));
    }

    TEST_F(DescriptorManagerVulkanIntegrationTest, InvalidSecondLayoutRollsBackEarlierAllocations) {
        using namespace vsl::graphic_resource;
        auto invalid = *binding;
        invalid.data_ = {};
        const auto previous = resources->data_->pools;
        EXPECT_THROW(resources->allocate({*binding, invalid}), std::invalid_argument);
        EXPECT_EQ(resources->data_->pools, previous);

        OverAllocateManager manager(device);
        EXPECT_THROW(manager.allocate({*binding, invalid}), std::invalid_argument);
        EXPECT_TRUE(manager.pools.empty());
        EXPECT_TRUE(manager.data_->pools.empty());
        EXPECT_NO_THROW(manager.allocate({*binding}));
    }

    TEST_F(DescriptorManagerVulkanIntegrationTest, BusySiblingGuardsTheOverAllocatorCacheUntilCancellation) {
        using namespace vsl::graphic_resource;
        OverAllocateManager manager(device, {{Type::STORAGE_BUFFER, 2}});
        auto [owners, sets] = manager.allocate({*binding, *binding});
        ASSERT_EQ(owners[0].data_, owners[1].data_);
        auto commands = make_manager();
        auto phase = commands.start_phase<vsl::ComputePhase>();
        sets[1].resource_use()->record(commands.get_buffer());
        EXPECT_THROW(manager.destroy(manager.pools.front()), std::logic_error);
        ASSERT_EQ(manager.pools.size(), 1u);
        EXPECT_TRUE(sets[0].data_->descriptor_set);
        phase.cancel();
        manager.destroy(manager.pools.front());
        EXPECT_TRUE(manager.pools.empty());
        EXPECT_FALSE(sets[0].data_->descriptor_set);
        EXPECT_FALSE(sets[1].data_->descriptor_set);
        EXPECT_THROW(sets[1].update(&*output), std::logic_error);
    }
    TEST_F(DescriptorManagerVulkanIntegrationTest,
           OverAllocateReturnsOnePoolPerResourceAndReusesCapacity) {
        using namespace vsl::graphic_resource;
        OverAllocateManager manager(device, {{Type::STORAGE_BUFFER, 4}}, 0);
        struct ClearCycles {
            std::shared_ptr<vsl::impl::GraphicResourceManagerImpl> data;
            ~ClearCycles() {
                for (auto& owned : data->pools)
                    owned->resources.clear();
            }
        } cleanup{manager.data_};
        auto [pools, allocated] = manager.allocate(std::vector{*binding});
        EXPECT_EQ(pools.size(), allocated.size());
        ASSERT_EQ(allocated.size(), 1u);
        ASSERT_EQ(pools.size(), 1u);
        EXPECT_EQ(pools.front().data_, manager.pools.front().data_);
        EXPECT_EQ(allocated.front().get_pool().data_, pools.front().data_);
        resource = allocated.front();
        allocated.front().update(&*output);
        ExpectSequence(execute(89), 89);
        auto [again_pools, again] = manager.allocate(std::vector{*binding});
        ASSERT_EQ(again_pools.size(), 1u);
        ASSERT_EQ(again.size(), 1u);
        EXPECT_EQ(again_pools.front().data_, pools.front().data_);
        EXPECT_EQ(manager.pools.size(), 1u);
        for (auto& entry : manager.data_->pools)
            entry->resources.clear();
    }
} // namespace
namespace {
    TEST_F(DescriptorManagerVulkanIntegrationTest, TemplateMakeAndAllocateOverloadsUpdateTheirBuffers) {
        auto& manager = static_cast<vsl::graphic_resource::ManagerInterface&>(*resources);
        auto use = [&](auto allocated, std::uint32_t base) {
            ASSERT_EQ(allocated.size(), 1u);
            resource = allocated.front();
            ExpectSequence(execute(base), base);
        };
        auto [make_pool, make_resources] = manager.make(std::vector{*binding}, std::vector{*output});
        use(make_resources, 59);
        auto [bound_pool, bound_resources] =
            manager.make(std::vector{*binding}, std::vector{*output}, std::vector<std::size_t>{0});
        use(bound_resources, 61);
        auto [allocate_pools, allocated] = manager.allocate(std::vector{*binding}, std::vector{*output});
        EXPECT_EQ(allocate_pools.size(), 1u);
        use(allocated, 67);
        auto [explicit_pools, explicit_resources] =
            manager.allocate(std::vector{*binding}, std::vector{*output}, std::vector<std::size_t>{0});
        EXPECT_EQ(explicit_pools.size(), 1u);
        use(explicit_resources, 71);
    }
    TEST_F(DescriptorManagerVulkanIntegrationTest, OverAllocatorDestroyReleasesItsOwnedPool) {
        using namespace vsl::graphic_resource;
        OverAllocateManager manager(device, {{Type::STORAGE_BUFFER, 1}}, 0);
        ASSERT_EQ(manager.pools.size(), 1u);
        auto allocated_pool = manager.pools.front();
        manager.destroy(allocated_pool);
        EXPECT_TRUE(manager.pools.empty());
        EXPECT_TRUE(manager.data_->pools.empty());
        EXPECT_FALSE(allocated_pool.data_->descriptor_pool);
        manager.destroy(allocated_pool);
        EXPECT_FALSE(allocated_pool.data_->descriptor_pool);
    }
} // namespace

namespace {
    TEST_F(DescriptorManagerVulkanIntegrationTest, ExactDestroyInvalidatesTheHandleAndBreaksItsResourceCycle) {
        auto [owned, allocated] = resources->make(std::vector{*binding});
        std::weak_ptr<vsl::impl::GraphicResourcePoolImpl> weak_pool = owned.data_;
        std::weak_ptr<vsl::impl::GraphicResourceImpl> weak_resource = allocated.front().data_;
        resources->destroy(owned);
        EXPECT_FALSE(owned.data_->descriptor_pool);
        EXPECT_TRUE(owned.data_->resources.empty());
        // Keep failure diagnostics safe on the old implementation, whose Vulkan pool is already destroyed.
        owned.data_->descriptor_pool = nullptr;
        owned.data_->resources.clear();
        resources->destroy(owned);
        allocated.clear();
        EXPECT_TRUE(weak_resource.expired());
        owned.data_.reset();
        EXPECT_TRUE(weak_pool.expired());
        ExpectSequence(execute(131), 131);
    }
    TEST_F(DescriptorManagerVulkanIntegrationTest, DestroyAcceptsCacheAliasesAndEmptyPoolsWithoutDanglingReferences) {
        using namespace vsl::graphic_resource;
        OverAllocateManager manager(device, {{Type::STORAGE_BUFFER, 1}});
        auto retained = manager.pools.front();
        manager.destroy(manager.pools.front());
        EXPECT_TRUE(manager.pools.empty());
        EXPECT_TRUE(manager.data_->pools.empty());
        EXPECT_FALSE(retained.data_->descriptor_pool);
        manager.destroy(Pool{});
        resources->destroy(Pool{});
    }
    TEST_F(DescriptorManagerVulkanIntegrationTest, DestroyLeavesAnotherManagersPoolIntact) {
        using namespace vsl::graphic_resource;
        OverAllocateManager manager(device, {{Type::STORAGE_BUFFER, 1}});
        auto foreign = manager.pools.front();
        resources->destroy(foreign);
        EXPECT_TRUE(static_cast<bool>(foreign.data_->descriptor_pool));
        EXPECT_EQ(manager.pools.front().data_, foreign.data_);
        EXPECT_EQ(manager.data_->pools.size(), 1u);
        struct ClearCycles {
            std::shared_ptr<vsl::impl::GraphicResourceManagerImpl> data;
            ~ClearCycles() {
                for (auto& owned : data->pools)
                    owned->resources.clear();
            }
        } cleanup{manager.data_};
        auto [success, allocated] = foreign.bind(*binding);
        ASSERT_TRUE(success);
        allocated.update(&*output, 0, Type::STORAGE_BUFFER);
        resource = allocated;
        ExpectSequence(execute(137), 137);
    }
} // namespace

#include <type_traits>
namespace {
    using ResourceManagerInterface = vsl::graphic_resource::ManagerInterface;
    static_assert(std::has_virtual_destructor_v<ResourceManagerInterface>);
    struct StubResourceManager : ResourceManagerInterface {
        std::tuple<std::vector<vsl::graphic_resource::Pool>, std::vector<vsl::graphic_resource::Resource>>
        allocate(std::vector<vsl::graphic_resource::BindingLayout>) override { return {}; }
        void destroy(const vsl::graphic_resource::Pool&) override {}
    };
    TEST(ResourceManagerLifetimeTest, BaseOwnerRunsTheDerivedDestructor) {
        struct TrackedManager : StubResourceManager {
            bool& destroyed;
            explicit TrackedManager(bool& destroyed) : destroyed(destroyed) {}
            ~TrackedManager() { destroyed = true; }
        };
        bool destroyed = false;
        std::unique_ptr<ResourceManagerInterface> manager = std::make_unique<TrackedManager>(destroyed);
        EXPECT_FALSE(destroyed);
        manager.reset();
        EXPECT_TRUE(destroyed);
    }
    TEST(ResourceManagerLifetimeTest, MovesTransferOwnershipAndCopiesShareIt) {
        StubResourceManager original;
        original.data_ = std::make_shared<vsl::impl::GraphicResourceManagerImpl>();
        const auto data = original.data_;
        StubResourceManager copied = original;
        EXPECT_EQ(copied.data_, data);
        StubResourceManager moved = std::move(original);
        EXPECT_FALSE(original.data_);
        EXPECT_EQ(moved.data_, data);
        StubResourceManager assigned;
        assigned = std::move(moved);
        EXPECT_FALSE(moved.data_);
        EXPECT_EQ(assigned.data_, data);
        original = copied;
        EXPECT_EQ(original.data_, data);
    }
} // namespace

namespace {
    TEST_F(DescriptorManagerVulkanIntegrationTest, LazyOverAllocatorReturnsItsNewPoolAndCachesItForReuse) {
        using namespace vsl::graphic_resource;
        OverAllocateManager manager(device);
        struct ClearCycles {
            std::shared_ptr<vsl::impl::GraphicResourceManagerImpl> data;
            ~ClearCycles() {
                for (auto& owned : data->pools)
                    owned->resources.clear();
            }
        } cleanup{manager.data_};
        auto [pools, allocated] = manager.allocate(std::vector{*binding});
        ASSERT_EQ(pools.size(), 1u);
        ASSERT_EQ(allocated.size(), 1u);
        ASSERT_EQ(manager.pools.size(), 1u);
        EXPECT_EQ(pools.front().data_, manager.pools.front().data_);
        EXPECT_EQ(allocated.front().get_pool().data_, pools.front().data_);
        allocated.front().update(&*output);
        resource = allocated.front();
        ExpectSequence(execute(97), 97);
        auto [empty_pools, empty_resources] = manager.allocate(std::vector<BindingLayout>{});
        EXPECT_TRUE(empty_pools.empty());
        EXPECT_TRUE(empty_resources.empty());
        EXPECT_EQ(manager.pools.size(), 1u);
    }
} // namespace

#include <atomic>
#include <iostream>
#include <limits>
namespace {
    class DescriptorPoolValidationVulkanIntegrationTest : public vsl_test::VulkanIntegrationTest {
        VkDebugUtilsMessengerEXT _messenger = VK_NULL_HANDLE;
        PFN_vkDestroyDebugUtilsMessengerEXT _destroy_messenger = nullptr;
        std::atomic<unsigned> _validation_errors{0};
        static VKAPI_ATTR VkBool32 VKAPI_CALL RecordError(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                                          VkDebugUtilsMessageTypeFlagsEXT, const VkDebugUtilsMessengerCallbackDataEXT* message, void* user);
        void SetUp() override;
        void TearDown() override {
            EXPECT_EQ(_validation_errors.load(), 0u) << "Descriptor pool operations emitted validation errors";
            if (_messenger)
                _destroy_messenger(instance->instance, _messenger, nullptr);
            VulkanIntegrationTest::TearDown();
        }
    };
    TEST_F(DescriptorPoolValidationVulkanIntegrationTest, MakeAllocatesAllArrayElementsAcrossLayoutsAndBindings) {
        using namespace vsl::graphic_resource;
        ExactAllocateManager manager(device);
        BindingLayout first(device, {{0, Type::STORAGE_BUFFER, vsl::ShaderFlag::COMPUTE, 4},
                                     {3, Type::UNIFORM_BUFFER, vsl::ShaderFlag::COMPUTE, 2}});
        BindingLayout second(device, {{1, Type::STORAGE_BUFFER, vsl::ShaderFlag::COMPUTE, 3}});
        auto [array_pool, allocated] = manager.make(std::vector{first, second},
                                                    std::map<Type, std::size_t>{{Type::STORAGE_BUFFER, 2}, {Type::UNIFORM_BUFFER, 1}});
        struct ClearResources {
            vsl::GraphicResourcePool pool;
            ~ClearResources() { pool.data_->resources.clear(); }
        } cleanup{array_pool};
        ASSERT_EQ(allocated.size(), 2u);
        EXPECT_EQ(allocated[0].get_pool().data_, array_pool.data_);
        EXPECT_EQ(allocated[1].get_pool().data_, array_pool.data_);
        EXPECT_TRUE(static_cast<bool>(allocated[0].data_->descriptor_set));
        EXPECT_TRUE(static_cast<bool>(allocated[1].data_->descriptor_set));
        BindingLayout spare(device, {{0, Type::STORAGE_BUFFER, vsl::ShaderFlag::COMPUTE, 2},
                                     {1, Type::UNIFORM_BUFFER, vsl::ShaderFlag::COMPUTE, 1}});
        auto [success, additional] = array_pool.bind(spare);
        ASSERT_TRUE(success); // The explicit counts are extra capacity beyond the layouts.
        EXPECT_EQ(additional.get_pool().data_, array_pool.data_);
    }
} // namespace

namespace {
    TEST_F(DescriptorPoolValidationVulkanIntegrationTest, RejectsLayoutTotalsBeyondNativeCapacityBeforeCreatingAPool) {
        using namespace vsl::graphic_resource;
        ExactAllocateManager manager(device);
        BindingLayout array(device, 0, Type::STORAGE_BUFFER, vsl::ShaderFlag::COMPUTE, 4);
        EXPECT_THROW(manager.make(std::vector{array},
                                  std::map<Type, std::size_t>{{Type::STORAGE_BUFFER, UINT32_MAX}}),
                     vsl::exceptions::RuntimeException);
        EXPECT_TRUE(manager.data_->pools.empty());
        for (auto& pool : manager.data_->pools)
            pool->resources.clear(); // Clean up a pool created by the old implementation, too.
    }
#if SIZE_MAX > UINT32_MAX
    TEST_F(DescriptorPoolValidationVulkanIntegrationTest, RejectsOversizedExplicitAndFallbackCountsBeforeCreatingAPool) {
        using namespace vsl::graphic_resource;
        ExactAllocateManager manager(device);
        const auto overflow = std::size_t{UINT32_MAX} + 1;
        EXPECT_THROW(manager.make(std::map<Type, std::size_t>{{Type::STORAGE_BUFFER, overflow}}),
                     vsl::exceptions::RuntimeException);
        EXPECT_THROW(manager.make(std::map<Type, std::size_t>{}, overflow), vsl::exceptions::RuntimeException);
        EXPECT_TRUE(manager.data_->pools.empty());
    }
#endif
} // namespace

namespace {
    TEST_F(DescriptorManagerVulkanIntegrationTest, EmptyExactAllocationCreatesNoPoolOrResource) {
        const auto previous = resources->data_->pools.size();
        auto [pools, allocated] = resources->allocate(std::vector<vsl::graphic_resource::BindingLayout>{});
        EXPECT_TRUE(pools.empty());
        EXPECT_TRUE(allocated.empty());
        EXPECT_EQ(resources->data_->pools.size(), previous);
    }

    VKAPI_ATTR VkBool32 VKAPI_CALL DescriptorPoolValidationVulkanIntegrationTest::RecordError(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                                                                              VkDebugUtilsMessageTypeFlagsEXT, const VkDebugUtilsMessengerCallbackDataEXT* message, void* user) {
        if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
            ++*static_cast<std::atomic<unsigned>*>(user);
            std::cerr << message->pMessageIdName << ": " << message->pMessage << '\n';
            return VK_TRUE; // Abort an invalid Vulkan call before it reaches the driver.
        }
        return VK_FALSE;
    }

    void DescriptorPoolValidationVulkanIntegrationTest::SetUp() {
        require_validation = true;
        VulkanIntegrationTest::SetUp();
        if (HasFatalFailure() || IsSkipped())
            return;
        const auto create = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
            instance->instance.getProcAddr("vkCreateDebugUtilsMessengerEXT"));
        _destroy_messenger = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
            instance->instance.getProcAddr("vkDestroyDebugUtilsMessengerEXT"));
        ASSERT_NE(create, nullptr);
        ASSERT_NE(_destroy_messenger, nullptr);
        VkDebugUtilsMessengerCreateInfoEXT info{};
        info.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
        info.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        info.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                           VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        info.pfnUserCallback = RecordError;
        info.pUserData = &_validation_errors;
        ASSERT_EQ(create(instance->instance, &info, nullptr, &_messenger), VK_SUCCESS);
    }
} // namespace
