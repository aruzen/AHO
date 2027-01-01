# バッファ間転送

`destination.copy_by_buffer(manager, &source)`は送信元バッファの要求サイズ全体を転送先の先頭へコピーする。転送先が小さい場合は、コマンドを記録する前に`std::out_of_range`を送出する。コピー量を小さく切り詰める処理は行わない。

`LocalBufferHolder::copy_by_buffer`はholderのoffsetから転送し、holderのsizeを上限とする。マッピング範囲外の領域は書き換えない。

送信元には`TRANSFER_SOURCE`、転送先には`TRANSFER_DESTINATION`が必要で、双方とCommandManagerは同じデバイスに属する必要がある。空の送信元、無効なバッファ、同一ストレージへの重複コピーは`std::invalid_argument`で拒否する。

ここで行うのは保持済みの容量・用途・デバイス情報の比較だけで、データ走査やGPU問い合わせを伴わない。CPU側の`copy`と`uncheck_copy`の使い分けは従来どおりである。転送の完了待ちは従来どおり同期的に行い、後続のCPU読み出しに必要な可視性の確保は呼び出し側の責任とする。

## Phase に記録するコピー

`command::CopyBuffer` は構築時の物理世代を保持する。通常は `phase << copy;` で記録する。AHO の `BufferUpload` のように論理 Buffer の使用状態や外部の所有者も登録する場合は、記録中の Phase で次の入口を使える。

```cpp
vsl::command::CopyBuffer copy(&source.native(), &destination.native(), bytes);
auto buffer = manager.get_buffer();
copy.record(buffer, manager, source.resource_use(), destination.resource_use());
```

両端の範囲、所有者、Device を確認してから、物理世代と引数の使用状態を同じ送信へ登録する。物理世代と同じ状態を渡した場合、その端点の使用通知は一度だけ行う。引数が指す上位資源の選択と更新可否の検査は呼び出し側で行う。記録による保持は[使用終了または取消](command-resource-lifetime.md)で外れる。`record()` 自体は送信も待機も行わない。
