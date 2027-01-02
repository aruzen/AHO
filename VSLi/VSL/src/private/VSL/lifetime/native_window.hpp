#pragma once
#include <VSL/define.hpp>

struct GLFWwindow;

namespace VSL_NAMESPACE::impl {
    // WindowData と Surface が共有する。プラグイン、Device、WindowData へは参照を持たない。
    struct NativeWindow {
        GLFWwindow* handle = nullptr;
        bool closed = false;
        ~NativeWindow();
    };

    // GLFW のコールバック中に close しても、native の破棄はイベント処理後に行う。
    struct WindowCallbackScope {
        WindowCallbackScope() noexcept;
        ~WindowCallbackScope();
        WindowCallbackScope(const WindowCallbackScope&) = delete;
        WindowCallbackScope& operator=(const WindowCallbackScope&) = delete;
    };
} // namespace VSL_NAMESPACE::impl
