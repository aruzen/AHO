# AHO BufferとTypedの接続

## 物理世代と論理 Buffer の更新制約

同じ `BufferImpl` を別の入口から使っても、使用中の領域へ CPU から書き込めないようにする。AHO のコピーと `BufferBinding` は現在世代に追従する。Typed view は作成時の世代と範囲を保持する。内容のコピーは作らない。

| 記録した操作 | 記録先の物理世代 | AHO の論理 Buffer |
| --- | --- | --- |
| VSL の `CopyBuffer` | 生成時の転送元と転送先 | その世代が現在なら AHO の更新を拒否 |
| VSL の画像転送 | 生成時の転送元または転送先 Buffer | その世代が現在なら AHO の更新を拒否 |
| AHO の `TextureUpdate` | 記録時に解決した転送元 | 論理 Buffer にも使用を通知し、外部の Storage と mapping を完了または取消まで保持 |
| AHO の `uniform_view` などを使う Typed コマンド | view 取得時の世代 | 作成元が生存中なら世代交代後も更新を拒否 |
| AHO の upload | 記録時の世代 | 記録時の論理 Buffer も使用登録 |

たとえば `auto view = uniform_view<float>(buffer);` の後に `buffer.reserve(256);` で再確保してから view を記録すると、シェーダーは旧世代を読む。新世代の物理状態は idle のままで、作成元の `buffer.write(...)` は記録の取消または使用完了まで拒否される。新世代の内容を使用するには view を取り直して descriptor を書き換える。

- `BufferBinding::resource_use()` は物理世代の状態とその世代の Storage・Customization・mapping を保持する。論理状態は `ResourceUse::observer` で弱く参照し、旧 view だけが残っても新世代を延命しない。実体の配置にかかわらず同じ契約を使う。
- `TypedVertexBufferView` と `TypedResourceBufferView` の `FromBuffer` は物理状態を自動で登録する。従来の外部 `ResourceUse{state, owner}` を渡した場合はその強参照を維持し、view が保持する物理世代にも使用を通知する。物理世代以外に指定できる追加状態は一つ。公開構造体 `ResourceUse` のサイズが変わるので利用側も再ビルドする。
- `busy()`、CPU 更新と別 phase の検査は現在の物理状態と論理状態の両方を見る。`wait(timeout)` はいずれかに未送信の記録があれば直ちに false を返し、送信済みの待機には合計で一つの時間枠を使う。
- 容量を増やすときは Device、容量、候補の使用状態を検査し、map と初期データの書き込みに成功してから公開する。候補の作成に失敗しても既存の所有者・容量・論理長は変えない。外部の再確保処理は旧領域を破壊せずに候補を返すこと。

## native() の借用とコピー

AHO の Buffer と BufferBinding は左辺値からだけ `native()` を呼べる。返る const 参照は次の再確保や所有者の破棄まで有効。AHO が保持する Storage だけを代入で入れ替えると、使用検査の対象と書き込み先の mapping が別の世代を指すため、代入をコンパイル時に拒否する。標準の mapping の `parent` も const を指す非所有ポインタとした。

```cpp
auto binding = buffer.binding();
auto snapshot = buffer.native();             // 標準 VSL Buffer の値コピーで旧世代を保持
buffer.reserve(buffer.capacity() + 64);
const auto& current = binding.native();       // 再確保後の世代を借用
```

通常の更新は `buffer.write(...)` や `buffer.assign(...)` を使う。別の VSL Buffer を取り込む場合は `make_custom_buffer(storage)` で新しい論理 Buffer を作る。頂点・インデックスの記録には [glTF ビューア](../examples/gltf_viewer.cpp) のように `BindVertexBufferAt`・`BindIndexBufferAt` に `native()` と `binding().resource_use()` を渡せる。転送コマンドと descriptor 更新のシグネチャも変わったため利用側を再ビルドする。

VSL の `Buffer::copy` と `BufferAccessor::copy` は対象の物理世代が使用中なら map・invalidate の前に `std::logic_error` を送出する。値とポインタの両方、HOST_COHERENT を含む。すべての記録の取消または使用完了後にコピーを再開できる。VSL 側の値コピーが参照するのはその世代の状態だけで、AHO の論理状態に基づく更新制約は AHO の API で検査する。

判定は単一スレッドでの API 呼び出し時に行う。`uncheck_copy`、取得済みの `read()` の span、mapping や native handle を介した直接アクセスは呼び出し側で同期する。GPU 間の可視性やバリアも引き続き呼び出し側が管理する。

## 初期実装の経緯

master統合時の調整・検証は[Typed master統合](typed-master-integration.md)を参照。以下は#288〜#290を作成した時点の設計・サンプル適用と検証履歴。

## 発見した不足

#287のAHO BufferはStorage／Customizationをtemplateで表すが、内部のResource所有者はshared_ptr<void>とstatic_castで取り出していた。また、使用状態の登録はupload／Texture更新に限定され、Typed draw／dispatchはAHOのbusyへ反映されない。BufferBindingはbyte単位で、既存Typed Buffer/Viewへ接続する経路もない。

このstackでは型付きState、共通の資源使用登録とVSL view factory、AHOのTyped adapterを順に追加する。基点は#287と公開時に取得したmasterの両方を含むtyped-buffer-stack-base。

## 型付きState

- TypedBufferState<Storage, Customization>が正確なBufferResource型のshared_ptrを所有し、GPUBufferBaseはその型から直接資源を取得する。
- BufferBindingの共通Stateは転送に必要なメタデータとweakな所有者参照を持つ。型を消して保持するのは転送用の参照と、GPU完了までのpin用スナップショット。
- stagingもGPU_FRIENDLY Bufferとして保持し、共通Stateから型付きStateへ戻すconstructorを削除する。
- CompletionにはStorage／Customization／mappingの所有者だけを渡す。共通Stateは送信をweak参照し、TypedFrameResourcesがFrame全体を保持しても循環参照を作らない。

## 共通の使用状態

- VSLのResourceUseStateへ記録中／送信済みの使用を登録する。複数Phaseでの使用を追跡し、すべての完了／cancel後にCPU更新を許可する。未送信Phaseが残るwait()は待たずにfalseを返す。
- AHO BufferUpload／TextureUpdateは別Phaseの使用との競合を拒否する。Typed draw／indexed draw／dispatchはvertex、index、descriptorが参照する資源を登録する。GPU間のbarrierやqueue同期を自動生成する機能ではない。
- Typed BufferのcopyとTypedDescriptorSetのwriteも使用中の更新を拒否する。descriptorの参照一覧はbind_resources()生成時ではなく記録時に読む。記録前のwriteは反映し、記録後のwriteは拒否する。
- TypedBatchが同一native handleのbindを省略しても、各コマンドの使用状態と所有者を登録する。
- VSLのTypedVertexBufferView／TypedResourceBufferViewにFromBufferを追加する。usage、型のalignment、実容量、非空範囲を確認し、native所有者と任意のResourceUseを保持する。
- CPU側の記録・更新は同一スレッドで行う。native()/backend()からの更新や取得済みmappingへの書き込みは追跡対象外。GPU間の書き込み競合はアプリ側で同期する。

descriptorを保持するgroupと資源使用stateは、送信を所有しない。送信がFrameやdescriptorの資源を保持しても、送信へ戻る強参照を作らない。

Textureの初期化済みlayout判定もCompletionObservationへ移す。送信を保持せず、生存中は現在の状態、破棄後は確定した完了／cancelを参照する。単純にweak_ptrだけにすると、送信の破棄後に完了とcancelを区別できず、次の部分更新で既存画像を消してしまう。結果の保存領域はobserverを作った送信だけに遅延生成する。

## AHO adapter

- uniform_view<PayloadTag>／storage_view<PayloadTag>／vertex_view<Vertex>は既存のVSL Typed viewを返す。標準BufferとCustomに共通のgpu_buffer conceptを使い、CustomのStorage／Customizationを型消去して取り出す処理は追加しない。
- Storage::TYPEが分かる場合はusageをrequiresで検査する。binding()だけを提供する独自wrapperではnative view factoryによる実行時検査を行う。
- 範囲はcapacityではなくAHOの論理sizeから求める。first/countはレコード単位で、空・範囲外・桁あふれを拒否する。count省略時は端数byteも拒否する。native handleやサイズの変更後はview／descriptorを作り直す。
- typed_texture(texture, sampler)はTextureの使用状態をTyped descriptorへ引き継ぐ。descriptor配列、draw中のupdate拒否、完了後の再更新も同じ経路で扱う。
- index viewは任意byte列から生成しない。既存TypedIndexBufferのCPU snapshotによるindex範囲検証を維持する。
- ウィンドウ付きTyped sampleをAHO Bufferによる頂点／各FrameのUBOへ切り替える。型宣言・push constant・index・batch・slot再利用は既存Typed APIを使う。

placement new／allocatorやschemaからの一括メモリ計算はこのstackの対象外。まず型を保った接続と寿命／更新の共通規則を用意する。

## 実装・検証メモ

環境の空き容量確保のため、以前の自分の2つの検証ビルドから再生成できる.o中間ファイルだけを削除した。今回のビルドはLLVM 20 / C++26、-O1 -g0 -DDEBUG、並列数1で行う。

型付きStateの変更後、既存のBuffer／Custom／Texture GPUテスト19件成功。変更C++ 3ファイル／4TUのformat・命名・配置検査は違反0件。

stack全体の最終検証は以下の通り。MoltenVK 1.4.2とvalidation layerを有効化した。

- VSL Typed／ResourceUse／TrackedDraw／Phase関連185件成功。うちcompile contractは80件。複数Phase、descriptorの遅延参照、batchの省略bind、Frameの循環参照防止、送信破棄後の完了／cancel観測を含む。
- AHO Buffer／upload／TextureUpdate／Typed adapterのGPUテスト26件成功。うちadapterは6件。実際のcompute出力、device-local頂点のindexed draw、Texture配列の画素、Custom所有者の寿命を検証した。
- AHO adapterの正負compile contractと単独header includeの10件成功。
- 共通使用状態の変更C++ 28ファイル／18TU、adapterとSampleの6ファイル／3TUでformat・命名・配置の違反0件。
- Typed Sampleの--frames 120成功。--verifyも成功し、3 slotsを4周する12送信、左右2描画、UBOの時間変化238831画素、resize 1720x1080→2000x1360、pipeline生成1回を確認した。今回の実行でVulkan validation errorはない。
