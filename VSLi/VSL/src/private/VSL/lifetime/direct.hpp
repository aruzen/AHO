#pragma once
#include <VSL/define.hpp>
#include <VSL/lifetime/placement.hpp>

#include <cstddef>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>

// 共通headerと型付きslot1つだけを持つ単独配置(direct)の所有単位。
// 1回のmake_sharedでheaderとslotを確保し、slotの構築・部分初期化の巻き戻し・破棄はplacementの
// construct_with/destroy_withへ委ねる。Ledgerと同じrecipeを使い、資源固有の処理はrecipeだけに置く。
//
// Headerは所有単位内の実体が共有する親(Bufferでは親Device)を保持し、context()でrecipeへ渡す
// contextを返す。headerはslotの破棄が終わるまで生存する。外部へはheaderへのaliasing参照と
// 解決済みの実体を渡し、実体は所有単位を指さない。
namespace VSL_NAMESPACE::lifetime {
    template<class Header>
    using HeaderContext = std::remove_reference_t<decltype(std::declval<Header&>().context())>;

    // 構築済みの実体と、それを含む所有単位のheaderへの強い参照。
    template<class T, class Header>
    struct Placed {
        T* value = nullptr;
        std::shared_ptr<Header> owner;
    };

    template<class Header, class T, class R>
    requires Recipe<R, T, HeaderContext<Header>>
    class DirectOwner {
        Header _header;
        alignas(T) std::byte _storage[sizeof(T)];

    public:
        // 構築に失敗した場合はconstruct_withが同じrecipeで回収し、headerだけが破棄される。
        template<class... Args>
        explicit DirectOwner(Header header, Args&&... args);
        DirectOwner(const DirectOwner&) = delete;
        DirectOwner& operator=(const DirectOwner&) = delete;
        ~DirectOwner();

        Header& header() noexcept { return _header; }
        T& value() noexcept { return *std::launder(reinterpret_cast<T*>(_storage)); }
    };

    // Headerとslotを1つの確保で作り、slotにTを構築してrecipeで初期化する。
    template<class T, class R, class Header, class... Args>
    requires Recipe<R, T, HeaderContext<Header>>
    Placed<T, Header> make_direct(Header header, Args&&... args);

    template<class Header, class T, class R>
    requires Recipe<R, T, HeaderContext<Header>>
    template<class... Args>
    DirectOwner<Header, T, R>::DirectOwner(Header header, Args&&... args) : _header(std::move(header)) {
        construct_with<T, R>(_storage, _header.context(), std::forward<Args>(args)...);
    }

    template<class Header, class T, class R>
    requires Recipe<R, T, HeaderContext<Header>>
    DirectOwner<Header, T, R>::~DirectOwner() {
        // headerはメンバーとしてこの後に破棄されるため、recipeの破棄中はcontextが有効。
        destroy_with<R>(value(), _header.context());
    }

    template<class T, class R, class Header, class... Args>
    requires Recipe<R, T, HeaderContext<Header>>
    Placed<T, Header> make_direct(Header header, Args&&... args) {
        auto owner = std::make_shared<DirectOwner<Header, T, R>>(std::move(header), std::forward<Args>(args)...);
        T* value = &owner->value();
        Header* shared_header = &owner->header();
        return {value, std::shared_ptr<Header>(std::move(owner), shared_header)};
    }
} // namespace VSL_NAMESPACE::lifetime
