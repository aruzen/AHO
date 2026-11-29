# コマンド記録後のリソース寿命

ComputePhase/DefaultPhaseの記録中は、VSL標準コマンドが使用する所有者をCompletionへ登録します。記録後に呼び出し側のラッパーを解放しても、GPU処理が終わるまでnativeオブジェクトを保持します。

対象は頂点・index buffer、GRAPHICS/ComputePipeline、BindPipeline、descriptorとその更新済みリソース、PushConstantのlayout、画像barrier、画像とbufferの転送、RenderPassBeginのframebufferです。ImageReadbackの既存の保持も継続します。

```cpp
vsl::Completion completion;
{
    auto phase = manager.start_phase<vsl::ComputePhase>();
    {
        auto vertices = make_vertices();
        phase << vsl::command::BindVertexBuffer(vertices);
        // 記録したbufferの所有権はPhase側にも残る。
    }
    completion = phase.completion();
}
completion.wait();
```

所有者は送信のWorkが保持します。WorkはPhase・記録中のcontext・command ringの送信済みslotが所有し、それらがなくなった時点で回収されます。Completionは結果だけを保持し、Workや所有者を延命しません。`Completion::retain()`と`CommandBuffer::retain()`の保持はWorkの破棄まで残り、wait()/ready()だけでは解きません。slot再利用時は前のGPU送信を待ってから置き換えるため、継続描画でも保持が増え続けることはありません。キャンセルした記録の所有者は、Phaseの破棄で回収されます。

CopyBufferのsourceとdestinationは、使用完了で回収する内部の保持へ移しました。status()/wait()・外部Fenceのwait/reset・`CommandManager::wait_idle()`・slot再利用・command ringの破棄でGPUの使用終了を確定した時点、またはキャンセルで記録を無効化した時点で解放します。同じcontrol blockを指す別のaliasは一度だけ保持します。device lostは使用終了として扱いますが、結果はCOMPLETEにせずCANCELLEDにします。投入の成否やfenceの観測が不明な場合は、確認できるまで保持を続け、そのslotのcommand bufferとfenceを再利用しません。

`CommandManager::wait_idle()`は、呼び出したmanagerのcommand ringにある送信済みWorkを待機前に控え、全Workの結果を保存してから使用完了の保持を解放します。device lostでは例外を送出しつつ同様に回収し、結果はCANCELLEDにします。その他の待機エラーや、投入の成否を確認できないWorkは保持を続けます。対象は呼び出したmanagerのringと、Deviceへ預けたWorkです。他のmanagerのringや`make_exclusive_buffer()`で作ったringは対象外です。記録中のWorkと、旧互換の`Completion::retain()`・`CommandBuffer::retain()`の保持は、この呼び出しでは解放しません。

保持の解放は、結果・Phase・command ringの状態を公開した後に行います。deleterが観測元のCompletionやFenceHolderを代入・破棄しても、観測を始めた結果とfenceに対して操作を終えます。キャンセルや送信前の失敗でnativeのresetに失敗しても、記録した内容は送信せず、次の記録の前に必ずresetします。

`FenceHolder::reset()`/`reset(index)`/`destroy()`と`CommandBuffer::reset()`/`reset(index)`は、追跡中の送信を先に観測します。終了した送信は結果を保存してから変更し、終了を確認できない送信やPhaseが記録中のslotがあれば、何も変更せずに`std::logic_error`を送出します。全slotを対象にする場合も、全slotを確かめてから変更します。観測自体のエラーは`std::runtime_error`です。

command ringの破棄時に使用の終了を確認できない送信は、native command buffer・pool・fence・Device・保持をWorkごとDeviceへ預けます。この時点では確保を行いません。結果はSUBMITTEDのまま残り、そのCompletionや外部Fenceで完了を観測した時点、または`CommandManager::wait_idle()`でdevice全体の完了を確認した時点で確定し、command bufferとpoolを含めて回収します。fenceの観測エラーは投入されなかった証明にしません。

独自コマンドは`buffer.retain(owner)`をnative記録より先に呼んでください。Phaseを通さない手動記録ではretainは保持を追加しません。従来どおり呼び出し側でGPU完了まで所有してください。shared_ptrで渡したコマンド自体の保存は行いません。CommandManagerなどをコマンドが所有する場合の循環を避け、使用するリソースを明示的に保持します。

BindVertexBuffer/BindIndexBuffer等が借用するラッパーはinvokeまで必要です。記録後のラッパー解放に対応する変更であり、invoke前の借用先解放には対応しません。descriptorのupdateやPoolの明示destroy、bufferの書き換えに必要なGPU同期は呼び出し側の責任です。

BindVertexBufferの空一覧とBindGraphicResourceの空vectorは、nativeコマンドを記録せず、既存のbindingを保持します。個数0のnative bindはVulkanで許可されないため、空の場合は呼び出しを省略します。

追加する処理はCPU上のshared_ptr保持です。GPUコマンド、送信回数、完了待ち、nativeリソースの生成回数は増やしません。CPU処理時間のベンチマークは実施していません。
