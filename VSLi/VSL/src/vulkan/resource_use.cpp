#include <VSL/vulkan/resource_use.hpp>
#include <VSL/storage/buffer_impl.hpp>
#include <VSL/vulkan/_pimpls.hpp>
#include "submission.hpp"
#include <algorithm>
#include <chrono>
#include <stdexcept>

namespace VSL_NAMESPACE {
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
        std::erase_if(_uses, [](const auto& use) {
            const auto status = Completion{use.lock()}.status();
            return status == Completion::Status::COMPLETE || status == Completion::Status::CANCELLED;
        });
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
        for (const auto* state : states) {
            if (!state)
                continue;
            state->discard_finished();
            if (std::ranges::any_of(state->_uses, [](const auto& use) { return Completion{use.lock()}.status() == Completion::Status::PENDING; }))
                return false;
        }
        for (const auto* state : states) {
            if (!state)
                continue;
            for (const auto& use : state->_uses) {
                const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count();
                const auto remaining = timeout == UINT64_MAX ? UINT64_MAX : (std::uint64_t(elapsed) < timeout ? timeout - std::uint64_t(elapsed) : 0);
                const auto completion = Completion{use.lock()};
                if (completion && !completion.wait(remaining))
                    return false;
            }
            state->discard_finished();
        }
        return true;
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
        if (!completion || completion.status() != Completion::Status::PENDING)
            throw std::logic_error("Resource use requires a recording phase");
        discard_finished();
        if (!std::ranges::any_of(_uses, [&](const auto& use) { return use.lock() == completion.data_; }))
            _uses.push_back(completion.data_);
    }
    void ResourceUse::record(const CommandBuffer& buffer) const {
        impl::record_buffer_use(buffer, {}, *this);
    }
    void impl::record_buffer_use(const CommandBuffer& buffer, std::span<const BufferRef> sources, const ResourceUse& extra) {
        const auto additional = extra.observer.lock();
        const bool tracked = extra.state || extra.owner || additional;
        if (!tracked && sources.empty())
            return;
        for (const auto& source : sources)
            if (!source || !source.owner() || !buffer.data_ || !buffer.data_->command_pool ||
                source.owner()->device != buffer.data_->command_pool.owner()->device)
                throw std::invalid_argument("Buffer binding requires a buffer on the command device");
        const auto completion = buffer.completion();
        if (!completion && !tracked)
            return;
        if (!completion || completion.status() != Completion::Status::PENDING)
            throw std::logic_error("Tracked resources require a recording phase");
        CompletionRetention retention(buffer, sources.size() + (extra.owner ? 1 : 0));
        for (const auto& source : sources) {
            retention.add(source.owner());
            // Typed の state や observer が同じ物理世代を指すときは下で一度だけ通知する。
            auto& physical = source->use;
            if (&physical != extra.state.get() && &physical != additional.get())
                physical.mark_used(completion);
        }
        retention.add(extra.owner);
        if (extra.state)
            extra.state->mark_used(completion);
        if (additional && additional != extra.state)
            additional->mark_used(completion);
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
        if (const auto& work = buffer.data_->recording_submission)
            work->resources.reserve(work->resources.size() + 1);
        record_buffer_use(buffer, {&storage, 1}, extra);
        retain_image(buffer, image);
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
        impl::CompletionRetention owner(buffer, 1);
        owner.add(set);
        owner.commit();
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
