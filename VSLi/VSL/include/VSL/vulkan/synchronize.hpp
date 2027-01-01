#pragma once
#include "../define.hpp"
#include "../lifetime/resource_ref.hpp"

#include <memory>
#include <map>
#include <optional>

#include "device.hpp"

namespace VSL_NAMESPACE {
    namespace impl {
        // Holder のコピーと native semaphore の使用予約を区別する。未確定の Work へ移動しても予約は一つ。
        class SemaphoreUse {
            SemaphoreRef _value;

        public:
            SemaphoreUse() = default;
            SemaphoreUse(const SemaphoreUse&) = delete;
            SemaphoreUse& operator=(const SemaphoreUse&) = delete;
            SemaphoreUse(SemaphoreUse&&) noexcept = default;
            ~SemaphoreUse();
            void reserve(const SemaphoreRef& value);
            void reset() noexcept;
            const SemaphoreRef& ref() const noexcept { return _value; }
        };
    } // namespace impl

    struct SemaphoreHolder {
        // 解決済みの実体と所有単位。親Deviceはowner()->deviceから得る。
        impl::SemaphoreRef data_;

        std::size_t size() const;
        // Phase が予約中、または送信の終了が未確認なら登録を保って std::logic_error を送出する。
        // 画面表示に使った場合は回収前に present queue の処理終了を確認する。
        void destroy();
    };

    struct FenceHolder {
        // 解決済みの実体と所有単位。親Deviceはowner()->deviceから得る。
        impl::FenceRef data_;

        bool wait(std::uint64_t timeout_ns = UINT64_MAX);
        bool wait(std::uint32_t target_idx, std::uint64_t timeout_ns = UINT64_MAX);
        // 追跡中の送信の終了を確認できなければ、fenceを変更せずにstd::logic_errorを送出する。
        void reset();
        void reset(std::uint32_t target_idx);
        void destroy();
    };

    struct SynchroManager {
        std::shared_ptr<impl::SynchroManagerImpl> data_;

        SynchroManager(LogicalDeviceAccessor device);

        SemaphoreHolder create_semaphore(std::string name);
        SemaphoreHolder create_semaphore(std::string name, size_t amount);
        FenceHolder create_fence(std::string name, bool signal = false);
        FenceHolder create_fence(std::string name, size_t amount, bool signal = false);

        std::optional<SemaphoreHolder> get_semaphore(std::string name);
        std::optional<FenceHolder> get_fence(std::string name);

        bool destroy_semaphore(std::string name);
        bool destroy_fence(std::string name);

        std::optional<FenceHolder> operator[](std::string name);
    };
} // namespace VSL_NAMESPACE
