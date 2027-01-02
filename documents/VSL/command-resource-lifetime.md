# コマンドの作成から GPU 完了までのリソース寿命

ComputePhase/DefaultPhase の記録中は、VSL 標準コマンドが使用する所有者を送信の Work へ登録します。記録後に呼び出し側のラッパーを解放しても、GPU 処理が終わるまで native オブジェクトを保持します。

対象は頂点・index buffer、GRAPHICS/ComputePipeline、BindPipeline、descriptorとその更新済みリソース、PushConstantのlayout、画像barrier、画像とbufferの転送、RenderPassBeginのframebufferです。ImageReadbackの既存の保持も継続します。

```cpp
vsl::Completion completion;
{
    auto phase = manager.start_phase<vsl::ComputePhase>();
    {
        auto bind = vsl::command::BindVertexBuffer(make_vertices());
        // 一時 Buffer が破棄された後もコマンドが同じ世代を保持する。
        phase << bind;
    }
    completion = phase.completion();
}
completion.wait();
```

Phase、記録中の context、command ring の送信済み slot が Work を所有します。Completion は結果だけを保持します。コマンドやラッパーが別に保持している資源は、その所有者を解放するまで生存します。

| 登録の入口 | Work が保持を外す時点 |
| --- | --- |
| 標準コマンドの Buffer、Image、Pipeline、PipelineLayout、descriptor set、Framebuffer、Typed の push と bundle、AHO の BufferUpload | GPU の使用終了を観測したとき、または未送信の記録を取り消したとき |
| 明示的な `Completion::retain()`、`CommandBuffer::retain()`、既定の単独 `TypedFrameResources` | Work の破棄時。送信後は slot 再利用まで残る場合があります |
| `DefaultPhase` が取得した Swapchain | graphics の使用終了または記録の取消時。Phase が別途、取得した世代を present まで保持します。[表示側の回収条件](phase-lifecycle.md#swapchain-の世代と回収) も参照してください |

標準コマンドが同じ control block を繰り返し使う場合、alias の指す実体が違っても一度だけ保持します。明示的な `retain()` も併用すると、登録順にかかわらず長い方の Work 寿命を優先します。完了後も CPU で読みたい結果には、呼び出し側で所有する Buffer または読み取り用の holder を残してください。

`status()` / `wait()`、外部 Fence の wait/reset、`CommandManager::wait_idle()`、slot 再利用、command ring の破棄で GPU の使用終了を確認します。device lost は使用終了として扱い、結果は CANCELLED にします。投入の成否や fence の観測が不明な場合は確認できるまで保持を続け、その slot の command buffer と fence を再利用しません。

`CommandManager::wait_idle()`は、呼び出したmanagerのcommand ringにある送信済みWorkを待機前に控え、全Workの結果を保存してから使用完了の保持を解放します。device lostでは例外を送出しつつ同様に回収し、結果はCANCELLEDにします。その他の待機エラーや、投入の成否を確認できないWorkは保持を続けます。対象は呼び出したmanagerのringと、Deviceへ預けたWorkです。他のmanagerのringや`make_exclusive_buffer()`で作ったringは対象外です。記録中のWorkと、旧互換の`Completion::retain()`・`CommandBuffer::retain()`の保持は、この呼び出しでは解放しません。

## 同期転送の寿命

同期 API でも、送信や待機で例外が発生した時点では GPU の使用終了を確認できない場合があります。次の操作は呼び出し元の Device、queue、command pool を共有し、専用の command buffer と fence を使って一度だけ送信します。

| 操作 | 専用 Work が保持する資源 | 正常に戻る条件 |
| --- | --- | --- |
| [Buffer の同期コピー](buffer-transfers.md) | コピー両端の物理世代。同一 arena の別 slot は owner を一つだけ保持 | graphics queue が idle |
| [ID picking](render-pass-composition.md) | 選択した Image と読み戻し用 Buffer | 描画完了を確認した上で、転送の fence が完了 |

専用の Phase は呼び出し元の command ring を進めず、記録中の Work と取得済みの画像番号を維持します。元の Phase を後で取り消しても、送信済みの同期転送は取り消されません。

同期コピーも通常の `CopyBuffer` と同じ方法で両端を使用登録します。専用の送信の完了を待っても、以前の送信の Work がその場で回収されるとは限りません。

呼び出しのシグネチャは従来通りです。送信や待機の失敗は通常の Phase と同様に `std::runtime_error` として通知される場合があります。Vulkan-Hpp 固有の例外だけを捕捉している場合は、この例外も処理してください。同期コピーごとに専用の Work と fence を作成します。

記録中の例外では専用の記録を取り消します。送信結果が不明な場合は未送信と決めつけず、専用 ring の破棄時にも使用終了を確認できなければ、Device が Work と native 資源を保持します。後から同じ Device の `CommandManager::wait_idle()` で回収を再試行できます。手動で確保した `make_exclusive_buffer()` に直接 Vulkan の送信を行う場合は、呼び出し側で保持と完了確認を行ってください。

## 使用登録と完了観測

`ResourceUseState::mark_used()` は記録中の送信を使用一覧に加えます。同じ送信の登録は一度だけです。既に完了・取消が確定した結果と、期限切れの弱参照を取り除きます。まだ結果が確定していない送信は、GPU が処理を終えていても一覧に残します。

以前は使用登録中に前の送信の fence を照会していました。そこで保持が外れると、ユーザーの解放処理が記録中のコマンドを差し替え、検査した Buffer と実際のコピー先がずれることがありました。現在は使用登録で以前の送信を照会しません。通常の転送、頂点・インデックスの bind、Typed の固定配置に共通の規則です。

前の送信を特定の時点で回収したい場合は、その `Completion` の `status()` または `wait()` で結果を確認してください。`ResourceUseState::busy()` や `wait()` も実際に使用中かどうかを調べるため、以前の送信を観測します。コマンドの記録を続けるだけで解放処理が呼ばれることには依存できません。

## 完了観測と再利用

保持の解放は、結果・Phase・command ringの状態を公開した後に行います。deleterが観測元のCompletionやFenceHolderを代入・破棄しても、観測を始めた結果とfenceに対して操作を終えます。キャンセルや送信前の失敗でnativeのresetに失敗しても、記録した内容は送信せず、次の記録の前に必ずresetします。

`FenceHolder::reset()`/`reset(index)`/`destroy()`と`CommandBuffer::reset()`/`reset(index)`は、追跡中の送信を先に観測します。終了した送信は結果を保存してから変更し、終了を確認できない送信やPhaseが記録中のslotがあれば、何も変更せずに`std::logic_error`を送出します。全slotを対象にする場合も、全slotを確かめてから変更します。観測自体のエラーは`std::runtime_error`です。

command ringの破棄時に使用の終了を確認できない送信は、native command buffer・pool・fence・Device・保持をWorkごとDeviceへ預けます。この時点では確保を行いません。結果はSUBMITTEDのまま残り、そのCompletionや外部Fenceで完了を観測した時点、または`CommandManager::wait_idle()`でdevice全体の完了を確認した時点で確定し、command bufferとpoolを含めて回収します。fenceの観測エラーは投入されなかった証明にしません。

独自コマンドは`buffer.retain(owner)`をnative記録より先に呼んでください。Phaseを通さない手動記録ではretainは保持を追加しません。従来どおり呼び出し側でGPU完了まで所有してください。shared_ptrで渡したコマンド自体の保存は行いません。CommandManagerなどをコマンドが所有する場合の循環を避け、使用するリソースを明示的に保持します。

## Descriptor set の更新と記録

`BindGraphicResource` は作成時に set を保持し、Phase への記録時にその時点の binding を使用します。`TypedDescriptorSet::write` と `GraphicResource::update` は同じ set の初期化状況、所有者、使用状態を更新します。次の例では記録時に `replacement` の物理世代を登録します。

```cpp
auto raw = set.backend();
auto bind = vsl::command::BindGraphicResource(raw, vsl::graphic_resource::BindingDestination::COMPUTE);
raw.update(&replacement.backend(), 0);
phase << pipeline << bind;
```

記録から完了の観測または取消まで、この set への両経路からの更新と所属 pool の明示破棄は `std::logic_error` になります。使用中の Buffer への CPU コピーも拒否します。完了または取消で送信による set の保持を外します。set 自体は更新または破棄まで binding の資源を所有します。Phase 外の記録では、所有と同期を呼び出し側で管理してください。

従来の `BindGraphicResource(set, dst, pipeline, first, use)` は末尾の `use` を省略してください。独立した `ResourceUseGroup` の構築と `replace` は廃止しました。独自の記録処理では `set.resource_use()->record(buffer)` を native 記録前に呼べます。`resource_use()` は set を保持する共有ポインタを値で返します。公開型が変わるため再ビルドが必要です。

### Pool の割り当てと回収

`Pool::bind` は単一、同一 layout の反復、複数 layout のどの場合も、各 set の CPU 側の実体と登録領域を先に用意します。Vulkan の割り当てが成功したら全件を登録します。空の一括要求は成功し、残りの set 枠を超える要求は `false` と空の結果を返します。上限は `MAX_POOL_SIZE` で、descriptor の種類ごとの容量も別に必要です。

`ManagerInterface::make` と組み込み manager の `allocate` は、初期書き込みを含めて失敗時にその呼び出しが作った set と pool を回収します。`OverAllocateManager` で既存の pool を再利用した場合は、今回割り当てた set だけを解放します。manager と pool の並行変更は呼び出し側で排他してください。

通常は set が親 pool と layout を保持し、最後の set 所有者が離れると個別に解放します。pool から set への参照は弱参照です。`manager.destroy(pool)` では全 set の使用終了を確認してから pool をまとめて破棄し、残っている set の別名を無効化します。使用中の set が一つでもあれば、manager と再利用用の一覧を変更する前に拒否します。

公開 API の呼び方は同じです。manager に巻き戻し用の仮想関数が加わったため、派生クラスを含めて再ビルドしてください。独自に pool のキャッシュを追加する派生クラスでは、`rollback_pools(count)` で追加分のキャッシュを外し、基底の巻き戻しも行ってください。

### Descriptor の arena 配置

VSL 内部では `DescriptorPlacement::EmplacePool` と `EmplaceSet` で既存の `ArenaBuilder` へ配置できます。set には同じ builder の構築済み pool と layout の slot key を渡します。キーは型・位置を表し、別の arena を所有しません。巻き戻した後は親を再構築するまで set を作れません。破棄は構築の逆順です。

```cpp
// layout_key はこの builder で構築済みの layout。sizes は descriptor 種類別の容量。
auto pool_key = DescriptorPlacement::EmplacePool(builder, pool_index, sizes).value();
auto set_key = DescriptorPlacement::EmplaceSet(builder, set_index, pool_key, layout_key).value();
auto arena = std::move(builder).publish().value();
GraphicResource set{arena.share(set_key)};
set.update(&buffer);
```

`arena.share` と配置済み set の `get_pool()` は arena の control block を共有します。arena 内の set は親を借用します。同じ所有単位の Buffer の使用状態も直接借用し、Image と Sampler の追加の強参照は残しません。別の所有単位の資源は set が保持します。Phase の記録時に set を保持すると同居する資源も使用終了まで生存します。

動的な更新では、同じ Device の descriptor が保持する親と binding の依存を control block 単位で追跡します。更新先から自分に戻れる場合は native 更新前に `std::invalid_argument` を送出します。複数の set や binding が同じ所有者を参照していても、一つの更新で他の依存を外しません。記録時にはこの探索を行いません。利用者が渡す追加 owner の内部や、別 Device にまたがる所有関係は追跡できないため、呼び出し側で循環を避けてください。

通常の manager は引き続き個別に確保します。[Typed bundle](../typed-resource-allocation.md#descriptor-の配置) で manager を省略すると、共有分と各フレーム枠ごとに pool、layout、set を arena に配置します。どちらの入口でも、記録した Frame の追加保持は完了観測または取消で解けます。Impl のレイアウトが変わるため再ビルドが必要です。

## 画像転送と Buffer の物理世代

`CopyBufferToImage`、`CopyBufferToArrayImage`、`ImageUpload` は構築時の転送元を、`CopyImageToBuffer` と `ImageReadback` は構築時の転送先を保持します。元の変数を再代入してもコマンドの対象は変わりません。コマンド作成時点では CPU 更新が可能です。Phase に記録すると、対象の世代への `Buffer::copy()` と `BufferAccessor::copy()` は使用完了または取消まで拒否されます。

複合コマンドは画像の形式・範囲、Buffer の容量・用途、Device、記録先を検査してから、最初の画像レイアウト遷移の前に使用を登録します。`description()` は使用状態を変更しません。Phase を使わずに直接記録する場合は、呼び出し側が完了まで所有と同期を管理します。取得した mapping の直接操作や GPU 間の同期も引き続き呼び出し側が管理します。

転送用 Buffer と Image は、最初の barrier またはコピーを記録する前に保持します。Image と Buffer が同じ arena にある場合も、記録による保持は一つです。使用終了時にその保持を外します。各 Buffer の使用状態は物理世代ごとに独立し、使用終了後は arena の回収を待たずに書き込めます。

旧 `command.buffer->backend()` は、アップロードなら `command.source()`、読み戻しなら `command.destination()` に変更してください。`ImageUpload` と `ImageReadback` では内側の `copy` から取得します。所有参照をコマンドより長く使うときは値でコピーしてください。公開型と関数のシグネチャの変更に伴い再ビルドが必要です。

## 頂点と index の bind

`BindVertexBuffer` と `BindIndexBuffer` は構築時に、`BindVertexBuffer::add` は追加時に物理世代を取得します。その後に元の変数を破棄したり別の Buffer を代入したりしても、コマンドが参照する世代は変わりません。コマンドを保存している間は送信の完了後も再記録用の参照が残ります。

記録時に `BindVertexBufferAt`・`BindIndexBufferAt` と同じ処理で物理世代へ使用を登録します。TypedBatch が同一の bind を省略しても、外部 owner と追加の使用状態をその都度登録します。使用中の世代への `Buffer::copy()` は拒否されます。取得済み mapping の直接操作や GPU 間の同期は引き続き呼び出し側が管理します。

直接フィールドを使うコードは、`vertices.buffers[i]->backend()` を `vertices.buffers[i]` に、`index.buffer->backend()` を `index.source()` に、`index.offset` を `index.offset()` に変更してください。index のオフセット変更時はコマンドを作り直します。通常のコンストラクタの呼び方は変わりません。公開型の構造が変わるため再ビルドが必要です。

BindVertexBufferの空一覧とBindGraphicResourceの空vectorは、nativeコマンドを記録せず、既存のbindingを保持します。個数0のnative bindはVulkanで許可されないため、空の場合は呼び出しを省略します。

追加する処理はCPU上のshared_ptr保持です。GPUコマンド、送信回数、完了待ち、nativeリソースの生成回数は増やしません。CPU処理時間のベンチマークは実施していません。
