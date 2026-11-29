//
// Created by morimoto_hibiki on 2025/10/21.
//

#include <VSL/vulkan/sampler.hpp>

#include <VSL/vulkan/_pimpls.hpp>
#include <VSL/operation/image_ops.hpp>

VSL_NAMESPACE::Sampler::Sampler(LogicalDeviceAccessor device, VSL_NAMESPACE::SamplingMode sampling, VSL_NAMESPACE::EdgeMode edge) {
    data_ = std::shared_ptr<impl::SamplerImpl>(new impl::SamplerImpl);
    data_->device = device.data_;

    operation::create_sampler(*data_, *device.data_, sampling, edge);
}

VSL_NAMESPACE::impl::SamplerImpl::~SamplerImpl() {
    operation::destroy_sampler(device->device, *this);
}
