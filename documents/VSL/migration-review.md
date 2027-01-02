# VSL の配置と寿命管理の統合レビュー

対象は #430 と #434〜#444、および完了観測時の再入対策。通常の Buffer と Typed から、同じ実体に対してどの操作を共有できるかを確認した。起動資源、画像転送、WSI を含む全コードの分離には作業が残る。

## 実装と依存方向

以下のパスは [VSLi/VSL](../../VSLi/VSL) を基準に記載する。

| 責務 | 実装と確認した契約 | 残る結合 |
| --- | --- | --- |
| storage | `src/private/VSL/storage/layout.hpp` と `aligned_region.hpp` が CPU の寸法、整列、領域の取得と返却を扱う。配置計算には Device が不要 | `buffer_impl.hpp` には native handle と物理世代の使用状態があり、非公開の実体表現は Vulkan に依存する |
| lifetime | `src/private/VSL/lifetime/resource_placement.hpp` の単独配置と arena が同じ Recipe を使う。Ledger は構築済み slot を逆順に破棄する。公開後は ResourceRef が実体と所有単位を対応づける | Work の保持、解放、観測結果の保存は `src/vulkan/submission.cpp` に集まっている。command buffer の破棄は `command.cpp` にもある |
| sync | `src/vulkan/resource_use.cpp` が物理世代の使用を登録し、`submission.cpp` が送信結果と fence・idle の観測を扱う。完了を確認できなければ専用送信も Device に保留する | 同期の責務は複数のファイルに分かれている。WSI では graphics の完了だけで present の終了を判断できない |
| operation | `src/operation/buffer_ops.cpp` は解決済み Impl と native handle で生成・map・キャッシュ同期・コピー・破棄を行う。送信結果は `submission_ops.cpp` から返す | 下記の native 処理が facade や command に残る |

### Buffer の経路

1. 単独配置は `make_resource` から `make_direct`、動的配置は `ArenaBuilder` を経由する。動的配置の型付き key は取得時に検査し、後続の操作では解決済みの実体を使う。
2. 固定配置では `include/VSL/utils/typed_static_buffers.hpp` の `ConnectBlock` が schema の接続先から使用する slot を決める。記録時はブロックごとの関数ポインタを通り、`Marker` が `at<I>()` で定数 offset から実体を取得する。記録時の資源 ID 探索はこの経路にはない。外部の binding は別に登録する。
3. 通常の同期コピーと `command::CopyBuffer` は物理世代ごとの使用登録と native 記録を共有する。Work は同じ control block を一度保持する。異なる slot の使用状態はそれぞれ更新する。同期コピーは専用の Work と fence を作る。
4. 未送信の取消または使用終了の観測時に標準コマンドの保持を外す。所有 view が残ればその世代を含む arena は生存する。AHO の論理 Buffer への更新制約は[物理状態と別に管理する](../typed-buffer-interop.md)。

### 完了観測からの再入

`mark_used` は保存済みの状態だけを見て登録する。対して `Completion::status()` と `wait()` は観測結果によって Work の保持を解放する。最後の owner の deleter が同じ状態に使用を登録すると、外側が走査している `_uses` から要素を消し、別の要素を追加できる。#444 のライブラリでは実際に再登録した記録が残らず、`busy()` が false、`wait(0)` が true を返した。

1. 観測の前に、送信済みの結果だけを一時的に所有する。最初の1件はローカル変数に保持する。2件目以降は動的確保があり得る。状態の一覧は弱参照のまま保つ。
2. `busy()` は送信済みの結果を照会する。`WaitAll()` は全対象から最初の観測前に待機対象を集め、未送信があれば待機せず false を返す。全送信に同じ時間予算を使う。どちらも観測をまたいで一覧の要素や反復子を使わない。
3. 観測後は現在の一覧から失効・完了・取消だけを取り除く。再入で追加された未確定の使用は次の観測対象として残る。別の状態を観測中に先頭の状態へ追加されても、`WaitAll()` は true を返さない。

対象は同一スレッドでの再入。呼び出し元が対象の状態を生存させる。複数スレッドからの同時更新は対象外。`test/utils/resource_use_test.cpp` では実送信を native の idle まで進めてから VSL の観測を行い、再登録とその後の取消を検証する。

送信結果は `test/vulkan/phase_test.cpp` で既存の判定処理に結果コードを与えて検証する。host／device メモリ不足による未投入と device lost は取消、成功と成否不明は使用終了を確定するまで保持する。idle 失敗時は未確定の状態を維持し、再確認で確定した後に一度だけ回収する。実機でメモリ枯渇や device lost を発生させた試験は含まない。

### 次に分離できる処理

- `src/vulkan/commands/bind_vertex_buffers.cpp`、`bind_index_buffers.cpp`、`bind_graphic_resource.cpp` の native bind と、`change_image_barrier.cpp`、画像転送 command の barrier・copy。各 command が検証、実体の解決、使用登録を担当し、記録部分は native handle を引数に切り出せる。
- `src/vulkan/command.cpp` の pool 生成、command buffer 確保と解放、`synchronize.cpp` の fence 生成・破棄。Work が未確定のときの解放可否は lifetime に残す。
- `device.cpp`、`surface.cpp`、`swapchain.cpp` の起動・表示資源。Window と Device の独立した寿命、取得済み画像の返却と present 後の回収を維持する。これらを同じ arena で一括所有する前提は置かない。

### 互換性とコスト

`LocalBufferHolder::parent` は非所有の互換入口。明示的な `retain()` は Work の破棄まで保持する。どちらも内部で新たに所有を得る標準経路としては使用しない。[転送の移行例](buffer-transfers.md)と[コマンドの資源寿命](command-resource-lifetime.md)を参照。

arena がまとめるのは CPU 上の Impl である。Buffer ごとの Vulkan デバイスメモリ、可変長コンテナ、Work、共有所有の管理領域は残る。固定配置も block ごとの間接呼び出しと使用登録があり、動的配置を含めて `CompletionRetention::add` は保持一覧を線形に探索する。保持される要素数、参照カウント操作の総数、実行時間は別の指標である。

## CPU 記録時間の比較

Apple M1、MoltenVK 1.4.2、LLVM 20、Release `-O3 -DNDEBUG`。検証レイヤーと sanitizer は無効。再設計前の `e7da943f` と今回の実装を比較した。旧版にも Typed を使用した。現行の direct は比較用に各要求を `BufferAccessor::MakeBuffer` へ個別に渡す配置、動的は標準の bundle、固定は `StaticBufferPlacement`。全方式で同じ外部の descriptor manager を渡した。

1. `typed_bundle.comp.spv` に対応する set 2 に frame ごとの uniform、共有 uniform、要素数4の storage を置き、set 5 に共有 uniform の2要素配列を置いた。1 slot の独立した manager を使った。
2. 各 Phase の記録前に bundle から対象を取得し、コマンドを作成した。2 set の `resource_use()->record` を続けて呼ぶ操作と、`bind_resources(pipe).dispatch(4)` の `invoke` を別の Phase で計測した。1 Phase あたり1,024回。GPU への送信は行わず、記録後に取り消した。
3. 5回の予熱後、31回の中央値を採った。各方式を3プロセスで実行し、中央値を表に記載した。記録は1操作あたり、取消は1 Phase 全体。保持は取消直前の Work の保持配列の要素数の合計。確保は別の試行で同じスレッドの通常の `operator new/new[]` 呼び出しを数えた。ドライバー内部を含み得る。整列版、直接の malloc、資源構築は対象外。

| 操作 | 配置 | 記録 ns/回 | 取消 ns/Phase | 保持件数 | 記録中の確保回数 |
| --- | --- | ---: | ---: | ---: | ---: |
| 2 set 登録 | 旧版 | 371.4 | 41 | 7,169 | 13 |
| 同上 | direct | 337.0 | 42 | 3 | 2 |
| 同上 | 動的 | 337.2 | 42 | 3 | 2 |
| 同上 | 固定 | 274.9 | 83 | 5 | 3 |
| dispatch | 旧版 | 575.5 | 41 | 12,289 | 2,062 |
| 同上 | direct | 543.7 | 11,541 | 4 | 2,050 |
| 同上 | 動的 | 541.2 | 11,417 | 4 | 2,050 |
| 同上 | 固定 | 483.8 | 11,666 | 6 | 2,052 |

旧版は set と要素の owner を呼び出しごとに強参照として追加する。現行では同じ control block への追加を省く。固定配置では2つのブロックも保持する。2 set 登録の保持数は初期の1件からそれぞれ7,168、2、2、4件増えた。これは保持一覧に増えた強参照の数であり、一時コピーや weak_ptr の lock を含む参照カウント操作の総数は未計測。今回の動的配置でも記録前に要素を解決しており、固定との差を ID 検索の削減だけに帰属できない。

旧版の取消では送信結果に保持が残り、現行は native command buffer の reset と完了用の保持解除まで行う。今回の計測は Work 自体の破棄を含まない。取消の所要時間、記録速度、GPU を含むフレーム全体の性能は区別する。

### 異なる owner が多数ある場合の退行

頂点 bind は全方式とも単独配置の `TypedVertexBuffer` と、事前に作った `BindVertexBufferAt` を使った。以下は旧版と現行の direct 測定プロセスでの結果。bundle の配置を変えても頂点の配置は同じである。

| 1 Phase の bind | 旧版 ns/回 | 現行 ns/回 | 旧版 → 現行の保持件数 | 旧版 → 現行の確保回数 |
| --- | ---: | ---: | ---: | ---: |
| 同じ1本を1,024回 | 90.5 | 63.9 | 2,049 → 2 | 12 → 2 |
| 異なる1,024本を各1回 | 66.7 | 533.4 | 2,049 → 1,025 | 12 → 1,024 |

異なる Buffer が64、256、1,024本と増えると、現行の1回あたりの記録時間は117.2、206.1、533.4 ns に増えた。原因の候補は `CompletionRetention::add` の線形探索と、複数の保持候補を登録する際の `reserve`。個別の寄与は未検証。次の比較では、control block 単位の重複排除と失敗時の巻き戻しを維持し、容量の増やし方と検索方法を別々に変更して測る。
