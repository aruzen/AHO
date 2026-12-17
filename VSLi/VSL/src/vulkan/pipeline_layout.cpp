#include <VSL/lifetime/direct.hpp>
#include <VSL/operation/pipeline_ops.hpp>
#include <VSL/vulkan/pipeline_layout.hpp>
#include <VSL/vulkan/_pimpls.hpp>
#include <stdexcept>
#include <utility>

namespace {
    // 親Deviceを持つheaderと実体1つを1回の確保で作る。native layoutはinit_finishが作る。
    VSL_NAMESPACE::impl::PipelineLayoutRef make_layout(std::shared_ptr<VSL_NAMESPACE::impl::LogicalDeviceImpl> device) {
        auto placed = VSL_NAMESPACE::lifetime::make_direct<VSL_NAMESPACE::impl::PipelineLayoutImpl, VSL_NAMESPACE::operation::PipelineLayoutRecipe>(
            VSL_NAMESPACE::impl::ResourceHeader{std::move(device)});
        return VSL_NAMESPACE::impl::PipelineLayoutRef(*placed.value, std::move(placed.owner));
    }
} // namespace

void VSL_NAMESPACE::PipelineLayoutEditAccessor::init_start(LogicalDeviceAccessor device) {
    if (!device.data_)
        throw std::invalid_argument("PipelineLayout requires a device");
    data_ = make_layout(device.data_);
    data_->info = std::make_shared<impl::CreateInfo>();
}

void VSL_NAMESPACE::PipelineLayoutEditAccessor::init_finish() {
    operation::rebuild_pipeline_layout(*data_, data_.owner()->device->device);
}

VSL_NAMESPACE::PipelineLayout::PipelineLayout(impl::PipelineLayoutRef data)
    : PipelineLayoutEditAccessor{{std::move(data)}} {}

VSL_NAMESPACE::PipelineLayout VSL_NAMESPACE::PipelineLayout::clone_state() const {
    if (!data_ || !data_->info)
        throw std::logic_error("PipelineLayout has been consumed");
    auto data = make_layout(data_.owner()->device);
    data->info = std::make_shared<impl::CreateInfo>(*data_->info);
    return PipelineLayout(std::move(data));
}

VSL_NAMESPACE::PipelineLayout VSL_NAMESPACE::PipelineLayout::copy() const {
    auto result = clone_state();
    result.init_finish();
    return result;
}

VSL_NAMESPACE::FrozenPipelineLayout VSL_NAMESPACE::PipelineLayout::freeze() && {
    if (!data_ || !data_->info)
        throw std::logic_error("PipelineLayout has been consumed");
    // 編集用の別名が残る場合も、構築済みの状態を共有編集させない。
    if (data_.owner().use_count() != 1) {
        auto snapshot = copy();
        data_ = {};
        return FrozenPipelineLayout(std::move(snapshot.data_));
    }
    return FrozenPipelineLayout(std::exchange(data_, {}));
}
