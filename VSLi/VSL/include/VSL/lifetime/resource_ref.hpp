#pragma once
#include "../vulkan/pv.hpp"

#include <memory>
#include <utility>

namespace VSL_NAMESPACE {
    class ResourceUseState;

    namespace impl {
        // 解決済みの実体と、それを含む所有単位(header)への強い参照の組。
        // 実体はheaderと同じ確保の中(単独配置)か同じarenaの中にあり、ownerが生存する間だけ有効。
        // 演算は実体を直接使い、親Deviceはowner()->deviceから得る。移動元は実体とownerの両方が空になる。
        template<class T>
        class ResourceRef {
            T* _impl = nullptr;
            std::shared_ptr<ResourceHeader> _owner;

        public:
            ResourceRef() = default;
            ResourceRef(T& impl, std::shared_ptr<ResourceHeader> owner) noexcept : _impl(&impl), _owner(std::move(owner)) {}
            ResourceRef(const ResourceRef&) = default;
            ResourceRef& operator=(const ResourceRef&) = default;
            ResourceRef(ResourceRef&& other) noexcept : _impl(std::exchange(other._impl, nullptr)), _owner(std::move(other._owner)) {}
            ResourceRef& operator=(ResourceRef&& other) noexcept;
            ~ResourceRef() = default;

            T* get() const noexcept { return _impl; }
            T* operator->() const noexcept { return _impl; }
            T& operator*() const noexcept { return *_impl; }
            // 所有単位の延命・GPU完了までの保持に使う。
            // rvalueからは参照ではなく所有値を返す。
            const std::shared_ptr<ResourceHeader>& owner() const& noexcept { return _owner; }
            std::shared_ptr<ResourceHeader> owner() const&& noexcept { return _owner; }
            explicit operator bool() const noexcept { return _impl != nullptr; }
            bool operator==(const ResourceRef& other) const noexcept { return _impl == other._impl; }
        };

        // 所有単位を延命しない参照。lockで所有単位が生きていればResourceRefを返し、そうでなければ空を返す。
        template<class T>
        class WeakResourceRef {
            T* _impl = nullptr;
            std::weak_ptr<ResourceHeader> _owner;

        public:
            WeakResourceRef() = default;
            WeakResourceRef(const ResourceRef<T>& source) noexcept : _impl(source.get()), _owner(source.owner()) {}
            ResourceRef<T> lock() const noexcept;
            void reset() noexcept;
            bool expired() const noexcept { return _owner.expired(); }
        };

        // Bufferの参照。物理世代の使用状態を併せて返す。
        class BufferRef : public ResourceRef<BufferImpl> {
        public:
            using ResourceRef<BufferImpl>::ResourceRef;
            // 物理世代の使用状態。所有単位のcontrol blockを共有するaliasing参照で、別の確保を行わない。空の参照では空。
            std::shared_ptr<ResourceUseState> use_state() const;
        };

        using ImageRef = ResourceRef<ImageImpl>;
        using SamplerRef = ResourceRef<SamplerImpl>;
        using BindingLayoutRef = ResourceRef<ResourceBindingLayoutImpl>;
        using ShaderRef = ResourceRef<ShaderImpl>;
        using RenderPassRef = ResourceRef<RenderPassImpl>;
        using PipelineLayoutRef = ResourceRef<PipelineLayoutImpl>;
        using PipelineRef = ResourceRef<PipelineImpl>;
        using FrameBufferRef = ResourceRef<FrameBufferImpl>;
        using CommandPoolRef = ResourceRef<CommandPoolImpl>;
        using SemaphoreRef = ResourceRef<SemaphoreImpl>;
        using FenceRef = ResourceRef<FenceImpl>;
        using SwapchainRef = ResourceRef<SwapchainImpl>;

        template<class T>
        ResourceRef<T> WeakResourceRef<T>::lock() const noexcept {
            auto owner = _owner.lock();
            return owner ? ResourceRef<T>(*_impl, std::move(owner)) : ResourceRef<T>{};
        }

        template<class T>
        void WeakResourceRef<T>::reset() noexcept {
            _impl = nullptr;
            _owner.reset();
        }

        template<class T>
        ResourceRef<T>& ResourceRef<T>::operator=(ResourceRef&& other) noexcept {
            _impl = std::exchange(other._impl, nullptr);
            _owner = std::move(other._owner);
            return *this;
        }
    } // namespace impl
} // namespace VSL_NAMESPACE
