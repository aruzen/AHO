//
// Created by morimoto_hibiki on 2025/10/21.
//

#include <VSL/vulkan/sampler.hpp>

#include <VSL/vulkan/_pimpls.hpp>
#include <VSL/operation/image_ops.hpp>
#include <VSL/lifetime/resource_placement.hpp>

#include <utility>

VSL_NAMESPACE::Sampler::Sampler(LogicalDeviceAccessor device, VSL_NAMESPACE::SamplingMode sampling, VSL_NAMESPACE::EdgeMode edge) {
    data_ = lifetime::make_resource<operation::SamplerRecipe>(std::move(device.data_), impl::SamplerRequest{sampling, edge});
}
