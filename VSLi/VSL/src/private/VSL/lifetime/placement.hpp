#pragma once
#include <VSL/define.hpp>

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <new>
#include <span>
#include <type_traits>
#include <utility>

// 検査済みの領域1つに対する、型ごとの構築・部分初期化の巻き戻し・破棄。管理データを持たない。
// 単独の指定領域(direct)では呼び出し側がTとcontextを保持して直接使い、Ledgerは同じ関数を
// 破棄記録の関数ポインタへ型消去して使う。
//
// 追加の初期化・破棄が必要な型は、型の外側でrecipeを定義して渡す。recipeは次の静的関数の組:
//   static void Initialize(T& value, Context& context);          失敗時は例外を送出する
//   static void Finalize(T& value, Context& context) noexcept;   デストラクタの直前に呼ぶ
// FinalizeはInitializeが途中で失敗した状態からも呼ばれるため、途中までの取得を回収できること。
// contextは外側(後段のBufferではDevice)が所有し、破棄まで生存させる。コンストラクタだけで
// 完結する型はrecipeを使わずconstructとdestroyで扱う。
namespace VSL_NAMESPACE::lifetime {
    enum class LifetimeError : std::uint8_t {
        BUSY,                // 構築・初期化・破棄の処理中にLedgerへ再入した
        COMMITTED,           // commit後に構築・巻き戻し・commitを要求した
        NOT_COMMITTED,       // commit前にブロックの検証を要求した
        PLAN_MISMATCH,       // 検証に渡した計画がLedgerの計画と一致しない
        INDEX_OUT_OF_RANGE,  // 計画に存在しないslot
        ALREADY_CONSTRUCTED, // 構築済みのslotへ再度構築しようとした
        OUT_OF_ORDER,        // 計画順で次のslotより先を構築しようとした
        SLOT_TOO_SMALL,      // slotのsizeが型のsizeに足りない
        MISALIGNED_SLOT,     // slotのalignmentが型の要求を満たさない
        INCOMPLETE,          // 全slotを構築する前にcommitした
    };

    template<class R, class T, class Context>
    concept Recipe = requires(T& value, Context& context) {
        R::Initialize(value, context);
        { R::Finalize(value, context) } noexcept;
    };

    // bytesの先頭にTを置けるか検査し、置けるならそのアドレスを返す。
    template<class T>
    std::expected<std::byte*, LifetimeError> checked_address(std::span<std::byte> bytes) noexcept;

    // 前提: addressはchecked_address<T>等で検査済みで、呼び出し側がその範囲への排他的な構築権を持つ。
    // 例外は再送出し、その時点でaddressに実体は残らない。
    template<class T, class... Args>
    T& construct(std::byte* address, Args&&... args);
    template<class T, class R, class Context, class... Args>
    requires Recipe<R, T, Context>
    T& construct_with(std::byte* address, Context& context, Args&&... args);

    template<class T>
    void destroy(T& value) noexcept;
    template<class R, class T, class Context>
    requires Recipe<R, T, Context>
    void destroy_with(T& value, Context& context) noexcept;

    template<class T>
    std::expected<std::byte*, LifetimeError> checked_address(std::span<std::byte> bytes) noexcept {
        if (bytes.size() < sizeof(T))
            return std::unexpected(LifetimeError::SLOT_TOO_SMALL);
        if (reinterpret_cast<std::uintptr_t>(bytes.data()) % alignof(T) != 0)
            return std::unexpected(LifetimeError::MISALIGNED_SLOT);
        return bytes.data();
    }

    template<class T, class... Args>
    T& construct(std::byte* address, Args&&... args) {
        static_assert(std::is_object_v<T> && !std::is_array_v<T> && std::is_same_v<T, std::remove_cv_t<T>>, "slots hold unqualified non-array object types");
        static_assert(std::is_nothrow_destructible_v<T>, "slots require noexcept destructors");
        return *::new (static_cast<void*>(address)) T(std::forward<Args>(args)...);
    }

    template<class T, class R, class Context, class... Args>
    requires Recipe<R, T, Context>
    T& construct_with(std::byte* address, Context& context, Args&&... args) {
        T& value = construct<T>(address, std::forward<Args>(args)...);
        try {
            R::Initialize(value, context);
        } catch (...) {
            // 確定後の破棄と同じ手順で、途中までの取得とC++実体を回収する。
            destroy_with<R>(value, context);
            throw;
        }
        return value;
    }

    template<class T>
    void destroy(T& value) noexcept {
        std::destroy_at(std::addressof(value));
    }

    template<class R, class T, class Context>
    requires Recipe<R, T, Context>
    void destroy_with(T& value, Context& context) noexcept {
        R::Finalize(value, context);
        std::destroy_at(std::addressof(value));
    }

    namespace detail {
        // Ledgerの破棄記録に入れる型消去済みの破棄関数。資源ごとの動的確保を行わない。
        using DestroyFunction = void (*)(std::byte* address, void* context) noexcept;

        template<class T>
        void erased_destroy(std::byte* address, void*) noexcept {
            destroy(*std::launder(reinterpret_cast<T*>(address)));
        }

        template<class T, class R, class Context>
        void erased_destroy_with(std::byte* address, void* context) noexcept {
            destroy_with<R>(*std::launder(reinterpret_cast<T*>(address)), *static_cast<Context*>(context));
        }
    } // namespace detail
} // namespace VSL_NAMESPACE::lifetime
