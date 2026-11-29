#include <VSL/lifetime/direct.hpp>
#include <VSL/operation/shader_ops.hpp>
#include <VSL/define.hpp>
#include <VSL/vulkan/_pimpls.hpp>

#include <VSL/exceptions.hpp>

#include <VSL/vulkan/shader.hpp>

#include <fstream>
#include <cstdint>
#include <limits>
#include <vector>
#include <memory>
#include <source_location>
#include <utility>

namespace {
    void validate_shader_code(std::span<const std::uint32_t> code);
    VSL_NAMESPACE::impl::ShaderRef make_shader_module(VSL_NAMESPACE::LogicalDeviceAccessor device,
                                                                        std::vector<std::uint32_t> code, std::string name, VSL_NAMESPACE::ShaderType type);

    void validate_shader_code(std::span<const std::uint32_t> code) {
        if (code.size() < 5 || code.front() != 0x07230203 || code.size() > std::numeric_limits<std::size_t>::max() / sizeof(std::uint32_t))
            throw VSL_NAMESPACE::exceptions::RuntimeException("Shader", "Invalid SPIR-V header or word count");
    }

    VSL_NAMESPACE::impl::ShaderRef make_shader_module(VSL_NAMESPACE::LogicalDeviceAccessor device,
                                                                        std::vector<std::uint32_t> code, std::string name, VSL_NAMESPACE::ShaderType type) {
        validate_shader_code(code);
        if (!device.data_)
            throw VSL_NAMESPACE::exceptions::RuntimeException("Shader", "A logical device is required");
        if (name.empty() || name.find('\0') != std::string::npos)
            throw VSL_NAMESPACE::exceptions::RuntimeException("Shader", "Shader entry point must be a nonempty name without null bytes");
        if (!device.data_->device)
            throw VSL_NAMESPACE::exceptions::RuntimeException("Shader", "A logical device is required");
        VSL_NAMESPACE::impl::ShaderRequest request{std::move(code), std::move(name), static_cast<vk::ShaderStageFlagBits>(type)};
        // 親Deviceを持つheaderと実体1つを1回の確保で作る。初期化の失敗は同じrecipeで回収する。
        auto placed = VSL_NAMESPACE::lifetime::make_direct<VSL_NAMESPACE::impl::ShaderImpl, VSL_NAMESPACE::operation::ShaderRecipe>(
            VSL_NAMESPACE::impl::ResourceHeader{device.data_}, std::move(request));
        return VSL_NAMESPACE::impl::ShaderRef(*placed.value, std::move(placed.owner));
    }

    std::vector<std::uint32_t> read_shader_code(const std::filesystem::path& path) {
        std::ifstream file(path, std::ios::ate | std::ios::binary);
        if (!file.is_open())
            throw VSL_NAMESPACE::exceptions::RuntimeException("file", "failed to open file: " + path.string());
        const auto byte_count = static_cast<std::streamoff>(file.tellg());
        constexpr std::size_t header_bytes = 5 * sizeof(std::uint32_t);
        if (byte_count < static_cast<std::streamoff>(header_bytes) || byte_count % sizeof(std::uint32_t) != 0 ||
            static_cast<std::uintmax_t>(byte_count) > std::numeric_limits<std::size_t>::max() ||
            static_cast<std::uintmax_t>(byte_count) > std::numeric_limits<std::streamsize>::max())
            throw VSL_NAMESPACE::exceptions::RuntimeException("file", "invalid shader byte size: " + path.string());
        std::vector<std::uint32_t> code(static_cast<std::size_t>(byte_count) / sizeof(std::uint32_t));
        file.seekg(0);
        if (!file.read(reinterpret_cast<char*>(code.data()), static_cast<std::streamsize>(byte_count)))
            throw VSL_NAMESPACE::exceptions::RuntimeException("file", "failed to read shader file: " + path.string());
        return code;
    }
} // namespace

template<VSL_NAMESPACE::ShaderType type>
VSL_NAMESPACE::Shader<type>::Shader(VSL_NAMESPACE::LogicalDeviceAccessor device, std::filesystem::path path)
    : Shader(device, path, "main") {}

template<VSL_NAMESPACE::ShaderType type>
VSL_NAMESPACE::Shader<type>::Shader(VSL_NAMESPACE::LogicalDeviceAccessor device, std::filesystem::path path, std::string name)
    : ShaderAccessor{make_shader_module(device, read_shader_code(path), std::move(name), type)} {}

template<VSL_NAMESPACE::ShaderType type>
VSL_NAMESPACE::Shader<type>::Shader(VSL_NAMESPACE::LogicalDeviceAccessor device, std::span<const std::uint32_t> code, std::string name) {
    validate_shader_code(code);
    data_ = make_shader_module(device, std::vector<std::uint32_t>(code.begin(), code.end()), std::move(name), type);
}

template<VSL_NAMESPACE::ShaderType type>
std::string VSL_NAMESPACE::Shader<type>::name() const {
    return data_->name;
}

template struct VSL_NAMESPACE::Shader<VSL_NAMESPACE::ShaderType::ERROR_>;
template struct VSL_NAMESPACE::Shader<VSL_NAMESPACE::ShaderType::VERTEX>;
template struct VSL_NAMESPACE::Shader<VSL_NAMESPACE::ShaderType::TESSELLATION_CONTROL>;
template struct VSL_NAMESPACE::Shader<VSL_NAMESPACE::ShaderType::TESSELLATION_EVALUATION>;
template struct VSL_NAMESPACE::Shader<VSL_NAMESPACE::ShaderType::GEOMETRY>;
template struct VSL_NAMESPACE::Shader<VSL_NAMESPACE::ShaderType::FRAGMENT>;
template struct VSL_NAMESPACE::Shader<VSL_NAMESPACE::ShaderType::COMPUTE>;
template struct VSL_NAMESPACE::Shader<VSL_NAMESPACE::ShaderType::ALL_GRAPHICS>;
template struct VSL_NAMESPACE::Shader<VSL_NAMESPACE::ShaderType::RAYGEN>;
template struct VSL_NAMESPACE::Shader<VSL_NAMESPACE::ShaderType::ANY_HIT>;
template struct VSL_NAMESPACE::Shader<VSL_NAMESPACE::ShaderType::CLOSEST_HIT>;
template struct VSL_NAMESPACE::Shader<VSL_NAMESPACE::ShaderType::MISS>;
template struct VSL_NAMESPACE::Shader<VSL_NAMESPACE::ShaderType::INTERSECTION>;
template struct VSL_NAMESPACE::Shader<VSL_NAMESPACE::ShaderType::CALLABLE>;
template struct VSL_NAMESPACE::Shader<VSL_NAMESPACE::ShaderType::TASK>;
template struct VSL_NAMESPACE::Shader<VSL_NAMESPACE::ShaderType::MESH>;
// template struct vsl::Shader<VSL_NAMESPACE::ShaderType::All>;
