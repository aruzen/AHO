#include <AHO/engine/standard_engine.hpp>
#include <AHO/render_context.hpp>
#include <AHO/window.hpp>
#include <VSL/vulkan/buffer.hpp>
#include <VSL/vulkan/commands/copy_buffer.hpp>
#include <VSL/vulkan/phase.hpp>
#ifdef AHO_CONSUMER_STATIC_LAYOUT
#include <VSL/utils/typed_static_buffers.hpp>
#endif
#include <algorithm>
#include <array>
#include <cstddef>
#include <iostream>
#include <stdexcept>

namespace {
    constexpr auto USAGE = vsl::MemoryType::TRANSFER_SOURCE | vsl::MemoryType::TRANSFER_DESTINATION;
    constexpr auto PROPERTIES = vsl::MemoryProperty::HOST_VISIBLE;
    constexpr size_t SIZE = 16;
    using HostBuffer = vsl::Buffer<USAGE, PROPERTIES>;

    // 例外で巻き戻るときだけ同じ window を基底の close で論理的に閉じる。成功時は main が AHO の close を呼ぶ。
    struct WindowGuard {
        vsl::PureWindow window;
        ~WindowGuard();
    };

    std::array<std::byte, SIZE> make_pattern();
    void copy_and_compare(vsl::CommandManager manager, const vsl::LogicalDeviceAccessor& device);

    WindowGuard::~WindowGuard() {
        try {
            window.vsl::PureWindow::close();
        } catch (...) {
        }
    }

    std::array<std::byte, SIZE> make_pattern() {
        std::array<std::byte, SIZE> result{};
        for (size_t i = 0; i < SIZE; ++i)
            result[i] = std::byte(0x30 + i * 7);
        return result;
    }

    void copy_and_compare(vsl::CommandManager manager, const vsl::LogicalDeviceAccessor& device) {
        const auto expected = make_pattern();
        HostBuffer source(device, SIZE), destination(device, SIZE);
        source.data().write(expected);
        auto mapping = destination.data();
        mapping.write(std::array<std::byte, SIZE>{});
        auto phase = manager.start_phase<vsl::ComputePhase>();
#ifdef AHO_CONSUMER_STATIC_LAYOUT
        {
            // 固定配置では2つの CPU 側 Impl を1ブロックへ連続配置する。Vulkan のデバイスメモリは Buffer ごとに確保される。
            constexpr vsl::impl::BufferRequest request{.size = SIZE, .usage = USAGE, .properties = PROPERTIES};
            auto refs = vsl::typed::StaticBufferPlacement::Place(device, std::array{request, request});
            const vsl::BufferAccessor first(refs[0]), second(refs[1]);
            // 通常の Buffer と同じ CopyBuffer が固定配置の Buffer を受け取り、送信済みの Work がブロックを保持する。
            phase << vsl::command::CopyBuffer(&source, &first, SIZE)
                  << vsl::command::CopyBuffer(&first, &second, SIZE)
                  << vsl::command::CopyBuffer(&second, &destination, SIZE, 0, 0, true);
        }
#else
        phase << vsl::command::CopyBuffer(&source, &destination, SIZE, 0, 0, true);
#endif
        const auto completion = phase.completion();
        if (phase.submit() != vsl::ComputePhase::SubmitResult::SUCCESS || !completion.wait())
            throw std::runtime_error("GPU buffer copy did not complete");
        if (!std::ranges::equal(mapping.read(SIZE), expected))
            throw std::runtime_error("GPU buffer copy produced different bytes");
    }
} // namespace

int main() {
    try {
        aho::StandardEngine engine("Installed VSL buffer copy");
        auto window = engine.get_window();
        WindowGuard guard{window};
        {
            const auto context = window.render_context();
            // Window の描画用 slot と分け、同じ Device とキューで独立した command pool を使う。
            copy_and_compare(context.commands().independent(), context.device());
        }
        // wait_idle の失敗は下の catch へ伝える。
        window.close();
        std::cout << "Installed GPU buffer copy verified\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
