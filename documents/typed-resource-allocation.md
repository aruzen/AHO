# Typed資源の割当宣言と生成

## 発見した不足

TypedFrameResourcesは任意の型付き資源構造体を管理するが、bufferの生成・descriptorの生成・writeによる接続は利用側のconstructor／Factoryに残っている。ResourceSchemaだけでは、buffer内部の要素数・フレーム枠ごとの独立性・外部資源との共有方法は確定できない。

既存のResourceSchemaをshaderとの契約として維持し、別の割当schemaでこれらを宣言する。stackは割当schemaと計画、資源の自動生成と接続、Sample適用の3段階とする。

## 割当schema

- `ResourceAllocationSchema<Resources, Allocations...>`はshaderの全bindingをちょうど1回ずつ指定する。不足・重複・未知のbinding・画像へのbuffer割当・不正なscopeはcompile時に拒否する。
- `BufferAllocation<set, binding, FixedElements<N>, ResourceScope::PER_FRAME>`で各descriptor要素につきNレコードのbufferを作る。既定は1要素、PER_FRAME。
- `ResourceScope::SHARED`はbufferを全枠で共有する。同じsetにPER_FRAMEのbindingがあればsetは枠ごと、全bindingが共有ならsetも1つを共有する。
- `RuntimeElements`は`ResourceAllocationSizes<Schema>::set<set, binding>(count)`で実行時の要素数を指定する。未指定・0は計画時に拒否する。
- `ExternalAllocation<set, binding>`は既存のTyped資源を接続する。画像サイズや初期layoutなどは既存の資源作成・同期APIで指定する。
- descriptorの配列数はResourceSchema、buffer内部の要素数は割当schemaが持つ。通常の `BufferAllocation` は配列要素ごとに独立した実体を作る。

## 一つの Buffer を複数箇所へ接続する

`ResourceId` は schema 内の資源を表す。`BindingKey` は set・binding・配列要素を表す。`ResourceSlot` は寿命群とその中の配置番号を持つ。同じ ID に接続した要素は、同じフレーム枠で一つの実体と使用状態を共有する。

```cpp
namespace t = vsl::typed;
using Bias = t::BufferResource<t::ResourceId{10}, t::FixedElements<1>, t::ResourceScope::SHARED>;
using Extra = t::BufferResource<t::ResourceId{20}, t::FixedElements<1>, t::ResourceScope::SHARED>;
using Allocation = t::ResourceAllocationSchema<Resources,
    t::BufferAllocation<2, 0>, t::BindBuffers<2, 1, Bias>,
    t::BufferAllocation<2, 3>, t::BindBuffers<5, 0, Extra, Bias>>;

static_assert(Allocation::Id({5, 0, 1}) == Bias::ID);
static_assert(Allocation::Slot(Bias::ID) == Allocation::Slot(t::BindingKey{2, 1}));
```

この例は `typed_bundle.comp` に対応する。set 2 の binding 1 と set 5 の配列の後半が Bias を読む。共有分は Buffer 2 個で、接続先は 3 個。最初の接続先でだけ実体と payload の確保量を計上し、各 descriptor は個別に数える。匿名の内部割当は `Id` が空になり、外部入力には内部 slot を作らない。

同じ ID の用途、payload の型とレイアウト、寿命群、要素数の方針は一致させる。配列の各要素は同一の寿命と容量方針を用いる。`RuntimeElements` の場合は接続先の各 binding に同じ実行時要素数を指定する。不一致は Vulkan 資源の生成前に拒否する。

`ResourceAllocationPlan<Schema>`はGPUを使わずにbuffer数、descriptor set／descriptor数、論理payload byte数を計算する。固定容量ならconstexprでも利用できる。積と合計のoverflowは検出する。

外部資源のbuffer数／payload bytesは新規確保に数えない。外部資源を接続するために生成するdescriptorは計画へ含める。

## メモリ計画の境界

payload byte数はC++のsizeofと要素数の積。Vulkan memory requirements、alignment、専用allocation、descriptor poolのdriver内部メモリ、ホスト側pimplの確保量は含めない。

## BufferImpl の固定配置

通常の `TypedResourceBundle<Allocation>` はライブラリ内部で動的に配置を計画する。[VSL::StaticLayout](installed-package.md) をリンクすると、同じ schema で固定配置も選べる。

```cpp
#include <VSL/utils/typed_resource_bundle.hpp>
#include <VSL/utils/typed_static_buffers.hpp>

using Bundle = vsl::typed::TypedResourceBundle<Allocation, vsl::typed::StaticBufferPlacement>;
Bundle resources(context.commands(), context.descriptor_manager(), sizes);
```

共有分と各フレーム枠を別々に確保する。各ブロックの slot 数は、該当 scope の重複を除いた内部 Buffer の個数。外部入力は除き、0 個のときは確保しない。`RuntimeElements` は各 Buffer の容量だけを変える。フレーム枠の個数は実行時に決まる。

固定配置では親 Device を保持する header と整列済みの実体領域を同じオブジェクトに置く。`FixedPlan` が各 slot の寸法から整列済み offset と領域サイズをコンパイル時に計算する。`FixedBlock` は Buffer・Image・Sampler の混在に対応する。構築中に完成した先頭部分の長さだけを管理し、失敗時も最後の参照を解放するときも逆順で破棄する。実体の生成と破棄は通常配置と同じ Recipe を使う。

画像の形式、サイズ、使用方法や Sampler の設定は descriptor の型だけでは決まらないため、既存の画像と Sampler は外部入力で接続する。

### Buffer の型と生成引数

通常の `Buffer<usage, property, mode>` と固定配置は、型から用途、要求するメモリ属性、共有方式を取得する。生成時に渡すサイズの単位はバイト。Typed の descriptor では、要素数からバイト数への変換とオーバーフロー検査を先に行う。選択されたメモリが要求以外の属性も持つ場合、構築後の `get_memory_properties()` にはその属性も含まれる。

bundle を使わずに複数の Buffer を同じ寿命で確保する場合も、`VSL::StaticLayout` をリンクする。次の例は頂点用に1,024バイト、インデックス用に512バイトを要求する。

```cpp
#include <VSL/utils/typed_static_buffers.hpp>
#include <VSL/vulkan/buffer.hpp>

using Vertex = vsl::Buffer<vsl::MemoryType::VERTEX_BUFFER, vsl::MemoryProperty::HOST_VISIBLE>;
using Index = vsl::Buffer<vsl::MemoryType::INDEX_BUFFER, vsl::MemoryProperty::HOST_VISIBLE>;

auto [vertices, indices] =
    vsl::typed::StaticBufferPlacement::Place<Vertex, Index>(device, {1024, 512});
```

旧入口の `Place(device, requests)` と返された参照からの手動構築を、上記の型指定に置き換える。戻り値は指定順の Buffer を収めたタプル。各 Buffer はブロックを共有所有し、一方だけを残しても両方の実体が生存する。使用状態は Buffer ごとに独立している。寿命が異なる資源は別々に配置する。

生成情報は、異なる用途の Buffer をまとめて扱う内部処理でも使う。CPU 上の slot の大きさは `BufferImpl` の寸法で決まり、Buffer が扱うデータのバイト数には依存しない。Vulkan のデバイスメモリは個別に確保する。

### descriptor の配置

descriptor manager を省略すると、共有分と各フレーム枠で独立に pool、layout、set を生成する。set のある寿命群ごとに一つの pool を作り、種類別の容量には配列の全要素を数える。同じ Buffer を複数の binding で共有しても descriptor は接続先ごとに必要になる。各群は最大 `graphic_resource::MAX_POOL_SIZE` set。set 番号が疎でも、schema の宣言順に同じ寿命群の set だけを数え、構築先の添字をコンパイル時に決める。

| Buffer の配置 | manager 省略時に一緒に配置する CPU 側の実体 |
| --- | --- |
| `RuntimeBufferPlacement`（既定） | 同じ寿命群の Buffer、pool、layout、set を一つの arena に置く |
| `StaticBufferPlacement` | Buffer は従来の固定ブロックに置き、pool、layout、set を別の arena に置く |

固定記録処理は Buffer のブロックを保持するため、set とブロックを別の所有単位にして自己所有を防ぐ。動的配置では同居する実体を借用する。manager を渡す既存の呼び出しでは引き続き manager に set の割り当てを委ねる。いずれも Vulkan のデバイスメモリ確保は別に行う。

### 記録時の参照と保持

固定配置の set には、寿命群ごとに参照する slot をコンパイル時に選んだ記録処理を接続する。記録時には各ブロックを Work へ保持し、`FixedBlock::at<I>()` で基点と定数 offset から実体を借りて物理世代の使用を登録する。同じ set 内で同じ ID が複数回登場しても登録は一度。同じブロックが複数の set に登場した場合は control block を照合してから強参照を追加する。descriptor の native handle は write 済みのものを bind する。

外部入力には個別の所有と使用通知を維持する。Typed のコピーや `auto raw = set.backend();` を通じて binding の更新に成功すると、その set の固定記録処理を外し、次の記録から更新済みの参照一覧を使う。検査に失敗した場合は旧 binding と固定記録処理を維持する。通常の `raw.update` が配列の先頭だけを書き換えた場合も、残りの要素の所有と使用通知を維持する。未初期化の要素があれば `require_complete()` は失敗する。[記録と更新の契約](VSL/command-resource-lifetime.md#descriptor-set-の更新と記録)も参照。

通常の `CopyBuffer` はコマンド生成時に source と destination を解決して保持する。記録時には保持済みの所有者を参照で比較し、同じブロックは一度だけ Work に追加する。

固定 Buffer ブロックには slot ごとの破棄記録や配置表を確保しない。要求と参照の一時配列、各ラッパーが共有する所有権、descriptor arena の管理情報、Vulkan デバイスメモリは残る。配置を切り替えても、コマンドによる保持や完了・取消の契約は共通。

## 宣言からの自動生成

`TypedResourceBundle<Allocation>` は CommandManager を受け取り、割当 plan、共有資源、フレーム資源、set の生成と接続をまとめる。要素型・buffer usage・descriptor 配列数は既存 ResourceSchema から取得する。

```cpp
using Allocation = t::ResourceAllocationSchema<Resources,
    t::BufferAllocation<0, 0>,
    t::BufferAllocation<1, 0, t::FixedElements<1>, t::ResourceScope::SHARED>>;
using Bundle = t::TypedResourceBundle<Allocation>;
Bundle resources(context.commands());
resources.initialize_shared([&](Bundle::Shared& shared) {
    shared.buffer<1, 0>().copy(std::span(&palette, 1));
});
resources.update(phase, [&](Bundle::Frame& frame) {
    frame.buffer<0, 0>().copy(std::span(&parameters, 1));
});
const auto& frame = resources.get(phase);
phase << frame.bind_resources(pipeline.bind_vertices(vertices)).draw(3);
```

- owned bufferはHOST_VISIBLE | HOST_COHERENTでpayload bytesを0初期化する。`TypedResourceBuffer(device, std::in_place, count)`を追加し、payload型が整数でも値とのoverloadを曖昧にしない。ホスト側に同サイズの一時vectorを作らず、mappingへ直接書き、既存のflushを呼ぶ。
- 全資源を生成してsetへ自動接続する。疎なset番号、複数set、descriptor配列に対応する。`frame.set<set>()`はconst参照、`frame.bind_resources(binding)`はResourceSchema順に全setをbindする。
- フレーム用bufferの変更は`update`内で`frame.buffer<set, binding, array_element>()`を使う。`get`後のbuffer、共有buffer、setはconstのため通常APIから更新できない。
- 共有bufferは`initialize_shared(callback)`で最初のフレーム利用前に1回だけ初期化できる。再入・フレーム開始後の初期化・二度目の初期化は拒否する。callbackの失敗後は部分初期化状態を利用させず、bundleを再作成する。
- `RuntimeElements` の容量は `Bundle(commands, sizes)` または `Bundle(commands, descriptors, sizes)` の `ResourceAllocationSizes` へ渡す。plan の確定と device の descriptor range 上限の検査は実 buffer 生成前に行う。構築途中の例外は構築済みの実体を逆順に破棄して巻き戻す。
- 外部資源は`external_resource<set, binding>(typed_resource)`、descriptor配列はstd::arrayで渡す。全ExternalAllocationへの入力が必要で、種別・payload・配列数・不足・重複・余分な入力をcompile時に照合する。device・usage・offset/rangeは既存TypedDescriptorSetの検証を通す。
- 資源と set は Frame／SharedState が保持する。bundle は配置方法と manager の有無にかかわらず `FrameRetention::COMPLETION` を選ぶ。記録中に bundle を破棄しても、使用した Frame の追加保持は完了観測または取消まで続く。外部の所有者が残る資源は引き続き有効。bundle と Frame の copy は禁止、move は許可する。

### 同期と所有の契約

update／initialize_sharedの参照や可変bufferのaliasを保存し、後から書き換えてはならない。callback内では記録・submit・cancelを行わず、資源の更新に限る。getの参照と、それを使うcommandは取得したPhase内で使用する。共有初期化後のCPU書き換えは行わない。C++側の外部aliasやbackend escapeを封じるものではない。

SHAREDは共有の宣言であり、GPUのbarrier挿入ではない。共有storage bufferや外部画像へのGPU書き込み、画像layout遷移は既存の同期APIで管理する。画像の寸法・upload・device-local bufferへの転送は今回は自動化せず、ExternalAllocationで接続できる。

### ファイル構成

- typed_resource_allocation.hpp: 宣言・容量・GPUを使わない計画。
- typed_resource_bundle.hpp: 利用側APIとFrameの型付きaccessor。
- typed_resource_bundle_detail.hpp: tupleからのbuffer／set生成と自動接続、外部入力の型照合。
- typed_resource_bundle.cpp: device依存の事前検証。

## Sampleへの適用

Scene UBOをPER_FRAME、Palette UBOをSHAREDで宣言し、手書きの資源constructor・Factory・write接続を削除した。`initialize_shared`でPalette、`update`で現在のSceneを更新し、`frame.bind_resources`で生成済みsetを描画へ渡す。3枠で4 buffers／4 sets／4 descriptors／112 payload bytesを計画する。

## 検証

- 割当計画: LLVM 20 / C++26 / DebugでVSLとテストをビルド。CPUテスト5件・コンパイル契約11件成功。変更C++ 3ファイル／2TUのformat・命名・配置検査は違反0件。
- Debugビルド中に環境の空き容量不足が発生した。並列数を6から2へ下げて再開し、ビルド完了。製品コードや他の作業ファイルの削除は不要だった。
- 自動生成: MoltenVK 1.4.2とvalidation layerでGPUテスト9件、コンパイル契約15件成功。3枠／12送信、疎なset・共有と独立性・UBO/SSBO・descriptor配列・外部texture配列・失敗時の巻き戻しを検証。skip・validation errorなし。
- 自動生成層の変更C++ 6ファイル／3TUのformat・命名・配置検査は違反0件。
- 既存Typed機能・Phase・新規schema／bundleを含む回帰テスト217件成功、skip・validation errorなし。
- Sample画像検証: 3枠／12送信、238831画素のUBOによる時間変化、1720×1080 → 2000×1360へのresize、pipeline生成1回、2つのdescriptor setを各1回bind。実画像でも左右のquadを確認。変更C++ 2ファイル／2TUのstyle検査は違反0件。
- Sample通常イベントループは追加driver指定なしで120フレーム成功、validation errorなし。Sampleの2shader・bundle compute fixtureのspirv-val、MSBuild XML検査も成功。Windows/Linuxの実行は未検証。
