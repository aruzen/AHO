//
// Created by morimoto_hibiki on 2025/10/24.
//

#ifndef AHO_ALL_DESCRIPTOR_SET_MANAGER_H
#define AHO_ALL_DESCRIPTOR_SET_MANAGER_H

#include <utility>

#include "../define.hpp"

#include "descriptor.hpp"

namespace VSL_NAMESPACE::graphic_resource {
    /*
     * 珍しく仮想関数による抽象化で実装しているが
     * makeなどを仮想関数でポリモーフィズムをおこなわないとAHO側のEngineに影響が出そうだからである
     */

    struct ManagerInterface {
        ManagerInterface();
        ManagerInterface(const ManagerInterface& other);
        ManagerInterface& operator=(const ManagerInterface& other);
        ManagerInterface(ManagerInterface&& other) noexcept;
        ManagerInterface& operator=(ManagerInterface&& other) noexcept;
        virtual ~ManagerInterface();
        // 戻り値のvectorのサイズが同じになることを保証します
        virtual std::tuple<std::vector<Pool>, std::vector<Resource>>
        allocate(std::vector<BindingLayout> layouts) = 0;

        template<can_convert_graphic_resource T>
        std::tuple<std::vector<Pool>, std::vector<Resource>>
        allocate(std::vector<BindingLayout> layouts, std::vector<T> buffers);

        template<can_convert_graphic_resource T>
        std::tuple<std::vector<Pool>, std::vector<Resource>>
        allocate(std::vector<BindingLayout> layouts, std::vector<T> buffers, std::vector<size_t> bindings);

        Pool make(std::map<Type, size_t> count, size_t other = 0);

        std::tuple<Pool, std::vector<Resource>>
        make(std::vector<BindingLayout> layouts, std::map<Type, size_t> count = {}, size_t other = 0);

        template<can_convert_graphic_resource T>
        std::tuple<Pool, std::vector<Resource>>
        make(std::vector<BindingLayout> layouts, std::vector<T> buffers);

        template<can_convert_graphic_resource T>
        std::tuple<Pool, std::vector<Resource>>
        make(std::vector<BindingLayout> layouts, std::vector<T> buffers, std::vector<size_t> bindings);

        std::shared_ptr<impl::GraphicResourceManagerImpl> data_;

        virtual void destroy(const Pool& pool) = 0;

    protected:
        // 初期書き込みまでを一単位とし、失敗時はこの呼び出しが追加した pool だけを外す。
        class AllocationScope {
            ManagerInterface& _manager;
            size_t _count;
            int _exceptions;

        public:
            explicit AllocationScope(ManagerInterface& manager);
            AllocationScope(const AllocationScope&) = delete;
            AllocationScope& operator=(const AllocationScope&) = delete;
            ~AllocationScope();
        };
        virtual void rollback_pools(size_t count) noexcept;

    private:
        std::shared_ptr<impl::GraphicResourceManagerIdentity> _identity;
    };

    /*
     * allocateがLayoutごとにPoolを取ることを保証します。
     * 必要がなくなった時にPoolを解放しても他のリソースには影響がありません。
     * 一時的に使用するようなリソースに使用してください。
     */
    struct ExactAllocateManager : public ManagerInterface {
        ExactAllocateManager(LogicalDeviceAccessor device);

        std::tuple<std::vector<Pool>, std::vector<Resource>> allocate(std::vector<BindingLayout> layouts) override;

        void destroy(const Pool& pool) override;
    };

    /*
     * 最初に大きめのPoolを作った後allocateではそのPoolから割り当てられます。
     * Poolの解放は慎重に行ってください。
     */
    struct OverAllocateManager : public ManagerInterface {
        std::map<Type, size_t> size;
        size_t other = 0;
        std::vector<Pool> pools;

        OverAllocateManager(LogicalDeviceAccessor device);
        OverAllocateManager(LogicalDeviceAccessor device, std::map<Type, size_t> size, size_t other = 0);

        std::tuple<std::vector<Pool>, std::vector<Resource>> allocate(std::vector<BindingLayout> layouts) override;

        void destroy(const Pool& pool) override;

    private:
        void rollback_pools(size_t count) noexcept override;
    };
} // namespace VSL_NAMESPACE::graphic_resource

namespace VSL_NAMESPACE {
    using GraphicResourceManager = graphic_resource::ExactAllocateManager;
}

// ==================================================================================

template<VSL_NAMESPACE::graphic_resource::can_convert_graphic_resource T>
std::tuple<std::vector<VSL_NAMESPACE::graphic_resource::Pool>, std::vector<VSL_NAMESPACE::graphic_resource::Resource>>
VSL_NAMESPACE::graphic_resource::ManagerInterface::allocate(std::vector<BindingLayout> layouts, std::vector<T> buffers) {
    return allocate(std::move(layouts), std::move(buffers), {});
}

template<VSL_NAMESPACE::graphic_resource::can_convert_graphic_resource T>
std::tuple<std::vector<VSL_NAMESPACE::graphic_resource::Pool>, std::vector<VSL_NAMESPACE::graphic_resource::Resource>>
VSL_NAMESPACE::graphic_resource::ManagerInterface::allocate(std::vector<BindingLayout> layouts, std::vector<T> buffers,
                                                            std::vector<size_t> bindings) {
    AllocationScope scope(*this);
    auto [pools, resources] = allocate(std::move(layouts));

    for (size_t i = 0; i < resources.size() && i < buffers.size(); i++) {
        if (i < bindings.size())
            resources[i].update(buffers[i], bindings[i]);
        else
            resources[i].update(buffers[i], 0);
    }

    return {std::move(pools), std::move(resources)};
}

template<VSL_NAMESPACE::graphic_resource::can_convert_graphic_resource T>
std::tuple<VSL_NAMESPACE::graphic_resource::Pool, std::vector<VSL_NAMESPACE::graphic_resource::Resource>>
VSL_NAMESPACE::graphic_resource::ManagerInterface::make(std::vector<BindingLayout> layouts, std::vector<T> buffers) {
    return make(std::move(layouts), std::move(buffers), {});
}

template<VSL_NAMESPACE::graphic_resource::can_convert_graphic_resource T>
std::tuple<VSL_NAMESPACE::GraphicResourcePool, std::vector<VSL_NAMESPACE::GraphicResource>>
VSL_NAMESPACE::graphic_resource::ManagerInterface::make(std::vector<BindingLayout> layouts, std::vector<T> buffers,
                                                        std::vector<size_t> bindings) {
    AllocationScope scope(*this);
    auto [pool, resources] = make(std::move(layouts));

    for (size_t i = 0; i < resources.size() && i < buffers.size(); i++) {
        if (i < bindings.size())
            resources[i].update(buffers[i], bindings[i]);
        else
            resources[i].update(buffers[i], 0);
    }

    return {std::move(pool), std::move(resources)};
}

#endif //AHO_ALL_DESCRIPTOR_SET_MANAGER_H
