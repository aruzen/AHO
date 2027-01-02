#include <VSL/vulkan/resource_use.hpp>
#include <VSL/storage/buffer_impl.hpp>
#include <VSL/vulkan/_pimpls.hpp>
#include "submission.hpp"
#include <algorithm>
#include <chrono>
#include <stdexcept>

namespace VSL_NAMESPACE {
    namespace {
        using UseList = std::vector<std::weak_ptr<impl::SubmissionImpl>>;

        // 保存済みの結果が送信済みの使用を、一覧の外で所有して観測する。
        // 観測で解放した保持のdeleterが一覧へ再入しても、一覧の要素・iterator・終端を参照しない。
        // 一覧の多くは空か1件のため、2件目から動的に確保する。
        class SubmittedUses {
            std::shared_ptr<impl::SubmissionImpl> _first;
            std::vector<std::shared_ptr<impl::SubmissionImpl>> _rest;

        public:
            // 保存済みの結果が送信済みの使用を1回の走査で集め、未送信の使用があればtrueを返す。
            // 未送信の使用があっても、残りの送信済みの使用は集め続ける。GPUは照会しない。
            bool add(const UseList& uses);
            // 集めた送信を順に観測し、visitがfalseを返した時点で止める。観測のエラーはそのまま伝える。
            template<class Visit>
            bool observe(Visit&& visit) const;
        };

        // 保存済みの結果で終了が確定した使用を一覧から外す。GPUは照会しない。
        void discard_terminal(UseList& uses) noexcept;
        // 全状態で共有するタイムアウトの残り。
        std::uint64_t remaining(std::chrono::steady_clock::time_point start, std::uint64_t timeout) noexcept;

        bool SubmittedUses::add(const UseList& uses) {
            bool pending = false;
            for (const auto& use : uses) {
                auto held = use.lock();
                if (!held)
                    continue;
                pending = pending || held->status == Completion::Status::PENDING;
                if (held->status != Completion::Status::SUBMITTED)
                    continue;

                if (!_first)
                    _first = std::move(held);
                else
                    _rest.push_back(std::move(held));
            }
            return pending;
        }

        template<class Visit>
        bool SubmittedUses::observe(Visit&& visit) const {
            if (!_first)
                return true;
            if (!visit(Completion{_first}))
                return false;
            return std::ranges::all_of(_rest, [&](const auto& held) { return visit(Completion{held}); });
        }

        void discard_terminal(UseList& uses) noexcept {
            std::erase_if(uses, [](const auto& use) {
                const auto held = use.lock();
                return !held || held->status == Completion::Status::COMPLETE || held->status == Completion::Status::CANCELLED;
            });
        }

        std::uint64_t remaining(std::chrono::steady_clock::time_point start, std::uint64_t timeout) noexcept {
            if (timeout == UINT64_MAX)
                return UINT64_MAX;
            const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count();
            return std::uint64_t(elapsed) < timeout ? timeout - std::uint64_t(elapsed) : 0;
        }
    } // namespace

    CompletionObservation::CompletionObservation(const Completion& completion) : _submission(completion.data_) {
        if (!completion)
            return;
        auto& terminal = completion.data_->observed_status;
        if (!terminal)
            terminal = std::make_shared<Completion::Status>(completion.status());
        _terminal = terminal;
    }
    Completion::Status CompletionObservation::status() const {
        if (auto submission = _submission.lock())
            return Completion{std::move(submission)}.status();
        return _terminal ? *_terminal : Completion::Status::CANCELLED;
    }

    void ResourceUseState::discard_finished() const {
        // GPUの完了の観測は保持を解放し、deleterがこの一覧へ再入して登録・整理し得る。
        // 観測を一覧の外で済ませてから、CPU側の一覧を保存済みの結果だけで整理する。
        // 未送信の使用があっても、他の送信の観測を続ける。
        SubmittedUses submitted;
        submitted.add(_uses);
        submitted.observe([](const Completion& completion) {
            completion.status();
            return true;
        });
        discard_terminal(_uses);
    }
    bool ResourceUseState::busy() const {
        discard_finished();
        return !_uses.empty();
    }
    bool ResourceUseState::wait(std::uint64_t timeout) const {
        return WaitAll({this}, timeout);
    }
    bool ResourceUseState::WaitAll(std::initializer_list<const ResourceUseState*> states, std::uint64_t timeout) {
        const auto start = std::chrono::steady_clock::now();
        // 最初の観測より前に全状態から、未送信の使用を拒否し、入口の送信済みの使用を集める。
        // 観測の再入で登録・送信された使用は、待機の対象にしない。
        SubmittedUses submitted;
        for (const auto* state : states)
            if (state && submitted.add(state->_uses))
                return false;
        if (!submitted.observe([&](const Completion& completion) { return completion.wait(remaining(start, timeout)); }))
            return false;
        // 観測から再登録された使用も残さないよう、全状態を保存済みの結果だけで判定する。
        return std::ranges::none_of(states, [](const auto* state) {
            if (!state)
                return false;
            discard_terminal(state->_uses);
            return !state->_uses.empty();
        });
    }
    void ResourceUseState::require_idle() const {
        if (busy())
            throw std::logic_error("Resource is still in use");
    }
    void ResourceUseState::check_available(const Completion& completion) const {
        if (!completion || completion.status() != Completion::Status::PENDING)
            throw std::logic_error("Resource use requires a recording phase");
        discard_finished();
        if (std::ranges::any_of(_uses, [&](const auto& use) { return use.lock() != completion.data_; }))
            throw std::logic_error("Resource is in use by another phase");
    }
    void ResourceUseState::mark_used(Completion completion) const {
        // 登録だけを行い、GPUの完了は照会しない。観測で確定した保持を解放すると、
        // 前の送信のdeleterが記録途中の呼び出し元のCommandやBufferを代入し得る。
        const auto& result = completion.data_;
        if (!result || result->status != Completion::Status::PENDING)
            throw std::logic_error("Resource use requires a recording phase");

        // 保存済みの結果で終了が確定したものだけを除き、未観測の送信は次の明示的な観測まで残す。
        bool registered = false;
        std::erase_if(_uses, [&](const auto& use) {
            const auto held = use.lock();
            if (!held || held->status == Completion::Status::COMPLETE || held->status == Completion::Status::CANCELLED)
                return true;
            registered = registered || held == result;
            return false;
        });
        if (!registered)
            _uses.push_back(result);
    }
    void ResourceUse::record(const CommandBuffer& buffer) const {
        impl::record_buffer_use(buffer, {}, *this);
    }
    void impl::record_buffer_use(const CommandBuffer& buffer, std::span<const BufferRef> sources, const ResourceUse& extra) {
        if (sources.empty() && !extra.state && !extra.owner.use_count() && extra.observer.expired())
            return;
        record_buffer_uses(buffer, {{sources, extra}});
    }
    void impl::record_buffer_uses(const CommandBuffer& buffer, std::initializer_list<BufferUse> uses) {
        const auto completion = buffer.completion();
        size_t owners = 0;
        for (const auto& [sources, extra] : uses) {
            for (const auto& source : sources)
                if (!source || !source.owner() || !buffer.data_ || !buffer.data_->command_pool || !buffer.data_->command_pool.owner() ||
                    source.owner()->device != buffer.data_->command_pool.owner()->device)
                    throw std::invalid_argument("Buffer binding requires a buffer on the command device");
            const bool has_owner = extra.owner.use_count() != 0;
            if (!completion && (extra.state || has_owner || !extra.observer.expired()))
                throw std::logic_error("Tracked resources require a recording phase");
            owners += sources.size() + (has_owner ? 1 : 0);
        }
        if (!completion)
            return;
        // 登録の経路ではGPUを照会しない。保存済みの結果だけで記録中かを確かめる。
        if (completion.data_->status != Completion::Status::PENDING)
            throw std::logic_error("Tracked resources require a recording phase");

        // コピーの両端を含めて、検査と保持領域の予約を使用登録より先に済ませる。
        CompletionRetention retention(buffer, owners);
        for (const auto& [sources, extra] : uses) {
            const auto additional = extra.observer.lock();
            for (const auto& source : sources) {
                retention.add(source.owner());
                auto& physical = source->use;
                if (&physical != extra.state.get() && &physical != additional.get())
                    physical.mark_used(completion);
            }
            retention.add(extra.owner);
            if (extra.state)
                extra.state->mark_used(completion);
            if (additional && additional != extra.state)
                additional->mark_used(completion);
        }
        retention.commit();
    }
    void impl::prepare_image_transfer(const CommandBuffer& buffer, const CommandManager& manager, const ImageRef& image,
                                      const BufferRef& storage, const ResourceUse& extra) {
        const auto& device = image.owner()->device;
        if (!buffer.data_ || !buffer.data_->command_pool || !manager.data_ ||
            buffer.data_->command_pool.owner()->device != device || manager.data_->device != device ||
            buffer.data_->current_buffer_idx >= buffer.data_->command_buffers.size())
            throw std::invalid_argument("Image transfer requires commands on the image device");

        // 最初のレイアウト遷移より前に、使用登録と所有者の確保を済ませる。
        CompletionRetention retention(buffer, 1);
        retention.add(image.owner());
        record_buffer_use(buffer, {&storage, 1}, extra);
        retention.commit();
    }

    void impl::DescriptorElement::record(const CommandBuffer& buffer, const Completion& completion) const {
        if (local)
            local->mark_used(completion);
        use.record(buffer);
    }

    ResourceUseGroup::ResourceUseGroup(const impl::ResourceBindingLayoutImpl& layout) {
        _bindings.reserve(layout.layout_bindings.size());
        for (const auto& binding : layout.layout_bindings)
            _bindings.push_back({binding.binding, binding.descriptorCount, static_cast<graphic_resource::Type>(binding.descriptorType), {}});
    }
    void ResourceUseGroup::require_idle() const {
        _state.require_idle();
    }
    void ResourceUseGroup::record(const CommandBuffer& buffer) const {
        const auto completion = buffer.completion();
        if (!completion || completion.status() != Completion::Status::PENDING)
            throw std::logic_error("Tracked descriptor sets require a recording phase");
        const auto set = _set.lock();
        if (!set || !set->descriptor_set)
            throw std::logic_error("Descriptor resource has been destroyed");
        if (!buffer.data_ || !buffer.data_->command_pool || buffer.data_->command_pool.owner()->device != set->pool->device)
            throw std::invalid_argument("Descriptor set belongs to another device");
        impl::retain_until_completion(buffer, set);
        _state.mark_used(completion);
        if (_fixed) {
            impl::CompletionRetention retention(buffer, _fixed->blocks.size());
            for (const auto& block : _fixed->blocks) {
                retention.add(block.owner);
                block.mark(block.owner.get(), completion);
            }
            retention.commit();
            for (const auto index : _fixed->external)
                for (const auto& resource : _bindings[index].elements)
                    resource.record(buffer, completion);
            return;
        }
        for (const auto& binding : _bindings)
            for (const auto& resource : binding.elements)
                resource.record(buffer, completion);
    }
} // namespace VSL_NAMESPACE
