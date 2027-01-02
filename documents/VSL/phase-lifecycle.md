# Phaseの画像番号・同期・寿命

RenderPass構成APIのPR #56に続く修正。frame slotはCommandBuffer・acquire用Semaphore・完了Fenceの添字、image_indexは取得したSwapchain画像・FrameBuffer・present用Semaphoreの添字として扱う。

`DEFAULT_BUFFER_SIZE`は利用側とライブラリが共有する既定値で、CommandBufferの省略時個数とSwapchainの要求画像数に使う。変更する場合は、それらを生成する前に正の値を設定する。既存オブジェクトの個数は変更せず、明示したCommandBufferの個数も優先する。

- `DefaultPhase::get_current_index()` はframe slot、`get_image_index()` は取得画像番号。取得前のimage_indexはUINT32_MAX。
- 旧RenderPassBeginも取得画像番号を参照する。新Beginの明示target_indexはそのまま優先する。
- present用SemaphoreはSwapchain画像単位で用意する。ユーザーが渡すcalculation_finishも実画像枚数分が必要。省略時はSwapchainが保持するSemaphoreを利用する。
- acquire用Semaphoreを省略した場合は、取得FenceをCPUで待ってから記録する。SemaphoreとFenceの両方をnullにしてacquireする経路はない。
- Phaseは前回同じCommandBufferを使用した送信の完了を待ってからresetする。外部Fenceを省略しても内部Fenceで管理する。Fenceをresetするのはacquire成功後のsubmit直前。
- `ComputePhase` のSemaphore待機stageは既定ALL_COMMANDS。末尾のwait_stage引数でTRANSFER / COMPUTE_SHADER等を指定できる。
- present前にCPUで全Fenceを待たない。画像ごとのrender-finished SemaphoreでGPU / presentation間を同期する。
- `Completion` は描画・転送の一つの送信を識別し、presentationの完了は表さない。Swapchainやpresent用Semaphoreの破棄前には別途完了管理が必要。PENDING / SUBMITTED / COMPLETE / CANCELLEDを区別し、native Fence再利用後も古い完了結果を維持する。PENDING / CANCELLEDのwaitはfalse。
- `Completion::retain()` は送信前にGPUリソースを保持する。RenderPassBeginはFrameBufferを保持する。任意の描画コマンドすべてのリソース保持を自動化したものではなく、必要に応じて利用側もretainする。
- Phaseのcopy / moveを禁止し、同じmanagerへの入れ子の記録を拒否する。同じqueueやCompletionへの並行CPUアクセスは利用側で同期する。

## 明示的な送信とpresent

```cpp
auto phase = manager.start_phase<vsl::DefaultPhase>(swapchain);
const auto image_index = phase.get_image_index();
// 対象画像へのRenderPassと必要な読み戻しコマンドを記録する。
auto completion = phase.completion();
phase.submit_commands();
phase.present();
// CPUで結果が必要になったときにcompletion.wait()する。
```

既存のsubmitはsubmit_commandsとpresentを順に実行する。デストラクターの自動送信も維持する。acquireでOutOfDateなら記録を開始せず、submitはWANT_RECREATE_SWAPCHAINを返す。Suboptimal時は取得画像を送信・presentしてから再生成を要求する。

記録中のComputePhaseはcancelでき、送信せずCompletionをCANCELLEDにする。DefaultPhaseのcancelは部分記録を捨てたうえで、取得済み画像を空の送信・presentで返す。破棄時の例外巻き戻しでもこの処理を行う。submit後のcancelは既に送信した仕事を取り消さず、未実行のpresentを完了する。

## 寿命管理の修正

- CommandPoolは最後の所有者で破棄する。CommandBufferは使用した送信の完了後に解放し、その後poolを解放する。
- CommandBufferの個数0は割当前にinvalid_argumentで拒否する。明示値と既定値の両方を対象とし、未割当状態の後処理ではnative freeを呼ばない。
- 同期HolderからSynchroManagerへの参照はweak、deviceへの参照はsharedとする。HolderはManagerより長生きでき、Managerとの循環所有を作らない。
- native Fence / Semaphore は最後の所有者が解放する。明示 destroy に成功すると対応する登録と配列を空にする。繰り返し呼び出しても同名の新しい Holder を消さない。
- AHOのDrawPhaseから全Fence待ちを除去。Windowリサイズ時はdeviceの処理完了を待ち、present用Semaphore数を新しい画像数へ合わせる。

### Semaphore の使用予約

`ComputePhase::setup()` は wait と signal に使う実体を選び、送信の Work に予約を持たせる。setup 後に Phase の公開フィールドを差し替えても、送信には予約した実体を使う。別の実体を使う場合は setup 前に指定する。予約は個々の実体で数え、同じ配列を使う他の Phase の予約を取り消さない。Holder のコピーは予約を増やさない。

| 状態 | `SemaphoreHolder::destroy()` と `SynchroManager::destroy_semaphore()` |
| --- | --- |
| 記録中・送信済みで完了未確認・投入の成否が未確定 | `std::logic_error` を送出。名前・配列を維持する |
| 未送信の取消・投入失敗確定・完了観測・device lost | 当該 Work の予約を解除。他の使用がなければ破棄できる |
| 描画の完了観測後、present 呼び出し前 | signal の予約が残る。present の前に破棄できない |
| present 呼び出し後 | 残る送信の予約が外れた後、回収時に present queue の idle を確認する |

明示破棄では graphics の fence をポーリングしない。先に対象の `Completion::wait()`、外部 Fence の待機、または `CommandManager::wait_idle()` などで完了を観測する。Phase 外で直接行う Vulkan 操作と、同じ実体・queue への CPU 並行アクセスは利用側が同期する。公開型のレイアウト変更を含むため、利用側も再ビルドする。

`DefaultPhase` は取得用 Semaphore があるときも slot ごとに取得用 Fence を持つ。成功した acquire の Fence を次回の同じ slot の取得前または破棄前に待つ。これにより取得後に graphics を送信できなくても、取得側の signal が終わる前に Semaphore を破棄しない。通常の取消で画像を返すときも、再記録に引き継ぐまで予約を維持する。

### Swapchain の世代と回収

`DefaultPhase` は取得した世代を present まで保持する。公開の `swapchain` を差し替えても、送信、取消時の再記録、表示には取得した世代を使う。Work の保持は graphics の使用終了か記録の取消で外す。公開の accessor や画像の所有者が残っている間は、その参照も世代を保持する。

表示用 Semaphore と Swapchain は回収時に最後の present queue を待つ。queue の待機が失敗した場合は device 全体の待機を試す。これは [Vulkan の WSI 仕様](https://docs.vulkan.org/spec/latest/chapters/VK_KHR_surface/wsi.html#vkQueuePresentKHR) に従って queue 上の使用を確認する処理で、画面に表示された時刻は判定しない。明示破棄で使用終了を確認できなければ登録を残して `std::runtime_error` を送出する。

自動破棄で取得・表示の終了が不明なら、使用中の可能性がある native 資源を Device に預ける。初めて WSI に使う各実体で管理領域を一つ確保し、延期時の追加確保を避ける。Swapchain は Surface と内部の表示用 Semaphore も一緒に移す。取得用 Semaphore がない場合は Swapchain 側で取得用 Fence を保持する。

同じ Device の `CommandManager::wait_idle()` は呼び出し前に預けた分を再確認する。待機成功後も取得用 Fence が未通知なら次回へ持ち越す。device lost では回収し、それ以外の待機エラーでは保持を続ける。再確認が行われない場合、未回収資源と Device は互いを保持したまま残る。

### Window を閉じた後の Surface

`PureWindow::close()` はその Window を非表示にし、全 alias の `window_handle` を空にして、更新とプラグインの登録を解除する。以後は新しい Swapchain の作成と `DefaultPhase` による新規の画像取得を拒否する。取得済みの画像を返す経路は維持する。

Swapchain の各世代は Device と Surface を保持する。Surface は Instance と native Window を保持し、プラグインを含む WindowData へは戻らない。リサイズ前の画像、回収待ちの Swapchain、外部の Surface などが残っていれば、その Window の破棄だけを延期する。通常の Device の所有だけで各 Window が延命されることはない。AHO の Window のコピーが持つ描画資源も所有者に含む。

Window の作成・更新・close はメインスレッドで行い、同じ Window の取得処理と同期する。[GLFW のスレッドと再入の制約](https://www.glfw.org/docs/latest/intro_guide.html#reentrancy) に従い、最後の参照が別スレッドや VSL の framebuffer コールバックで外れた場合は、メインスレッドの `Update()`、`NoCheckUpdate()` などで回収する。イベントループ終了後に別スレッドで最後の参照を外す場合は、その終了を待ってからメインスレッドで `PureWindow::CollectClosedWindows()` を呼ぶ。戻り値は今回破棄した native Window の数。利用側が独自に登録した GLFW コールバックからは close と回収を直接呼ばない。

最後の native Window の回収時に VSL が GLFW を終了する。`WINDOWS.empty()` は論理的に開いた Window がないことだけを示す。未回収の Window がある状態で利用側から `glfwTerminate()` を呼ばない。公開型のレイアウト変更を含むため利用側も再ビルドする。

## 検証と既存PRとの分担

取得画像の選択・読み戻し・presentを複数フレームで確認し、取得済みフレームのcancel、無関係な未signal Fenceを待たないこと、Completionの保持とFence再利用、同期Holderの寿命と繰り返しdestroyをvalidation Layer付きで検証する。

最初の検証ではAHOの描画assertionは成功したが、同期オブジェクトの循環所有でVulkan deviceが残り、validation Layerの終了処理で停止した。上記の所有修正はこの調査に基づく。同じ終了hangのあるテストを繰り返す代わりにスタックを採取した。

PR #78〜#80のBuffer修正、#87のCommandBuffer::next実装、#88のコマンド基底デストラクター修正等は別PRの範囲とし、差分を重複させない。

present用Semaphoreの画像単位での再利用は[Khronosの説明](https://docs.vulkan.org/guide/latest/swapchain_semaphore_reuse.html)、Fence resetの順序は[Swapchain再生成の説明](https://docs.vulkan.org/tutorial/latest/03_Drawing_a_triangle/04_Swap_chain_recreation.html)に従う。拡張なしVulkanにおけるpresentation完了・Swapchain終了時の厳密な寿命管理には既知の制約があり、本修正はswapchain-maintenance拡張の追加実装を含まない。

## 2026-10-18 検証結果

Apple M1 / MoltenVK、Apple Clang 17、Vulkan SDK 1.4.309.0、Debug。関連targetの再ビルド成功。VSL全体とAHOのReadback / DrawPhaseおよびAHOヘッダーcompileで208件成功、失敗0、環境skip 0。既存26件はDISABLEDのまま。AHO DrawPhase 3件はassertionだけでなくプロセス終了まで成功した。新しいPhase・同期・Swapchain読み戻しのテストはvalidation Layerを有効にした。Windows / Linux実行は未検証。

```sh
ctest --test-dir build-vsl-phase --output-on-failure \
  -R '^(VSL\.|AHO\.(ImageReadback(Busy)?VulkanIntegrationTest|DrawPhaseVulkanIntegration)\.|AHO\.Compile\.Header\.image_readback\.hpp$)'
```

Completion追加と内部所有構造の変更により、VSL / AHO / 利用側を同じヘッダーで再ビルドする必要がある。

## 2026-10-20 セルフレビュー

以前は送信の wait / signal に使った Semaphore を Phase が保持し、SynchroManager と Holder を先に破棄すると GPU 参照中に破棄され得た。現在は上記の使用予約で自動解放と明示 destroy の双方を扱う。

外部FenceをFenceHolder経由でwait / resetすると、まだ照会していない古いCompletionが再利用後のFenceを見て未完了に戻る問題も修正した。Fenceから送信へのweak参照で対応を記録し、wait成功時とreset / destroy前に完了結果を保存する。所有循環は追加しない。

修正前にSemaphore保持不足と外部Fence再利用の回帰テストが失敗することを確認した。回帰ケースでは全Fence / 添字指定のwait・reset、別APIで完了待機した後のreset、完了したFenceの明示destroy後も古いCompletionを照会する経路を扱う。

同じM1 / MoltenVK環境でVSL全体・AHO Readback / DrawPhase・公開ヘッダーcompileの関連210件成功、失敗・環境skip 0。既存26件DISABLEDは維持。GPUリソース作成・submit・待機の追加はなく、CPU側の所有参照とFence完了結果の追跡を補った。
