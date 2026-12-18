#include <VSL/storage/buffer_impl.hpp>

#include <array>
#include <cstddef>
#include <string_view>

namespace {
    // ターゲットの実行やバイト順に依存せず、オブジェクトから寸法を読み出す。
    consteval auto buffer_dimensions() {
        auto record = std::to_array("VSL_BUFFER[00000000000000000000,00000000000000000000]");
        const auto write = [&](std::size_t end, std::size_t value) {
            do {
                record[--end] = static_cast<char>('0' + value % 10);
                value /= 10;
            } while (value);
        };
        using Buffer = VSL_NAMESPACE::impl::BufferImpl;
        const std::string_view fields(record.data());
        write(fields.find(','), sizeof(Buffer));
        write(fields.find(']'), alignof(Buffer));
        return record;
    }
} // namespace

// 外部リンケージで未参照の定数も出力させる。このオブジェクトは製品にはリンクしない。
extern const auto VSL_BUFFER_DIMENSIONS = buffer_dimensions();
