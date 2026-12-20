# インストールしたAHOの利用

AHO/VSLをビルドし、`cmake --install build --prefix <配置先>`で配置します。利用側は依存のインストール先を`CMAKE_PREFIX_PATH`等で指定し、以下だけを記述します。

```cmake
find_package(AHO CONFIG REQUIRED)
add_executable(application main.cpp)
target_link_libraries(application PRIVATE AHO::AHOLi)
```

公開includeとC++26要件はtargetから伝播します。AHOConfigがVSL・saitekikuukanを、VSLConfigがVulkan・glfw3・SPIRV-Cross coreを解決します。MSDF付きの配置ではmsdfgenも必要です。VSLだけを使う場合は`find_package(VSL CONFIG REQUIRED)`と`VSL::VSL`を使います。開発ツリー内でも同じtarget名を使えます。

VulkanやGLFWのライブラリをAHOと同じディレクトリへコピーする必要はありません。CMakeで見つかる各packageを使います。SPIRV-Crossは利用するC++コンパイラーと標準ライブラリのABIを揃えてビルドしてください。たとえばmacOSのGCCとHomebrewのClang製C++ライブラリは混在させません。

`python3 tools/cmake/check_installed_package.py --build-dir build`で、配置先の移動、saitekikuukanの別prefixへの分離、AHO::AHOLiだけにリンクするconsumerのコンパイル・リンク・実行を検証できます。公開includeの手動追加やVSLの先行find_packageは行いません。検証用の配置とconsumerはbuild内の`package-check-*`に残ります。追加のツールチェーン指定は`--cmake-arg=-D名前=値`で渡せます。

## Typed 用の CPU 配置情報

VSL の構成時に `-DVSL_STATIC_LAYOUT=ON` を指定すると、次のターゲットも使えます。既定は OFF で、通常の `VSL::VSL` は生成処理を必要としません。

```cmake
find_package(VSL CONFIG REQUIRED COMPONENTS StaticLayout)
target_link_libraries(application PRIVATE VSL::StaticLayout)
```

`<VSL/utils/static_layout.hpp>` の `vsl::storage::BufferLayout`、`ImageLayout`、`SamplerLayout` は、各 CPU 側 Impl の `SIZE`、`ALIGNMENT` と配置契約の `REVISION` を提供します。Buffer のペイロードや Vulkan のデバイスメモリは含みません。公開ヘッダーから `BufferImpl` のメンバーへ直接アクセスしていたコードでは、`BufferAccessor` の `requested_size()` や `data()` などを使ってください。

VSL と同じターゲット設定でコンパイルしたオブジェクトから設定ごとに寸法を抽出し、製品側で実型と照合します。ターゲットの実行は不要です。異なる寸法が混在する場合や LTO 等で記録を抽出できない場合は生成を中断します。アーキテクチャごとにビルドし、既存の VSL アーカイブと同様に Debug と Release は別の prefix にインストールしてください。

[固定配置の生成入口](typed-resource-allocation.md#bufferimpl-の固定配置)の引数型に版と寸法が含まれます。異なる組み合わせはリンクに失敗します。配置情報だけを利用するコードでは `vsl::storage::verify_layout(vsl::storage::BufferLayout{})` で明示的に照合できます。これは標準ライブラリやすべての型の ABI を保証するものではありません。寸法に現れない配置契約の変更時は版を更新します。上記のインストール検査は、このターゲットを有効にすると、公開ヘッダーで実体が不完全型であることと、版や寸法を変えたときのリンク失敗も確認します。
