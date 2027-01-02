#pragma once
#include "command.hpp"
#include <initializer_list>
#include <memory>
#include <span>
#include <vector>

namespace VSL_NAMESPACE {
    namespace graphic_resource {
        enum class Type : unsigned int;
    }
    namespace typed::detail {
        struct StaticPlacement;
    }
    // Observes the terminal result without keeping the submission or its retained frame alive.
    class CompletionObservation {
        std::weak_ptr<impl::SubmissionImpl> _submission;
        std::shared_ptr<const Completion::Status> _terminal;

    public:
        CompletionObservation() = default;
        explicit CompletionObservation(const Completion& completion);
        Completion::Status status() const;
        explicit operator bool() const { return bool(_terminal); }
    };

    // Weak observations also allow a submission to retain a frame containing this state.
    class ResourceUseState {
        mutable std::vector<std::weak_ptr<impl::SubmissionImpl>> _uses;
        void discard_finished() const;

    public:
        ResourceUseState() = default;
        ResourceUseState(const ResourceUseState&) = delete;
        ResourceUseState& operator=(const ResourceUseState&) = delete;
        bool busy() const;
        bool wait(std::uint64_t timeout = UINT64_MAX) const;
        // 未送信の使用を先に検査し、全状態で一つのタイムアウトを共有する。空の世代は無視する。
        static bool WaitAll(std::initializer_list<const ResourceUseState*> states, std::uint64_t timeout = UINT64_MAX);
        void require_idle() const;
        void check_available(const Completion& completion) const;
        void mark_used(Completion completion) const;
    };

    struct ResourceUse {
        std::shared_ptr<ResourceUseState> state;
        // Snapshot of the actual resource, excluding state and its Completions.
        std::shared_ptr<void> owner;
        // 上位の論理資源など、寿命を延長せず使用を通知する追加の状態。
        std::weak_ptr<ResourceUseState> observer{};
        void record(const CommandBuffer& buffer) const;
    };

    namespace impl {
        struct DescriptorElement {
            ResourceUse use;
            std::shared_ptr<void> storage, sampler;
            ResourceUseState* local = nullptr;
            void record(const CommandBuffer& buffer, const Completion& completion) const;
        };
    } // namespace impl

    // Descriptor bindings are read at recording time, including updates made after bind_resources().
    class ResourceUseGroup {
        friend struct typed::detail::StaticPlacement;
        friend struct impl::GraphicResourceImpl;
        struct BlockUse {
            std::shared_ptr<void> owner;
            void (*mark)(void*, const Completion&);
        };
        struct FixedRecording {
            std::vector<BlockUse> blocks;
            std::vector<size_t> external;
        };
        ResourceUseState _state;
        // set 内からは弱参照だけを持つ。外部の group は set と同じ control block の alias。
        std::weak_ptr<impl::GraphicResourceImpl> _set;
        // 配列の位置は layout の宣言順。binding 番号は疎でもよい。
        struct Binding {
            std::uint32_t number, count;
            graphic_resource::Type type;
            std::vector<impl::DescriptorElement> elements;
        };
        std::vector<Binding> _bindings;
        std::unique_ptr<const FixedRecording> _fixed;

        explicit ResourceUseGroup(const impl::ResourceBindingLayoutImpl& layout);

    public:
        void require_idle() const;
        void record(const CommandBuffer& buffer) const;
        size_t fixed_block_count() const noexcept { return _fixed ? _fixed->blocks.size() : 0; }
    };
} // namespace VSL_NAMESPACE
