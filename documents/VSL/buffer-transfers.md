# バッファ間転送

`destination.copy_by_buffer(manager, &source)`は送信元バッファの要求サイズ全体を転送先の先頭へコピーする。転送先が小さい場合は、コマンドを記録する前に`std::out_of_range`を送出する。コピー量を小さく切り詰める処理は行わない。

`LocalBufferHolder::copy_by_buffer`はholderのoffsetから転送し、holderのsizeを上限とする。マッピング範囲外の領域は書き換えない。

送信元には`TRANSFER_SOURCE`、転送先には`TRANSFER_DESTINATION`が必要で、双方とCommandManagerは同じデバイスに属する必要がある。空の送信元、無効なバッファ、同一ストレージへの重複コピーは`std::invalid_argument`で拒否する。

## 同期コピーを読み戻す

`copy_by_buffer` は専用の command buffer を使い、graphics queue の完了を待ってから戻る。通常の Buffer と配置済みの Buffer は、下記の Phase と同じ範囲検査と転送記録を使う。実際の転送先メモリが host-visible なら、転送した範囲に対するホスト読み取り用の barrier も記録する。追加の Phase や Device 全体の待機は不要。

```cpp
const std::array<std::uint32_t, 2> values{47, 53};
vsl::StagingBuffer<> source(device, values);
vsl::StagingBuffer<vsl::MemoryType::TRANSFER_DESTINATION> destination(device, sizeof(values));
auto mapping = destination.data();
mapping.copy_by_buffer(manager, &source);
auto bytes = mapping.read(sizeof(values));
std::array<std::uint32_t, 2> result{};
std::memcpy(result.data(), bytes.data(), bytes.size());
```

`read()` は必要に応じて非 coherent メモリのキャッシュを invalidate する。返る span はマップ領域を借用する。読み終わるまで holder を保持し、同じ範囲への書き込みと重ねない。生の `mapping.data` を読む場合は呼び出し側で `invalidate()` する。別のキューやスレッドから競合する操作は呼び出し側で同期する。

同期コピーは内部で[専用の Phase と Work](command-resource-lifetime.md#同期転送の寿命) に転送元と転送先を登録する。呼び出し元が記録中でも、その Phase を送信したり取り消したりしない。同期コピーの完了後も、別の Phase が使用中の Buffer に対する CPU 更新は制限される。

## 旧 BufferAccessor からの移行

以前の `buffer.data_` は単独の Impl を所有する `shared_ptr` だった。現在は一つの arena に複数の Impl が入るため、同じ所有者でも別の Buffer を指すことがある。公開ヘッダーだけを使う場合は次のように置き換え、利用側も再ビルドする。

| 目的 | 現在の入口 |
| --- | --- |
| 要求バイト数、用途、選択済みメモリの属性を取得する | `buffer.requested_size()`、`buffer.get_usage()`、`buffer.get_memory_properties()` |
| 親の Device を保持する | `auto device = buffer.get_device();`。Buffer の所有単位は延命しない |
| 現在の物理世代を保持して後で操作する | `vsl::BufferAccessor snapshot{buffer.backend()};` |
| 同じ実体を参照しているか調べる | 有効な Buffer 同士で `a.backend() == b.backend()` |

`backend()` は左辺値では参照を返す。元のハンドルを差し替える前に `auto ref = buffer.backend();` と値で受け取れば、その世代と所有単位が残る。`LocalBufferHolder` も生成時の世代を保持する。互換用の `parent` は元のハンドルへの非所有ポインタなので、ハンドルの破棄後は参照できない。保持した世代への部分転送には holder 自身の `copy_by_buffer` を使う。

## Phase に記録するコピー

`command::CopyBuffer` は構築時の物理世代を保持する。通常は `phase << copy;` で記録する。AHO の `BufferUpload` のように論理 Buffer の使用状態や外部の所有者も登録する場合は、記録中の Phase で次の入口を使える。

```cpp
vsl::command::CopyBuffer copy(&source.native(), &destination.native(), bytes);
auto buffer = manager.get_buffer();
copy.record(buffer, manager, source.resource_use(), destination.resource_use());
```

両端の範囲、所有者、Device を確認してから、物理世代と引数の使用状態を同じ送信へ登録する。物理世代と同じ状態を渡した場合、その端点の使用通知は一度だけ行う。引数が指す上位資源の選択と更新可否の検査は呼び出し側で行う。記録による保持は[使用終了または取消](command-resource-lifetime.md)で外れる。`record()` 自体は送信も待機も行わない。
