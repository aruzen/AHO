#include <VSL/define.hpp>
#include <VSL/window.hpp>
#include <VSL/lifetime/native_window.hpp>
#include <algorithm>
#include <chrono>

#include <VSL/exceptions.hpp>
#include <utility>

#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>

#include <VSL/window_plugin.hpp>

namespace {
    // GLFW の所有スレッドだけがこの一覧を読み書きする。最後の Surface が別スレッドで消えても
    // weak_ptr が期限切れになるだけで、そのスレッドから GLFW を呼ぶ必要はない。
    struct WindowRecord {
        GLFWwindow* handle;
        std::weak_ptr<VSL_NAMESPACE::impl::NativeWindow> lifetime;
    };
    std::vector<WindowRecord> NATIVE_WINDOWS;
    thread_local bool GLFW_OWNER = false;
    thread_local unsigned CALLBACK_DEPTH = 0;

    [[noreturn]] void throw_glfw_error(const char* operation) {
        const char* description = nullptr;
        const int error = glfwGetError(&description);
        throw VSL_NAMESPACE::exceptions::RuntimeException("GLFW",
                                                          std::string(operation) + ": " + (description ? description : "Unknown error") +
                                                              " (error " + std::to_string(error) + ")");
    }
} // namespace

std::vector<std::shared_ptr<VSL_NAMESPACE::PureWindow::WindowData>> VSL_NAMESPACE::PureWindow::WINDOWS;

VSL_NAMESPACE::impl::WindowCallbackScope::WindowCallbackScope() noexcept {
    ++CALLBACK_DEPTH;
}

VSL_NAMESPACE::impl::WindowCallbackScope::~WindowCallbackScope() {
    --CALLBACK_DEPTH;
}

VSL_NAMESPACE::impl::NativeWindow::~NativeWindow() {
    if (closed)
        PureWindow::CollectClosedWindows();
}

std::size_t VSL_NAMESPACE::PureWindow::CollectClosedWindows() noexcept {
    if (!GLFW_OWNER || CALLBACK_DEPTH)
        return 0;
    // 通常のフレームでは全ての native Window が開いているため、弱参照を走査しない。
    if (!NATIVE_WINDOWS.empty() && NATIVE_WINDOWS.size() == WINDOWS.size())
        return 0;
    const auto removed = std::erase_if(NATIVE_WINDOWS, [](const WindowRecord& record) {
        if (!record.lifetime.expired())
            return false;
        glfwDestroyWindow(record.handle);
        return true;
    });
    if (NATIVE_WINDOWS.empty()) {
        GLFW_OWNER = false;
        glfwTerminate();
    }
    return removed;
}

VSL_NAMESPACE::PureWindow::PureWindow(std::string name, int width, int height) {
    data_ = std::make_shared<WindowData>();
    data_->height = height;
    data_->width = width;
    data_->name = std::move(name);

    data_->native = std::make_shared<impl::NativeWindow>();
    if (!GLFW_OWNER) {
        if (glfwInit() != GLFW_TRUE)
            throw_glfw_error("Failed to initialize GLFW");
        GLFW_OWNER = true;
    }
    try {
        glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
        glfwWindowHint(GLFW_RESIZABLE, GLFW_TRUE);
        auto& handle = data_->native->handle;
        handle = glfwCreateWindow(width, height, data_->name.c_str(), nullptr, nullptr);
        if (!handle)
            throw_glfw_error("Failed to create GLFW window");
        data_->window_handle = handle;
        NATIVE_WINDOWS.push_back({handle, data_->native});
        WINDOWS.push_back(data_);
    } catch (...) {
        if (data_->window_handle) {
            if (!NATIVE_WINDOWS.empty() && NATIVE_WINDOWS.back().handle == data_->window_handle)
                NATIVE_WINDOWS.pop_back();
            glfwDestroyWindow(data_->native->handle);
        }
        CollectClosedWindows();
        throw;
    }
    CollectClosedWindows();
}

VSL_NAMESPACE::PureWindow::PureWindow(std::shared_ptr<WindowData> data_) : data_(data_) {}

bool VSL_NAMESPACE::PureWindow::Update() {
    glfwPollEvents();
    bool s = true;
    const std::vector<std::weak_ptr<WindowData>> windows(WINDOWS.begin(), WINDOWS.end());
    for (const auto& candidate : windows) {
        auto p = candidate.lock();
        if (!p || std::ranges::find(WINDOWS, p) == WINDOWS.end())
            continue;
        const std::vector<std::weak_ptr<OnUpdate>> callbacks(p->update.begin(), p->update.end());
        for (const auto& callback : callbacks) {
            if (std::ranges::find(WINDOWS, p) == WINDOWS.end())
                break;
            auto listener = callback.lock();
            if (!listener || std::ranges::find(p->update, listener) == p->update.end())
                continue;
            if (!listener->on_update(PureWindow(p)))
                s = false;
        }
    }
    CollectClosedWindows();
    return s;
}

bool VSL_NAMESPACE::PureWindow::NoCheckUpdate() {
    glfwPollEvents();
    CollectClosedWindows();
    return true;
}

bool VSL_NAMESPACE::PureWindow::close() {
    if (!data_ || !data_->window_handle)
        return false;

    data_->destroy();

    return true;
}

std::string VSL_NAMESPACE::PureWindow::name() {
    return data_->name;
}

VSL_NAMESPACE::PureWindow::operator bool() {
    return data_ && data_->window_handle != nullptr;
}

bool VSL_NAMESPACE::PureWindow::operator==(const PureWindow& o) {
    return data_ == o.data_;
}

bool VSL_NAMESPACE::PureWindow::operator==(const PureWindow::WindowData* o) {
    return data_.get() == o;
}

bool VSL_NAMESPACE::PureWindow::resize(int width, int height) {
    const auto data = data_;
    if (!data || !data->window_handle || width <= 0 || height <= 0)
        return false;
    auto* native = static_cast<GLFWwindow*>(data->window_handle);
    glfwSetWindowSize(native, width, height);
    CollectClosedWindows();
    // Wait for the window manager before callers rebuild framebuffer resources.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (data->window_handle == native) {
        glfwPollEvents();
        CollectClosedWindows();
        if (data->window_handle != native)
            return false;
        int actual_width, actual_height;
        glfwGetWindowSize(native, &actual_width, &actual_height);
        if (actual_width == width && actual_height == height)
            return true;
        if (std::chrono::steady_clock::now() >= deadline)
            return false;
        glfwWaitEventsTimeout(0.01);
        CollectClosedWindows();
    }
    return false;
}

void VSL_NAMESPACE::PureWindow::WindowData::destroy() {
    if (!window_handle)
        return;
    auto retiring = std::move(native);
    window_handle = nullptr;
    if (retiring)
        retiring->closed = true;
    // 登録を先に外し、非表示に伴うイベントやプラグインの破棄から再入しても閉じた状態を見せる。
    auto callbacks = std::exchange(update, {});
    auto registered = std::exchange(plugins, {});
    std::erase_if(WINDOWS, [this](const auto& entry) { return entry.get() == this; });
    if (retiring)
        glfwHideWindow(retiring->handle);
}

VSL_NAMESPACE::Window::Window(std::string name, int width, int height) : PureWindow(name, width, height) {
    add_plugin<VSL_NAMESPACE::window_plugin::QuietClose>();
}

VSL_NAMESPACE::Window::Window(std::shared_ptr<WindowData> data) : PureWindow(data) {
    if (not data->plugins.contains(VSL_NAMESPACE::window_plugin::QuietClose::QUIET_CLOSE_USED_ID))
        add_plugin<VSL_NAMESPACE::window_plugin::QuietClose>();
}
