//
// Created by morimoto_hibiki on 2025/10/21.
//

#include <VSL/vulkan/sampler.hpp>

#include <VSL/vulkan/_pimpls.hpp>
#include <VSL/operation/image_ops.hpp>
#include <VSL/lifetime/direct.hpp>

#include <stdexcept>

VSL_NAMESPACE::Sampler::Sampler(LogicalDeviceAccessor device, VSL_NAMESPACE::SamplingMode sampling, VSL_NAMESPACE::EdgeMode edge) {
    if (!device.data_ || !device.data_->device)
        throw std::invalid_argument("Sampler requires a device");
    // 親Deviceを持つheaderと実体1つを1回の確保で作る。初期化の失敗は同じrecipeで回収する。
    auto placed = lifetime::make_direct<impl::SamplerImpl, operation::SamplerRecipe>(impl::ResourceHeader{device.data_}, impl::SamplerRequest{sampling, edge});
    data_ = impl::SamplerRef(*placed.value, std::move(placed.owner));
}
