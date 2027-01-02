#pragma once
#include <VSL/vulkan/_pimpls.hpp>
#include <VSL/vulkan/phase.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <stdexcept>
#include <vector>

// 送信の結果とWorkの保持を扱う内部処理。
// 同期の観測で結果を確定し、phase・ring・結果の状態を公開してから、寿命の処理で使用完了の保持を解放する。
namespace VSL_NAMESPACE::impl {
    // 記録対象の物理世代と追加の使用情報を一度に登録する。手動記録の保持は呼び出し側が担当する。
    struct BufferUse {
        std::span<const BufferRef> sources;
        const ResourceUse& extra;
    };
    void record_buffer_uses(const CommandBuffer& buffer, std::initializer_list<BufferUse> uses);
    void record_buffer_use(const CommandBuffer& buffer, std::span<const BufferRef> sources, const ResourceUse& extra = {});

    // 使用状態の登録を伴わない単一の所有者も、同じ control block の照合を通す。
    template<class T>
    void retain_until_completion(const CommandBuffer& buffer, const std::shared_ptr<T>& owner);
    void prepare_image_transfer(const CommandBuffer& buffer, const CommandManager& manager, const ImageRef& image,
                                const BufferRef& storage, const ResourceUse& extra = {});

    // 記録中のWorkへ、使用の終了で回収する保持を登録する。
    // 複数件の領域は先に予約する。native 記録前に保持を済ませ、commit しない登録は破棄時に取り消す。
    // Phaseを通さない手動記録では保持を追加しない。
    class CompletionRetention {
        std::shared_ptr<SubmissionWork> _work;
        std::size_t _restore = 0;
        std::size_t _reserved = 0;
        bool _committed = false;

    public:
        CompletionRetention(const CommandBuffer& buffer, std::size_t owners);
        ~CompletionRetention();
        CompletionRetention(const CompletionRetention&) = delete;
        CompletionRetention& operator=(const CompletionRetention&) = delete;
        // Workが同じcontrol blockを保持済みなら追加しない。
        template<class T>
        void add(const std::shared_ptr<T>& owner);
        void commit() noexcept { _committed = true; }
    };

    // 複数の送信を観測してから、それらが使うnative objectを変更する操作の所有snapshot。
    // 観測の前に所有を確保し、確定した使用完了の保持は、呼び出し側の変更を終えた破棄時に解放する。
    class SubmissionSnapshot {
        std::vector<std::shared_ptr<SubmissionWork>> _works;

    public:
        SubmissionSnapshot() = default;
        ~SubmissionSnapshot();
        SubmissionSnapshot(const SubmissionSnapshot&) = delete;
        SubmissionSnapshot& operator=(const SubmissionSnapshot&) = delete;
        void add(std::shared_ptr<SubmissionWork> work);
        // fenceのslotで追跡している送信を加える。
        void track(const FenceImpl& fence, std::size_t index);
        // blockせずに観測して結果を保存する。観測のエラーは例外にする。
        void observe();
        // device全体の完了を待った結果で、各送信の使用の終了を確定して結果を保存する。保持は破棄時に解放する。
        void settle_device_idle(vk::Result idle) noexcept;
        // 使用の終了を確認できない送信があれば、変更の前にlogic_errorで拒否する。
        void require_unused(const char* message) const;
    };

    // 呼び出し元のringとは別の1 slotで記録し、明示的に送信して完了を待つ同期転送。
    // 親のdevice・queue・command_poolを共有し、専用のcommand bufferを持つ別のmanagerで記録する。
    // 呼び出し元のring・記録・slot・取得済み画像・Workを変更しないため、記録中の親Phaseと併用できる。
    // 送信せずに破棄した場合と記録中の例外では、送信せずに取り消す。送信・待機の失敗は例外にし、再送しない。
    // 使用の終了を確認できないWorkは専用ringのslotに残り、ringの破棄でcommand bufferとpoolごとDeviceへ預ける。
    class ExclusiveSubmission {
        ComputePhase _phase;

    public:
        explicit ExclusiveSubmission(CommandManager parent);
        ~ExclusiveSubmission();
        ExclusiveSubmission(const ExclusiveSubmission&) = delete;
        ExclusiveSubmission& operator=(const ExclusiveSubmission&) = delete;
        // 記録先の専用manager。Commandの記録と使用状態の登録に使う。
        CommandManager manager() const { return _phase.manager; }
        // 記録中のnative command buffer。
        vk::CommandBuffer command() const;
        // 送信し、この送信のfenceで完了を待つ。
        void submit_and_wait();
        // 送信し、graphics queueの完了を待った結果でこの送信だけを確定する。fenceは重ねて照会しない。
        // device lostは取消を確定して例外、その他の待機エラーはWorkを未確定のまま例外にする。
        void submit_and_wait_queue_idle();

    private:
        Completion submit();
    };

    std::shared_ptr<SubmissionWork> make_submission_work(std::shared_ptr<LogicalDeviceImpl> device);

    // GPUがWorkの実体を使い得るか。投入済み、または投入の成否が不明な間はtrue。
    bool in_use(const SubmissionWork& work) noexcept;

    // queueへの投入結果を使用状態へ分類する。
    SubmissionUse submitted_use(vk::Result result) noexcept;
    // 投入結果を保存する。投入されなかった場合は結果を取消にする。記録の無効化は呼び出し側が先に行う。
    void save_submit_result(SubmissionWork& work, SubmissionUse use) noexcept;
    // 記録を取り消し、結果を取消にする。記録の無効化は呼び出し側が先に行う。
    void cancel_submission(SubmissionWork& work) noexcept;
    // 使用を終えたWorkから使用完了の保持を外して破棄する。記録中・使用中のWorkでは何もしない。
    // deleterが観測や変更を行い得るため、phase・ring・結果の状態を公開した後で呼ぶ。
    void release_completion_resources(SubmissionWork& work) noexcept;

    // fenceを照会し、完了またはdevice lostを確定する。timeoutが0、または投入の成否が不明ならblockしない。
    // 観測のエラーはそのまま返し、結果と保持を変えない。Deviceへ預けたWorkは、確定した時点で登録を外す。
    // 保持は解放しないため、呼び出し側がWorkを所有したまま呼ぶ。
    vk::Result observe_submission(SubmissionWork& work, std::uint64_t timeout) noexcept;
    // 観測のエラーを例外にする。
    void require_observed(vk::Result result);
    // 結果を観測して保存し、確定した保持を解放してから同じ結果の状態を返す。
    // 呼び出し側のreceiverを再読しないよう、観測する結果の所有を受け取る。
    Completion::Status observe_result(std::shared_ptr<SubmissionImpl> result, std::uint64_t timeout);
    // command bufferとfenceの再利用・破棄の前に、GPUの使用が終わるまで待つ。保持は解放しない。
    // fenceで確認できない場合はdevice全体の完了で確かめ、確認できなければfalseを返す。
    bool wait_until_unused(SubmissionWork& work) noexcept;

    // 所有者を失う時点で使用の終了を確認できないWorkを、Deviceのunresolvedへ預ける。確保を行わない。
    // native command bufferとpoolは、呼び出し側が先にWorkへ移す。
    void retain_unresolved(std::shared_ptr<SubmissionWork> work) noexcept;
    // device全体の完了を待った結果で、預けたWorkの使用の終了を確定し、確定したものを回収する。
    void collect_unresolved(LogicalDeviceImpl& device, vk::Result idle) noexcept;
    // 預けているWorkの数。
    std::size_t unresolved_count(LogicalDeviceImpl& device) noexcept;

    template<class T>
    void CompletionRetention::add(const std::shared_ptr<T>& owner) {
        if (!_work || !owner.use_count())
            return;
        const auto same = [&](const std::shared_ptr<void>& held) { return !held.owner_before(owner) && !owner.owner_before(held); };
        if (std::ranges::any_of(_work->completion_resources, same) || std::ranges::any_of(_work->resources, same))
            return;
        if (!_reserved)
            throw std::logic_error("Resource retention exceeds its reservation");
        // 異なる型の alias も control block を比較し、初回だけ強参照を取得する。
        _work->completion_resources.emplace_back(owner);
        --_reserved;
    }

    template<class T>
    void retain_until_completion(const CommandBuffer& buffer, const std::shared_ptr<T>& owner) {
        CompletionRetention retention(buffer, 1);
        retention.add(owner);
        retention.commit();
    }
} // namespace VSL_NAMESPACE::impl
