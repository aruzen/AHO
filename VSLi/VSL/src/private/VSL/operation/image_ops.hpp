#pragma once
#include <VSL/vulkan/_pimpls.hpp>
#include <VSL/vulkan/sampler.hpp>

// 公開facadeと寿命管理から独立したImage・Samplerのnative操作。
// 親ownerはたどらず、引数で渡したDeviceを使う。引数の検査・親の設定・資源保持は呼び出し側で行う。
namespace VSL_NAMESPACE::operation {
    // lifetime::construct_with/destroy_withへ渡すrecipe。contextは親Device。
    // 実体は要求値から構築しておく。Finalizeは部分初期化の状態からも呼ばれ、作成済みのnative資源だけを回収する。
    struct ImageRecipe {
        using Impl = impl::ImageImpl;
        using Ref = impl::ImageRef;
        using Request = impl::ImageRequest;
        // 空の大きさ・未定義の形式・不正なsample数を拒否する。
        static void Validate(const Request& request);
        static void Initialize(impl::ImageImpl& value, impl::LogicalDeviceImpl& device);
        static void Finalize(impl::ImageImpl& value, impl::LogicalDeviceImpl& device) noexcept;
    };
    // swapchainから借用したnative Imageにviewだけを作る。破棄はviewだけを行う。
    struct SwapchainImageRecipe {
        using Impl = impl::ImageImpl;
        using Ref = impl::ImageRef;
        using Request = impl::SwapchainImageRequest;
        // 借用元のswapchainとnative Image、大きさ、形式がそろわない要求を拒否する。
        static void Validate(const Request& request);
        static void Initialize(impl::ImageImpl& value, impl::LogicalDeviceImpl& device);
        static void Finalize(impl::ImageImpl& value, impl::LogicalDeviceImpl& device) noexcept;
    };
    struct SamplerRecipe {
        using Impl = impl::SamplerImpl;
        using Ref = impl::SamplerRef;
        using Request = impl::SamplerRequest;
        // 定義のない列挙値を拒否する。
        static void Validate(const Request& request);
        static void Initialize(impl::SamplerImpl& value, impl::LogicalDeviceImpl& device);
        static void Finalize(impl::SamplerImpl& value, impl::LogicalDeviceImpl& device) noexcept;
    };

    // targetのformat・extent・count・samplesから2D(配列)のnative Imageを作り、memoryを確保して結合する。
    // memory typeの選択はimpl::helper::find_memory_typeに従う。bindが終わるまでnative ImageはRAIIで保持し、
    // 確保・結合の失敗時にも作成済みのImageを解放する。確保済みmemoryはtargetに残し、所有側の破棄で回収する。
    void allocate_image(impl::ImageImpl& target, impl::LogicalDeviceImpl& device, ImageType type,
                        ImageLayout layout, MemoryProperty mem_property);
    // target.imageに対し、formatとcountに応じた2Dまたは2D配列のview(identity swizzle、mip 1)を作る。
    // aspectはformatから決める。target.imageは所有・借用のどちらでもよい。
    void create_image_view(vk::Device device, impl::ImageImpl& target);
    // view→Image→memoryの順に破棄してhandleを空にする。
    // memoryを持たないImage(swapchainからの借用)ではnative Imageを破棄しない。
    void destroy_image(vk::Device device, impl::ImageImpl& target) noexcept;

    // sampling・edgeからSamplerを作る。NEAREST以外では異方性フィルタを有効にする。
    void create_sampler(impl::SamplerImpl& target, impl::LogicalDeviceImpl& device, SamplingMode sampling, EdgeMode edge);
    void destroy_sampler(vk::Device device, impl::SamplerImpl& target) noexcept;
} // namespace VSL_NAMESPACE::operation
