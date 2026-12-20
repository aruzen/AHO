#include <VSL/storage/buffer_impl.hpp>

#include <array>
#include <cstddef>
#include <string_view>

namespace {
    // ターゲットの実行やバイト順に依存せず、オブジェクトから寸法を読み出す。
    template<class Impl, std::size_t length>
    consteval auto dimensions(const char (&label)[length]) {
        constexpr std::string_view fields = "[00000000000000000000,00000000000000000000]";
        std::array<char, length + fields.size()> record{};
        for (std::size_t i = 0; i + 1 < length; ++i)
            record[i] = label[i];
        for (std::size_t i = 0; i < fields.size(); ++i)
            record[length - 1 + i] = fields[i];
        const auto write = [&](std::size_t end, std::size_t value) {
            do {
                record[--end] = static_cast<char>('0' + value % 10);
                value /= 10;
            } while (value);
        };
        write(length - 1 + fields.find(','), sizeof(Impl));
        write(length - 1 + fields.find(']'), alignof(Impl));
        return record;
    }
} // namespace

// 外部リンケージで未参照の定数も出力させる。このオブジェクトは製品にはリンクしない。
extern const auto VSL_BUFFER_DIMENSIONS = dimensions<VSL_NAMESPACE::impl::BufferImpl>("VSL_BUFFER");
extern const auto VSL_IMAGE_DIMENSIONS = dimensions<VSL_NAMESPACE::impl::ImageImpl>("VSL_IMAGE");
extern const auto VSL_SAMPLER_DIMENSIONS = dimensions<VSL_NAMESPACE::impl::SamplerImpl>("VSL_SAMPLER");
