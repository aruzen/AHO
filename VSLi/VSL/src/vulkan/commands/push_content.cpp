//
// Created by morimoto_hibiki on 2025/10/17.
//

#include <VSL/vulkan/commands/push_content.hpp>
#include <VSL/vulkan/_pimpls.hpp>
#include "../submission.hpp"
#include <VSL/operation/pipeline_ops.hpp>

void VSL_NAMESPACE::command::PushConstant::invoke(VSL_NAMESPACE::CommandPool pool, VSL_NAMESPACE::CommandBuffer buffer, VSL_NAMESPACE::CommandManager manager) {
    impl::retain_until_completion(buffer, layout.data_.owner());
    operation::push_constants(*layout.data_, buffer.data_->command_buffers[buffer.get_current_buffer_idx()],
                              static_cast<vk::ShaderStageFlagBits>(target_type), offset, size, value);
}
