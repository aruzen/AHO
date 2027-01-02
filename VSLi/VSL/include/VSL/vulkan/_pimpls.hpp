#pragma once
#include "../define.hpp"
#include "buffer_and_image_accessor.hpp"
#include "command.hpp"
#include "resource_use.hpp"
#include "sampler.hpp"

#include <compare>
#include <span>

#ifdef _MSC_VER
#define VK_USE_PLATFORM_WIN32_KHR
#elif defined(__APPLE_CC__)
#define VK_USE_PLATFORM_MACOS_MVK
#endif
#define GLFW_INCLUDE_VULKAN

#include <GLFW/glfw3.h>
#pragma warning(push)
#include <compare>
#define VULKAN_HPP_HAS_SPACESHIP_OPERATOR
#define VULKAN_HPP_NO_STRUCT_CONSTRUCTORS
#include <vulkan/vulkan.hpp>
#pragma warning(pop)

#include <optional>
#include <memory>
#include <map>
#include <any>
#include <mutex>
#include <set>

namespace VSL_NAMESPACE {
    namespace graphic_resource {
        struct ManagerInterface;
    }
    struct RenderPassDescription;
} // namespace VSL_NAMESPACE

namespace VSL_NAMESPACE::impl {
    struct VulkanImplAccessor {
        vk::Instance instance;
        vk::DebugUtilsMessengerEXT debug_messenger;

        virtual ~VulkanImplAccessor() {};
    };

    template<bool v>
    struct VulkanImpl : public VulkanImplAccessor {
        virtual ~VulkanImpl() override;
    };

    struct PhysicalDeviceImpl {
        std::shared_ptr<VulkanImplAccessor> vulkan;

        vk::PhysicalDevice device;
        std::optional<vk::PhysicalDeviceProperties> props;
        std::optional<vk::PhysicalDeviceFeatures> features;
        std::optional<vk::PhysicalDeviceMemoryProperties> mem_props;

        void make_props();
        void make_mem_props();
    };

    struct PhysicalDevicesImpl {
        std::shared_ptr<VulkanImplAccessor> vulkan;

        std::vector<vk::PhysicalDevice> devices = {};
    };

    struct NativeWindow;
    struct SurfaceImpl {
        std::shared_ptr<VulkanImplAccessor> vulkan;

        vk::SurfaceKHR surface;
        std::shared_ptr<NativeWindow> window;

        ~SurfaceImpl();
    };

    // 同じ所有単位に複数の set があっても、依存の更新・解除は binding ごとに行う。
    class OwnershipGraph {
    public:
        using Owner = std::weak_ptr<void>;
        void replace(const Owner& source, const void* key, std::vector<Owner> targets);
        void remove(const Owner& source, const void* key) noexcept;

    private:
        struct Edges {
            const void* key;
            std::vector<Owner> targets;
        };
        std::mutex _mutex;
        std::multimap<Owner, Edges, std::owner_less<>> _edges;
        void erase(const Owner& source, const void* key) noexcept;
    };

    struct WsiUse;
    struct LogicalDeviceImpl {
        std::shared_ptr<PhysicalDeviceImpl> parent_device;

        uint32_t graphics_family = 0, present_family = 0;
        vk::Device device;

        // 所有者を失う時点で使用の終了を確認できなかった送信。Workごと保持し、完了の観測で回収する。
        // Workの侵入リストで、追加時に確保しない。各WorkがDeviceを保持するため、回収まで破棄されない。
        std::mutex unresolved_mutex;
        std::shared_ptr<SubmissionWork> unresolved_submissions;
        std::shared_ptr<WsiUse> unresolved_wsi;
        OwnershipGraph descriptor_owners;

        ~LogicalDeviceImpl();
    };

    // command poolの実体。親Deviceは所有単位のheaderが保持し、native資源の破棄はrecipeが行う。
    struct CommandPoolImpl {
        vk::CommandPool command_pool;
    };

    // Completionが観測する送信の結果。Workをweakに参照し、native fenceや資源を延命しない。
    struct SubmissionImpl {
        Completion::Status status = Completion::Status::PENDING;
        std::weak_ptr<SubmissionWork> work;
        // CompletionObservationが要求した場合だけ作成し、結果の破棄後も終了状態を残す。
        std::shared_ptr<Completion::Status> observed_status;
        ~SubmissionImpl();
    };

    // GPUがWorkの実体を使い得るか。使用の終了を確認できない間はcommand bufferとfenceを再利用しない。
    enum class SubmissionUse {
        RECORDING,     // 送信前。
        NOT_SUBMITTED, // 取消、またはqueueへ投入されなかった。
        IN_FLIGHT,     // 投入済み。fenceで完了を確認する。
        IDLE,          // fenceのsignalで完了した。
        LOST,          // device lostで使用を終えた。GPU完了とは区別し、結果は取消にする。
        UNKNOWN        // 投入の成否が不明。確認できるまで保持を続ける。
    };

    // 送信が使用する実体をGPU完了まで保持する。
    // Phase・記録中のcontext・command ringの送信済みslotが所有し、結果をstrongに参照する。
    // ringの破棄までに使用の終了を確認できない場合は、DeviceのunresolvedがWorkごと所有する。
    struct SubmissionWork {
        std::shared_ptr<SubmissionImpl> result = std::make_shared<SubmissionImpl>();
        std::shared_ptr<LogicalDeviceImpl> device;
        std::shared_ptr<vk::UniqueFence> owned_fence;
        FenceRef external_fence;
        vk::Fence fence;
        SubmissionUse use = SubmissionUse::RECORDING;
        SemaphoreUse wait_semaphore, signal_semaphore;
        // Completion::retain()とCommandBuffer::retain()の保持。Workの破棄まで残す。
        std::vector<std::shared_ptr<void>> resources;
        // 使用の終了を確定した時点で回収する保持。control block単位で一度だけ登録する。
        std::vector<std::shared_ptr<void>> completion_resources;
        // ringの破棄時に引き取ったnative command bufferとpool。使用の終了を確認した後、Workの破棄で解放する。
        CommandPoolRef command_pool;
        vk::CommandBuffer command_buffer;
        // Deviceのunresolvedへの登録。
        bool unresolved = false;
        std::shared_ptr<SubmissionWork> unresolved_next;

        SubmissionWork() = default;
        // 破棄時に使用の終了を確認できない場合、状態を新しいWorkへ移してDeviceへ預ける。
        SubmissionWork(SubmissionWork&&) = default;
        ~SubmissionWork();
    };

    struct CommandBufferImpl {
        CommandPoolRef command_pool;

        std::uint32_t current_buffer_idx;

        std::vector<vk::CommandBuffer> command_buffers;
        // 送信済みslot。前の送信の使用終了を確認するまで置き換えない。
        std::vector<std::shared_ptr<SubmissionWork>> submissions;
        // 記録中のcontext。
        std::shared_ptr<SubmissionWork> recording_submission;
        std::optional<std::uint32_t> acquired_image_index;
        WeakResourceRef<SwapchainImpl> acquired_swapchain;
        bool recording = false;
        // Phaseが記録しているslot。recordingの間だけ有効。
        std::uint32_t recording_slot = 0;

        ~CommandBufferImpl();
    };

    struct CommandManagerImpl {
        std::shared_ptr<LogicalDeviceImpl> device;

        CommandPoolRef command_pool;
        std::shared_ptr<CommandBufferImpl> command_buffer;

        vk::Queue graphics_queue, present_queue;
    };

    // swapchainの実体。親Deviceは所有単位のheaderが保持し、native資源の破棄はrecipeが行う。
    // 作成元のSurfaceはDevice以外の親で、強い参照で保持する。
    struct SwapchainImpl {
        std::shared_ptr<SurfaceImpl> surface;

        vk::SurfaceFormatKHR surface_format;
        vk::PresentModeKHR present_mode;
        vk::Extent2D extent;
        uint32_t image_count;
        vk::SurfaceTransformFlagBitsKHR pre_transform;

        vk::SwapchainKHR swap_chain;
        std::vector<vk::Image> swap_chain_images;
        vk::Format swap_chain_image_format;
        vk::Extent2D swap_chain_extent;
        std::vector<vk::UniqueSemaphore> presentation_semaphores;
        std::shared_ptr<WsiUse> wsi;
    };

    struct CreateInfo {
        std::vector<vk::PipelineShaderStageCreateInfo> shader_stages;
        std::vector<ShaderRef> shaders;
        std::vector<BindingLayoutRef> binding_layouts;
        vk::PipelineDynamicStateCreateInfo dynamic_state;
        vk::PipelineLayoutCreateInfo pipeline_layout;
        vk::PipelineVertexInputStateCreateInfo vertex_input;
        vk::PipelineInputAssemblyStateCreateInfo input_assembly;
        std::vector<vk::Viewport> viewports;
        std::vector<vk::Rect2D> scissors;
        vk::PipelineRasterizationStateCreateInfo rasterization;
        vk::PipelineMultisampleStateCreateInfo multisample;
        vk::PipelineColorBlendStateCreateInfo color_blend;

        std::optional<vk::PipelineDepthStencilStateCreateInfo> depth_stencil;

        vk::PipelineViewportStateCreateInfo viewport;

        std::vector<vk::DynamicState> enabled_dynamic_states;
        std::map<std::string, std::any> pool;
    };

    // pipeline layoutの実体。親Deviceは所有単位のheaderが保持する。
    // stageが編集した作成情報から、init_finishがnative layoutを作り直す。native資源の破棄はrecipeが行う。
    struct PipelineLayoutImpl {
        vk::PipelineLayout pipeline_layout;
        std::shared_ptr<CreateInfo> info;
    };

    // shader moduleの生成要求。検査済みのSPIR-V、entry point名、stageを持つ。
    struct ShaderRequest {
        std::vector<std::uint32_t> code;
        std::string name;
        vk::ShaderStageFlagBits stage = vk::ShaderStageFlagBits::eVertex;
    };

    // shader moduleの実体。親Deviceは所有単位のheaderが保持し、native資源の破棄はrecipeが行う。
    // stageの作成情報はnameを指すため、実体は構築した位置から移動しない。
    struct ShaderImpl {
        explicit ShaderImpl(ShaderRequest request) noexcept : name(std::move(request.name)), code(std::move(request.code)) {
            shader_stage_create_info.stage = request.stage;
        }
        ShaderImpl(const ShaderImpl&) = delete;
        ShaderImpl& operator=(const ShaderImpl&) = delete;

        std::string name;
        std::vector<std::uint32_t> code;
        vk::ShaderModule shader_module;
        vk::PipelineShaderStageCreateInfo shader_stage_create_info;
    };

    // render passの実体。親Deviceは所有単位のheaderが保持し、native資源の破棄はrecipeが行う。
    struct RenderPassImpl {
        explicit RenderPassImpl(std::shared_ptr<const RenderPassDescription> description) noexcept : description(std::move(description)) {}
        RenderPassImpl(const RenderPassImpl&) = delete;
        RenderPassImpl& operator=(const RenderPassImpl&) = delete;

        vk::RenderPass render_pass;
        std::shared_ptr<const RenderPassDescription> description;
    };

    // pipelineの実体。親Deviceは所有単位のheaderが保持し、native資源の破棄はrecipeが行う。
    // 使用するlayoutは別の所有単位で、強い参照で保持する。
    struct PipelineImpl {
        PipelineLayoutRef layout;

        vk::Pipeline pipeline;
        vk::PipelineBindPoint bind_point = vk::PipelineBindPoint::eGraphics;
    };

    struct ImageImpl;

    // framebufferの実体。親Deviceは所有単位のheaderが保持し、native資源の破棄はrecipeが行う。
    struct FrameBufferImpl {
        SwapchainRef swapchain;

        std::vector<vk::Framebuffer> swap_chain_framebuffers;
        RenderPassRef render_pass;
        std::vector<std::vector<ImageRef>> attachments;
        vk::Extent2D extent;
        std::uint32_t layers = 1;
    };

    struct SynchroManagerImpl;
    // semaphoreの実体。親Deviceは所有単位のheaderが保持し、native資源の破棄はrecipeが行う。
    struct SemaphoreImpl {
        explicit SemaphoreImpl(size_t count = 0) : semaphores(count) {}
        std::weak_ptr<SynchroManagerImpl> manager;

        std::vector<vk::Semaphore> semaphores;
        // 一括破棄なので、全 slot・全送信の予約が外れるまで破棄を拒否する。
        size_t reservations = 0;
        std::shared_ptr<WsiUse> wsi;
    };

    // fenceの実体。親Deviceは所有単位のheaderが保持し、native資源の破棄はrecipeが行う。
    struct FenceImpl {
        std::weak_ptr<SynchroManagerImpl> manager;

        std::vector<vk::Fence> fences;
        // fenceの再利用前に結果を保存するための追跡。送信を延命しない。
        std::vector<std::weak_ptr<SubmissionWork>> submissions;
    };

    struct SynchroManagerImpl {
        std::shared_ptr<LogicalDeviceImpl> device;

        std::map<std::string, SemaphoreRef> semaphores;
        std::map<std::string, FenceRef> fences;

        ~SynchroManagerImpl();
    };

    // 所有単位の共通header。所有単位内の全実体が使う親Deviceを保持し、実体の破棄が終わるまで生存する。
    // 単独配置では実体1つ、arenaでは同じDeviceの複数の実体で共有する。管理表は持たない。
    struct ResourceHeader {
        std::shared_ptr<LogicalDeviceImpl> device;

        LogicalDeviceImpl& context() const noexcept { return *device; }
    };

    // Bufferの生成要求。単独配置とarenaのslotが同じ値から実体を構築する。
    struct BufferRequest {
        size_t size = 0;
        MemoryType usage = MemoryType::NONE;
        MemoryProperty properties = MemoryProperty::NONE;
        SharingMode sharing = SharingMode::EXCLUSIVE;
    };

    // descriptor set layoutの実体。親Deviceは所有単位のheaderが保持し、native資源の破棄はrecipeが行う。
    struct ResourceBindingLayoutImpl {
        explicit ResourceBindingLayoutImpl(std::vector<vk::DescriptorSetLayoutBinding> bindings) noexcept : layout_bindings(std::move(bindings)) {}
        ResourceBindingLayoutImpl(const ResourceBindingLayoutImpl&) = delete;
        ResourceBindingLayoutImpl& operator=(const ResourceBindingLayoutImpl&) = delete;

        std::vector<vk::DescriptorSetLayoutBinding> layout_bindings;
        vk::DescriptorSetLayout layout;
    };

    struct GraphicResourceManagerIdentity {
        graphic_resource::ManagerInterface* manager = nullptr;
    };

    struct GraphicResourcePoolImpl;
    struct GraphicResourceManagerImpl {
        std::shared_ptr<LogicalDeviceImpl> device;

        std::vector<std::shared_ptr<GraphicResourcePoolImpl>> pools;

        ~GraphicResourceManagerImpl();
    };

    struct GraphicResourceImpl;
    struct GraphicResourcePoolImpl {
        std::weak_ptr<GraphicResourceManagerIdentity> manager;
        std::shared_ptr<LogicalDeviceImpl> device;

        vk::DescriptorPool descriptor_pool;
        std::vector<std::weak_ptr<GraphicResourceImpl>> resources;

        GraphicResourcePoolImpl(std::shared_ptr<LogicalDeviceImpl> parent, std::span<const vk::DescriptorPoolSize> sizes);
        GraphicResourcePoolImpl(const GraphicResourcePoolImpl&) = delete;
        GraphicResourcePoolImpl& operator=(const GraphicResourcePoolImpl&) = delete;
        bool allocate(std::span<const std::shared_ptr<GraphicResourceImpl>> sets);
        void require_idle() const;
        void invalidate() noexcept;
        ~GraphicResourcePoolImpl();
    };

    struct GraphicResourceImpl {
        // 同居する親は先に構築された slot を借用する。単独配置だけが親を所有する。
        GraphicResourcePoolImpl* pool;
        ResourceBindingLayoutImpl* layout;
        std::shared_ptr<GraphicResourcePoolImpl> pool_owner;
        std::shared_ptr<ResourceHeader> layout_owner;

        vk::DescriptorSet descriptor_set;
        ResourceUseGroup use;

        // 配列要素の所有と使用状態は同じ更新で公開する。set 自身への強参照は保存しない。
        GraphicResourceImpl(GraphicResourcePoolImpl& parent, ResourceBindingLayoutImpl& schema);
        GraphicResourceImpl(GraphicResourcePoolImpl& parent, ResourceBindingLayoutImpl& schema, const std::shared_ptr<void>& arena);
        GraphicResourceImpl(const GraphicResourceImpl&) = delete;
        GraphicResourceImpl& operator=(const GraphicResourceImpl&) = delete;
        static std::shared_ptr<GraphicResourceImpl> Create(std::shared_ptr<GraphicResourcePoolImpl> parent, BindingLayoutRef schema);
        void write(vk::WriteDescriptorSet write, std::vector<DescriptorElement> elements);
        void require_complete() const;
        void invalidate() noexcept;

        ~GraphicResourceImpl();
    };

    // 通常Imageの生成要求。単独配置とarenaのslotが同じ値から実体を構築する。
    struct ImageRequest {
        ImageType usage = ImageType::NONE;
        MemoryProperty properties = MemoryProperty::NONE;
        ImageLayout layout = ImageLayout::UNDEFINED;
        std::uint32_t width = 0, height = 0, count = 1;
        vk::Format format = vk::Format::eUndefined;
        SampleCount samples = SampleCount::ONE;
    };

    // swapchainから借用するImage。native Imageは親Swapchainが所有し、実体はviewだけを作る。
    struct SwapchainImageRequest {
        vk::Image image;
        SwapchainRef swapchain;
        ImageType usage = ImageType::NONE;
        std::uint32_t width = 0, height = 0;
        vk::Format format = vk::Format::eUndefined;
    };

    // Imageの実体。親Deviceは所有単位のheaderが保持し、native資源の破棄はrecipeが行う。
    // swapchain由来の実体はnative Imageを借用するため、借用元のSwapchainを保持する。
    struct ImageImpl {
        explicit ImageImpl(const ImageRequest& request) noexcept
            : usage(request.usage), samples(request.samples), width(request.width), height(request.height), count(request.count),
              format(request.format), properties(request.properties), layout(request.layout) {}
        explicit ImageImpl(SwapchainImageRequest request) noexcept
            : image(request.image), swapchain(std::move(request.swapchain)), usage(request.usage), width(request.width), height(request.height), count(1),
              format(request.format) {}
        ImageImpl(const ImageImpl&) = delete;
        ImageImpl& operator=(const ImageImpl&) = delete;

        vk::Image image;
        SwapchainRef swapchain;
        ImageType usage = ImageType::NONE;
        SampleCount samples = SampleCount::ONE;
        vk::ImageView view;
        vk::DeviceMemory memory;
        std::uint32_t width, height, count;
        vk::Format format;
        // 初期化で使う要求値。swapchain由来の実体では使わない。
        MemoryProperty properties = MemoryProperty::NONE;
        ImageLayout layout = ImageLayout::UNDEFINED;
    };

    struct SamplerRequest {
        SamplingMode sampling = SamplingMode::LINEAR;
        EdgeMode edge = EdgeMode::CLAMP_TO_BORDER;
    };

    // Samplerの実体。親Deviceは所有単位のheaderが保持し、native資源の破棄はrecipeが行う。
    struct SamplerImpl {
        explicit SamplerImpl(const SamplerRequest& request) noexcept : sampling(request.sampling), edge(request.edge) {}
        SamplerImpl(const SamplerImpl&) = delete;
        SamplerImpl& operator=(const SamplerImpl&) = delete;

        vk::Sampler sampler;
        SamplingMode sampling;
        EdgeMode edge;
    };

    namespace pipeline_layout {
        struct ShaderGroupImpl {
            std::string name;
            std::vector<ShaderRef> shaders;
        };

    } // namespace pipeline_layout

    namespace helper {
        struct QueueFamilyIndices {
            std::optional<uint32_t> graphics_family;
            std::optional<uint32_t> present_family;

            bool is_complete();
        };

        std::uint32_t find_memory_type(VSL_NAMESPACE::impl::LogicalDeviceImpl& device,
                                       std::uint32_t type_filter,
                                       vk::MemoryPropertyFlags properties);
        QueueFamilyIndices find_queue_families(vk::PhysicalDevice device, vk::SurfaceKHR surface);
        void destroy_debug_utils_messenger_ext(vk::Instance& instance, vk::DebugUtilsMessengerEXT& debug_messenger, const VkAllocationCallbacks* p_allocator);
    } // namespace helper
} // namespace VSL_NAMESPACE::impl
