#include "VulkanInternal.h"

#include <Base/Logger.h>
#include <RHI/ShaderLayout.h>
#include <RHI/ShaderSource.h>
#include <shaderc/shaderc.hpp>
#include <spirv_cross/spirv_cross_c.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <tuple>
#include <type_traits>

NAMESPACE_START

namespace {
struct GraphicsPipelineKey {
    std::uint64_t layoutSignature = 0;
    GraphicsShaderStages stages = 0;
    VkPrimitiveTopology topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    std::uint32_t vertexStride = 0;
    std::vector<std::array<std::uint32_t, 4>> vertexAttributes;
    std::vector<VkFormat> colorFormats;
    VkFormat depthFormat = VK_FORMAT_UNDEFINED;
    VkFormat stencilFormat = VK_FORMAT_UNDEFINED;
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    VkCullModeFlags cullMode = VK_CULL_MODE_NONE;
    VkFrontFace frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    std::uint32_t depthBiasConstant = 0;
    std::uint32_t depthBiasSlope = 0;
    VkBool32 depthTest = VK_FALSE;
    VkBool32 depthWrite = VK_FALSE;
    std::vector<std::array<std::uint32_t, 8>> blends;

    auto fields() const {
        return std::tie(layoutSignature, stages, topology, vertexStride, vertexAttributes, colorFormats, depthFormat,
            stencilFormat, samples, cullMode, frontFace, depthBiasConstant, depthBiasSlope, depthTest, depthWrite, blends);
    }
    bool operator<(const GraphicsPipelineKey& other) const { return fields() < other.fields(); }
};

template<class Handle>
std::uint64_t handleValue(Handle handle) {
    if constexpr (std::is_pointer_v<Handle>) return reinterpret_cast<std::uintptr_t>(handle);
    else return static_cast<std::uint64_t>(handle);
}
} // 匿名命名空间结束

struct VulkanRenderContext::State::Program final : Shader {
    struct Binding {
        VkDescriptorType type;
        VkShaderStageFlagBits stage;
        std::string name;
        std::vector<unsigned char> bytes;
        TextureKind kind = TextureKind::TwoD;
        int slot = 0;
        std::size_t minimumByteSize = 0;
    };

    struct Uniform {
        std::size_t binding;
        std::size_t offset;
        std::size_t size;
    };

    Program(State& context, std::string name) : owner(context), debugName(std::move(name)) {}
    ~Program() override { release(); }

    bool compileAndReplace(const char* vertexSource, const char* fragmentSource, const char* geometrySource) override;
    bool isValid() const override { return vertex && fragment; }
    const ShaderProgramLayout* programLayout() const override { return isValid() ? &reflectedLayout : nullptr; }
    // uniform 值随程序保存，提交绘制时记录当时的值。
    void use() const override {}
    void setInt(const char* name, int value) const override {
        for (auto& binding : bindings) {
            if (binding.type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER && binding.name == name) binding.slot = value;
        }
        setValue(name, &value, sizeof(value));
    }
    void setFloat(const char* name, float value) const override { setValue(name, &value, sizeof(value)); }
    void setVec2(const char* name, const glm::vec2& value) const override { setValue(name, &value[0], 2 * sizeof(float)); }
    void setVec3(const char* name, const glm::vec3& value) const override { setValue(name, &value[0], 3 * sizeof(float)); }
    void setMat4(const char* name, const glm::mat4& value) const override { setValue(name, &value[0][0], 16 * sizeof(float)); }

    void setValue(const char* name, const void* value, std::size_t bytes) const {
        const auto locations = uniforms.equal_range(name);
        for (auto current = locations.first; current != locations.second; ++current) {
            const auto& uniform = current->second;
            if (bytes == uniform.size) std::memcpy(bindings[uniform.binding].bytes.data() + uniform.offset, value, bytes);
        }
    }

    void reflectMembers(spvc_compiler reflection, spvc_type type,
        const std::string& prefix, std::size_t base, ShaderBlockLayout& block);
    void reflect(std::vector<std::uint32_t>& code, VkShaderStageFlagBits stage);
    VkPipeline pipelineFor(const Mesh& geometry, PrimitiveTopology topology);
    void bindResources();
    void release();

    State& owner;
    std::string debugName;
    VkShaderModule vertex = VK_NULL_HANDLE;
    VkShaderModule fragment = VK_NULL_HANDLE;
    VkDescriptorSetLayout descriptorLayout = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    mutable std::vector<Binding> bindings;
    std::multimap<std::string, Uniform> uniforms;
    ShaderProgramLayout reflectedLayout;
    std::map<GraphicsPipelineKey, VkPipeline> pipelines;
    bool cacheDescriptorSets = false;
    std::weak_ptr<const FrameSubmission> descriptorFrame;
    std::map<std::vector<std::array<std::uint64_t, 3>>, VkDescriptorSet> descriptorSets;
};

std::unique_ptr<Shader> VulkanRenderContext::createShader(const std::string& name) {
    return std::unique_ptr<Shader>(new State::Program(*state_, name));
}

void VulkanRenderContext::State::Program::release() {
    const auto logical = owner.device;
    const auto oldVertex = vertex;
    const auto oldFragment = fragment;
    const auto oldDescriptors = descriptorLayout;
    const auto oldLayout = pipelineLayout;
    owner.defer([logical, oldVertex, oldFragment, oldDescriptors, oldLayout, oldPipelines = std::move(pipelines)] {
        for (const auto& pipeline : oldPipelines) vkDestroyPipeline(logical, pipeline.second, nullptr);
        if (oldVertex) vkDestroyShaderModule(logical, oldVertex, nullptr);
        if (oldFragment) vkDestroyShaderModule(logical, oldFragment, nullptr);
        if (oldLayout) vkDestroyPipelineLayout(logical, oldLayout, nullptr);
        if (oldDescriptors) vkDestroyDescriptorSetLayout(logical, oldDescriptors, nullptr);
    });
    vertex = fragment = VK_NULL_HANDLE;
    descriptorLayout = VK_NULL_HANDLE;
    pipelineLayout = VK_NULL_HANDLE;
    pipelines.clear();
}

namespace {
ShaderValueLayout spirvValueLayout(spvc_type type) {
    ShaderScalarType scalar = ShaderScalarType::Unknown;
    switch (spvc_type_get_basetype(type)) {
    case SPVC_BASETYPE_FP32: scalar = ShaderScalarType::Float; break;
    case SPVC_BASETYPE_FP64: scalar = ShaderScalarType::Double; break;
    case SPVC_BASETYPE_INT32: scalar = ShaderScalarType::Int; break;
    case SPVC_BASETYPE_UINT32: scalar = ShaderScalarType::UInt; break;
    case SPVC_BASETYPE_BOOLEAN: scalar = ShaderScalarType::Bool; break;
    default: break;
    }
    return {scalar, spvc_type_get_vector_size(type), spvc_type_get_columns(type)};
}

void requireReflection(spvc_result result, const char* operation) {
    if (result != SPVC_SUCCESS) throw std::runtime_error(operation);
}

class ShaderReflection {
public:
    explicit ShaderReflection(const std::vector<std::uint32_t>& code) {
        spvc_context handle = nullptr;
        requireReflection(spvc_context_create(&handle), "Could not create a SPIR-V reflection context.");
        context_.reset(handle);
        spvc_parsed_ir parsed = nullptr;
        requireReflection(spvc_context_parse_spirv(handle, code.data(), code.size(), &parsed), "Could not parse SPIR-V.");
        requireReflection(spvc_context_create_compiler(handle, SPVC_BACKEND_NONE, parsed, SPVC_CAPTURE_MODE_TAKE_OWNERSHIP,
            &compiler), "Could not reflect SPIR-V.");
        requireReflection(spvc_compiler_create_shader_resources(compiler, &resources_), "Could not reflect shader resources.");
    }

    template<class Action>
    void forResources(spvc_resource_type kind, Action action) const {
        const spvc_reflected_resource* list = nullptr;
        std::size_t count = 0;
        requireReflection(spvc_resources_get_resource_list_for_type(resources_, kind, &list, &count),
            "Could not enumerate shader resources.");
        for (std::size_t index = 0; index < count; ++index) action(list[index]);
    }

    spvc_compiler compiler = nullptr;

private:
    std::unique_ptr<spvc_context_s, decltype(&spvc_context_destroy)> context_{nullptr, spvc_context_destroy};
    spvc_resources resources_ = nullptr;
};

shaderc::CompileOptions vulkanGlslOptions() {
    shaderc::CompileOptions options;
    options.SetTargetEnvironment(shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_3);
    options.SetTargetSpirv(shaderc_spirv_version_1_3);
    return options;
}

std::vector<std::uint32_t> compileGlsl(const shaderc::Compiler& compiler, const shaderc::CompileOptions& options,
    const std::string& source, const std::string& debugName, shaderc_shader_kind kind) {
    const auto compiled = compiler.CompileGlslToSpv(source, kind, debugName.c_str(), options);
    if (compiled.GetCompilationStatus() != shaderc_compilation_status_success) {
        throw std::runtime_error(compiled.GetErrorMessage());
    }
    return {compiled.cbegin(), compiled.cend()};
}

VkShaderModule createShaderModule(VkDevice device, const std::vector<std::uint32_t>& code) {
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    info.codeSize = code.size() * sizeof(std::uint32_t);
    info.pCode = code.data();
    VkShaderModule module = VK_NULL_HANDLE;
    requireVulkan(vkCreateShaderModule(device, &info, nullptr, &module), "Create Vulkan shader module");
    return module;
}
} // 匿名命名空间结束

struct VulkanRenderContext::State::Compute final : ComputePipeline {
    Compute(State& context, ComputePipelineLayout layout) : ComputePipeline(std::move(layout)), owner(context) {}
    ~Compute() override {
        owner.defer([device = owner.device, pipeline = pipeline, layout = pipelineLayout, descriptors = descriptorLayout] {
            if (pipeline) vkDestroyPipeline(device, pipeline, nullptr);
            if (layout) vkDestroyPipelineLayout(device, layout, nullptr);
            if (descriptors) vkDestroyDescriptorSetLayout(device, descriptors, nullptr);
        });
    }

    State& owner;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    VkDescriptorSetLayout descriptorLayout = VK_NULL_HANDLE;
};

namespace {
void validateStorageSpirvFeatures(spvc_compiler compiler) {
    // 存储着色器只接受当前逻辑设备已接入的核心能力。
    const SpvCapability* capabilities = nullptr;
    std::size_t capabilityCount = 0;
    requireReflection(spvc_compiler_get_declared_capabilities(compiler, &capabilities, &capabilityCount),
        "Could not read SPIR-V capabilities.");
    for (std::size_t i = 0; i < capabilityCount; ++i) {
        const auto capability = capabilities[i];
        if (capability != SpvCapabilityShader && capability != SpvCapabilityMatrix && capability != SpvCapabilityImageQuery) {
            throw std::runtime_error("SPIR-V capability is unavailable for Vulkan storage shaders. OpCapability=" + std::to_string(capability));
        }
    }

    const char** extensions = nullptr;
    std::size_t extensionCount = 0;
    requireReflection(spvc_compiler_get_declared_extensions(compiler, &extensions, &extensionCount),
        "Could not read SPIR-V extensions.");
    for (std::size_t i = 0; i < extensionCount; ++i) {
        // StorageBuffer 存储类已并入 Vulkan 1.1，可以接受带此扩展声明的模块。
        if (std::strcmp(extensions[i], "SPV_KHR_storage_buffer_storage_class") != 0) {
            throw std::runtime_error(std::string("SPIR-V extension is unavailable for Vulkan storage shaders. extension=") + extensions[i]);
        }
    }
}

BufferAccess reflectedBufferAccess(spvc_compiler compiler, spvc_variable_id id) {
    const SpvDecoration* decorations = nullptr;
    std::size_t count = 0;
    requireReflection(spvc_compiler_get_buffer_block_decorations(compiler, id, &decorations, &count),
        "Could not read storage block access qualifiers.");
    bool readable = true, writable = true;
    for (std::size_t i = 0; i < count; ++i) {
        if (decorations[i] == SpvDecorationNonReadable) readable = false;
        if (decorations[i] == SpvDecorationNonWritable) writable = false;
    }
    if (readable && writable) return BufferAccess::StorageReadWrite;
    if (readable) return BufferAccess::StorageRead;
    if (writable) return BufferAccess::StorageWrite;
    throw std::runtime_error("Vulkan storage buffer is neither readable nor writable.");
}

std::optional<TextureFormat> reflectedImageFormat(SpvImageFormat format) {
    switch (format) {
    case SpvImageFormatRgba8: return TextureFormat::RGBA8_UNorm;
    case SpvImageFormatRgba16f: return TextureFormat::RGBA16_Float;
    case SpvImageFormatRgba32f: return TextureFormat::RGBA32_Float;
    default: return std::nullopt;
    }
}

TextureAccess reflectedImageAccess(spvc_compiler compiler, spvc_variable_id id) {
    const bool readable = !spvc_compiler_has_decoration(compiler, id, SpvDecorationNonReadable);
    const bool writable = !spvc_compiler_has_decoration(compiler, id, SpvDecorationNonWritable);
    if (readable && writable) return TextureAccess::StorageReadWrite;
    if (readable) return TextureAccess::StorageRead;
    if (writable) return TextureAccess::StorageWrite;
    throw std::runtime_error("Vulkan storage image is neither readable nor writable.");
}

ComputePipelineLayout reflectCompute(const std::vector<std::uint32_t>& code, const ComputePipelineDesc& desc,
    const ComputeCapabilities& capabilities) {
    const ShaderReflection reflection(code);
    const auto compiler = reflection.compiler;
    validateStorageSpirvFeatures(compiler);
    ComputePipelineLayout layout;
    spvc_specialization_constant x{}, y{}, z{};
    spvc_compiler_get_work_group_size_specialization_constants(compiler, &x, &y, &z);
    if (x.id || y.id || z.id) throw std::runtime_error("Vulkan compute workgroup size must be fixed.");
    for (unsigned axis = 0; axis < layout.localSize.size(); ++axis) {
        layout.localSize[axis] = spvc_compiler_get_execution_mode_argument_by_index(compiler, SpvExecutionModeLocalSize, axis);
    }
    if (!validComputeLocalSize(capabilities.workGroups, layout.localSize)) {
        throw std::runtime_error("Vulkan compute workgroup size exceeds the device limit.");
    }

    constexpr spvc_resource_type unsupported[] = {SPVC_RESOURCE_TYPE_UNIFORM_BUFFER,
        SPVC_RESOURCE_TYPE_ATOMIC_COUNTER, SPVC_RESOURCE_TYPE_SUBPASS_INPUT,
        SPVC_RESOURCE_TYPE_PUSH_CONSTANT, SPVC_RESOURCE_TYPE_SEPARATE_IMAGE, SPVC_RESOURCE_TYPE_SEPARATE_SAMPLERS,
        SPVC_RESOURCE_TYPE_ACCELERATION_STRUCTURE, SPVC_RESOURCE_TYPE_SHADER_RECORD_BUFFER};
    for (const auto kind : unsupported) {
        reflection.forResources(kind, [](const auto&) {
            throw std::runtime_error("Vulkan compute encountered an unsupported resource type.");
        });
    }
    reflection.forResources(SPVC_RESOURCE_TYPE_STORAGE_BUFFER, [&](const auto& resource) {
        const auto resourceType = spvc_compiler_get_type_handle(compiler, resource.type_id);
        if (spvc_compiler_get_decoration(compiler, resource.id, SpvDecorationDescriptorSet) != 0 ||
            !spvc_compiler_has_decoration(compiler, resource.id, SpvDecorationBinding) ||
            spvc_type_get_num_array_dimensions(resourceType) != 0) {
            throw std::runtime_error("Vulkan compute requires single storage buffers in descriptor set 0.");
        }
        const auto binding = spvc_compiler_get_decoration(compiler, resource.id, SpvDecorationBinding);
        const auto slot = std::find_if(desc.storageBuffers.begin(), desc.storageBuffers.end(), [binding](const auto& candidate) {
            return candidate.binding == binding;
        });
        if (slot == desc.storageBuffers.end() || slot->access != reflectedBufferAccess(compiler, resource.id) ||
            std::any_of(layout.storageBuffers.begin(), layout.storageBuffers.end(), [binding](const auto& item) {
                return item.slot.binding == binding;
            })) {
            throw std::runtime_error("Vulkan compute storage buffer binding or access does not match the program.");
        }
        const auto blockType = spvc_compiler_get_type_handle(compiler, resource.base_type_id);
        std::size_t bytes = 0;
        // 末尾运行时数组至少要有一个元素，固定长度块沿用反射得到的结构大小。
        requireReflection(spvc_compiler_get_declared_struct_size_runtime_array(compiler, blockType, 1, &bytes),
            "Could not reflect the Vulkan storage buffer minimum size.");
        if (bytes == 0 || bytes > capabilities.maxStorageBufferRange) {
            throw std::runtime_error("Vulkan storage buffer size exceeds the supported range.");
        }
        layout.storageBuffers.push_back({*slot, bytes});
    });
    reflection.forResources(SPVC_RESOURCE_TYPE_STORAGE_IMAGE, [&](const auto& resource) {
        const auto resourceType = spvc_compiler_get_type_handle(compiler, resource.type_id);
        const auto dimension = spvc_type_get_image_dimension(resourceType);
        if (spvc_compiler_get_decoration(compiler, resource.id, SpvDecorationDescriptorSet) != 0 ||
            !spvc_compiler_has_decoration(compiler, resource.id, SpvDecorationBinding) ||
            spvc_type_get_num_array_dimensions(resourceType) || (dimension != SpvDim2D && dimension != SpvDim3D) ||
            spvc_type_get_image_arrayed(resourceType) || spvc_type_get_image_multisampled(resourceType)) {
            throw std::runtime_error("Vulkan compute requires a non-arrayed 2D or 3D storage image in descriptor set 0.");
        }
        const auto kind = dimension == SpvDim3D ? TextureKind::ThreeD : TextureKind::TwoD;
        const auto binding = spvc_compiler_get_decoration(compiler, resource.id, SpvDecorationBinding);
        const auto matches = [binding](const auto& item) { return item.binding == binding; };
        const auto slot = std::find_if(desc.storageImages.begin(), desc.storageImages.end(), matches);
        const auto format = reflectedImageFormat(spvc_type_get_image_storage_format(resourceType));
        if (slot == desc.storageImages.end() || !format || slot->format != *format || slot->kind != kind ||
            slot->access != reflectedImageAccess(compiler, resource.id) ||
            std::any_of(layout.storageImages.begin(), layout.storageImages.end(), matches)) {
            throw std::runtime_error("Vulkan compute storage image binding, dimension, format or access does not match the program.");
        }
        layout.storageImages.push_back(*slot);
    });
    reflection.forResources(SPVC_RESOURCE_TYPE_SAMPLED_IMAGE, [&](const auto& resource) {
        const auto type = spvc_compiler_get_type_handle(compiler, resource.type_id);
        const auto sampledType = spvc_compiler_get_type_handle(compiler, spvc_type_get_image_sampled_type(type));
        if (spvc_compiler_get_decoration(compiler, resource.id, SpvDecorationDescriptorSet) != 0 ||
            !spvc_compiler_has_decoration(compiler, resource.id, SpvDecorationBinding) ||
            spvc_type_get_num_array_dimensions(type) || spvc_type_get_image_dimension(type) != SpvDim2D ||
            spvc_type_get_image_arrayed(type) || spvc_type_get_image_multisampled(type) || spvc_type_get_image_is_depth(type) ||
            !sampledType || spvc_type_get_basetype(sampledType) != SPVC_BASETYPE_FP32)
            throw std::runtime_error("Vulkan compute sampling requires a floating-point sampler2D in descriptor set 0.");
        const auto binding = spvc_compiler_get_decoration(compiler, resource.id, SpvDecorationBinding);
        if (std::find(desc.sampledTextureSlots.begin(), desc.sampledTextureSlots.end(), binding) == desc.sampledTextureSlots.end() ||
            std::find(layout.sampledTextureSlots.begin(), layout.sampledTextureSlots.end(), binding) != layout.sampledTextureSlots.end())
            throw std::runtime_error("Vulkan compute sampled texture binding does not match the program.");
        layout.sampledTextureSlots.push_back(binding);
    });
    if (layout.storageBuffers.size() != desc.storageBuffers.size() || layout.storageImages.size() != desc.storageImages.size() ||
        layout.sampledTextureSlots.size() != desc.sampledTextureSlots.size()) {
        throw std::runtime_error("Vulkan compute resource count does not match the program.");
    }
    return layout;
}
}

std::unique_ptr<ComputePipeline> VulkanRenderContext::createComputePipeline(const ComputePipelineDesc& desc) {
    auto& s = *state_;
    if (!s.compute || desc.source.empty() || !validComputeSlots(*s.compute, desc) ||
        desc.sampledTextureSlots.size() + desc.storageImages.size() + desc.storageBuffers.size() > s.compute->maxResourcesPerStage ||
        std::any_of(desc.storageImages.begin(), desc.storageImages.end(), [&](const auto& image) {
            return !supportsStorageImageFormat(image.format, image.kind);
        })) return {};
    try {
        const shaderc::Compiler compiler;
        const auto code = compileGlsl(compiler, vulkanGlslOptions(), desc.source, desc.debugName, shaderc_compute_shader);
        auto pipeline = std::make_unique<State::Compute>(s, reflectCompute(code, desc, *s.compute));
        std::vector<VkDescriptorSetLayoutBinding> bindings;
        for (const auto& buffer : pipeline->layout().storageBuffers) {
            bindings.push_back({buffer.slot.binding, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr});
        }
        for (const auto& image : pipeline->layout().storageImages) {
            bindings.push_back({image.binding, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr});
        }
        for (auto binding : pipeline->layout().sampledTextureSlots) {
            bindings.push_back({binding, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr});
        }
        VkDescriptorSetLayoutCreateInfo descriptors{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        descriptors.bindingCount = static_cast<std::uint32_t>(bindings.size());
        descriptors.pBindings = bindings.data();
        requireVulkan(vkCreateDescriptorSetLayout(s.device, &descriptors, nullptr, &pipeline->descriptorLayout),
            "Create Vulkan compute descriptor layout");
        VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        layout.setLayoutCount = 1;
        layout.pSetLayouts = &pipeline->descriptorLayout;
        requireVulkan(vkCreatePipelineLayout(s.device, &layout, nullptr, &pipeline->pipelineLayout), "Create Vulkan compute layout");

        struct Module {
            VkDevice device;
            VkShaderModule handle;
            ~Module() { vkDestroyShaderModule(device, handle, nullptr); }
        } module{s.device, createShaderModule(s.device, code)};
        VkComputePipelineCreateInfo create{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        create.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        create.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        create.stage.module = module.handle;
        create.stage.pName = "main";
        create.layout = pipeline->pipelineLayout;
        requireVulkan(vkCreateComputePipelines(s.device, VK_NULL_HANDLE, 1, &create, nullptr, &pipeline->pipeline),
            "Create Vulkan compute pipeline");
        return pipeline;
    } catch (const std::exception& error) {
        Logger::Error("Vulkan compute pipeline creation failed. name=" + desc.debugName + ", reason=" + error.what());
        return {};
    }
}

bool VulkanRenderContext::dispatch(const ComputePipeline& pipeline, const std::vector<ComputeBufferBinding>& buffers,
    const std::array<std::uint32_t, 3>& groupCount) {
    return dispatch(pipeline, buffers, groupCount, {});
}

bool VulkanRenderContext::dispatch(const ComputePipeline& pipeline, const std::vector<ComputeBufferBinding>& buffers,
    const std::array<std::uint32_t, 3>& groupCount, const std::vector<ComputeImageBinding>& images) {
    return dispatch(pipeline, buffers, groupCount, images, {});
}

bool VulkanRenderContext::dispatch(const ComputePipeline& pipeline, const std::vector<ComputeBufferBinding>& buffers,
    const std::array<std::uint32_t, 3>& groupCount, const std::vector<ComputeImageBinding>& images,
    const std::vector<ComputeSampledTextureBinding>& sampledTextures) {
    auto& s = *state_;
    const auto* compute = dynamic_cast<const State::Compute*>(&pipeline);
    if (!s.compute || !compute || &compute->owner != &s || !s.recording || s.rendering ||
        !validComputeDispatch(*s.compute, pipeline.layout(), buffers, groupCount, images, sampledTextures)) return false;

    std::vector<VkDescriptorBufferInfo> bufferInfos;
    bufferInfos.reserve(buffers.size());
    for (const auto& binding : buffers) {
        const auto* buffer = dynamic_cast<const State::BufferResource*>(binding.buffer);
        if (!buffer || &buffer->owner != &s) return false;
        bufferInfos.push_back({buffer->native.buffer, binding.range.offset, binding.range.byteSize});
    }

    std::vector<VkDescriptorImageInfo> imageInfos;
    imageInfos.reserve(images.size() + sampledTextures.size());
    try {
        for (const auto& binding : images) {
            auto* image = dynamic_cast<State::Texture*>(const_cast<Texture2D*>(binding.texture));
            if (!image || &image->owner != &s) return false;
            const auto index = image->subresourceIndex(binding.subresource.mipLevel, binding.subresource.layer);
            const auto& slots = pipeline.layout().storageImages;
            const auto slot = std::find_if(slots.begin(), slots.end(), [&](const auto& item) { return item.binding == binding.binding; });
            if (image->layouts[index] != VK_IMAGE_LAYOUT_GENERAL ||
                (image->storageAccesses[index] != slot->access && image->storageAccesses[index] != TextureAccess::StorageReadWrite &&
                !(overwritesStorage(image->storageAccesses[index]) && writesStorage(slot->access)))) return false;
            const auto view = image->view(binding.subresource.mipLevel, binding.subresource.layer);
            imageInfos.push_back({VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL});
        }
    } catch (const std::exception& error) {
        Logger::Error(std::string("Vulkan storage image view failed. reason=") + error.what());
        return false;
    }

    for (const auto& sample : sampledTextures) {
        const auto* image = dynamic_cast<const State::Texture*>(sample.texture);
        // sampledView 覆盖完整 mip 链，所有子资源的布局必须与本次描述符一致。
        if (!image || &image->owner != &s || !image->sampler || !image->sampledView ||
            std::any_of(image->layouts.begin(), image->layouts.end(), [](VkImageLayout layout) {
                return layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            })) return false;
        const auto& sampler = image->desc().sampler;
        if (sampler.minFilter == TexelFilter::Linear || sampler.magFilter == TexelFilter::Linear || sampler.mipmapMode == MipmapMode::Linear) {
            VkFormatProperties properties{};
            vkGetPhysicalDeviceFormatProperties(s.physical, image->format, &properties);
            if (!(properties.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)) return false;
        }
        imageInfos.push_back({image->sampler, image->sampledView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
    }

    if (!buffers.empty() || !imageInfos.empty()) {
        VkDescriptorSetAllocateInfo allocation{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        allocation.descriptorPool = s.descriptors;
        allocation.descriptorSetCount = 1;
        allocation.pSetLayouts = &compute->descriptorLayout;
        VkDescriptorSet set = VK_NULL_HANDLE;
        const auto result = vkAllocateDescriptorSets(s.device, &allocation, &set);
        if (result != VK_SUCCESS) {
            Logger::Error("Allocate Vulkan compute descriptors failed. VkResult=" + std::to_string(result));
            return false;
        }
        std::vector<VkWriteDescriptorSet> writes;
        writes.reserve(buffers.size() + imageInfos.size());
        for (std::size_t i = 0; i < buffers.size(); ++i) {
            VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            write.dstSet = set;
            write.dstBinding = buffers[i].binding;
            write.descriptorCount = 1;
            write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            write.pBufferInfo = &bufferInfos[i];
            writes.push_back(write);
        }
        for (std::size_t i = 0; i < images.size(); ++i) {
            VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            write.dstSet = set;
            write.dstBinding = images[i].binding;
            write.descriptorCount = 1;
            write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
            write.pImageInfo = &imageInfos[i];
            writes.push_back(write);
        }
        for (std::size_t i = 0; i < sampledTextures.size(); ++i) {
            VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            write.dstSet = set;
            write.dstBinding = sampledTextures[i].binding;
            write.descriptorCount = 1;
            write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            write.pImageInfo = &imageInfos[images.size() + i];
            writes.push_back(write);
        }
        // 描述符集在帧 fence 完成后一起回收，每次派发均有独立的绑定快照。
        vkUpdateDescriptorSets(s.device, static_cast<std::uint32_t>(writes.size()), writes.data(), 0, nullptr);
        vkCmdBindDescriptorSets(s.frame, VK_PIPELINE_BIND_POINT_COMPUTE, compute->pipelineLayout, 0, 1, &set, 0, nullptr);
    }
    vkCmdBindPipeline(s.frame, VK_PIPELINE_BIND_POINT_COMPUTE, compute->pipeline);
    vkCmdDispatch(s.frame, groupCount[0], groupCount[1], groupCount[2]);
    return true;
}

void VulkanRenderContext::State::Program::reflectMembers(spvc_compiler compiler, spvc_type type,
    const std::string& prefix, std::size_t base, ShaderBlockLayout& block) {
    for (std::uint32_t index = 0; index < spvc_type_get_num_member_types(type); ++index) {
        const auto member = spvc_compiler_get_type_handle(compiler, spvc_type_get_member_type(type, index));
        const auto name = prefix + spvc_compiler_get_member_name(compiler, spvc_type_get_base_type_id(type), index);
        unsigned offset = 0;
        requireReflection(spvc_compiler_type_struct_member_offset(compiler, type, index, &offset), "Missing uniform offset.");
        const auto dimensions = spvc_type_get_num_array_dimensions(member);
        if (dimensions > 1 || (dimensions && !spvc_type_array_dimension_is_literal(member, 0))) {
            throw std::runtime_error("Only fixed-size, one-dimensional GLSL uniform arrays are supported.");
        }
        const auto count = dimensions ? spvc_type_get_array_dimension(member, 0) : 1;
        unsigned stride = 0;
        if (dimensions) {
            requireReflection(spvc_compiler_type_struct_member_array_stride(compiler, type, index, &stride),
                "Missing uniform array stride.");
        }
        for (std::uint32_t element = 0; element < count; ++element) {
            const auto elementName = dimensions ? name + "[" + std::to_string(element) + "]" : name;
            const auto elementOffset = base + offset + element * stride;
            if (spvc_type_get_basetype(member) == SPVC_BASETYPE_STRUCT) {
                reflectMembers(compiler, member, elementName + ".", elementOffset, block);
            }
            else {
                const auto value = spirvValueLayout(member);
                unsigned matrixStride = 0;
                if (value.columns > 1) {
                    requireReflection(spvc_compiler_type_struct_member_matrix_stride(compiler, type, index, &matrixStride),
                        "Missing uniform matrix stride.");
                    if (value.columns != 4 || value.components != 4 || matrixStride != 16) {
                        throw std::runtime_error("Unsupported GLSL uniform matrix layout.");
                    }
                }
                const auto size = static_cast<std::size_t>(value.columns) * value.components * sizeof(float);
                if (elementOffset + size > block.byteSize) throw std::runtime_error("Uniform exceeds Vulkan block size.");
                uniforms.emplace(elementName, Uniform{block.binding, elementOffset, size});
                if (element == 0) {
                    const bool rowMajor = spvc_compiler_has_member_decoration(compiler, spvc_type_get_base_type_id(type),
                        index, SpvDecorationRowMajor) != SPVC_FALSE;
                    block.members.push_back({name, value, elementOffset, count, stride, matrixStride, rowMajor});
                }
            }
        }
    }
}

void VulkanRenderContext::State::Program::reflect(std::vector<std::uint32_t>& code, VkShaderStageFlagBits stage) {
    const ShaderReflection reflection(code);
    const auto compiler = reflection.compiler;
    const auto stageMask = shaderStageMask(stage == VK_SHADER_STAGE_VERTEX_BIT ?
        GraphicsShaderStage::Vertex : GraphicsShaderStage::Fragment);
    reflectedLayout.stages |= stageMask;
    const spvc_resource_type unsupported[] = {SPVC_RESOURCE_TYPE_STORAGE_IMAGE,
        SPVC_RESOURCE_TYPE_PUSH_CONSTANT, SPVC_RESOURCE_TYPE_SEPARATE_IMAGE, SPVC_RESOURCE_TYPE_SEPARATE_SAMPLERS};
    for (auto kind : unsupported) {
        reflection.forResources(kind, [](const spvc_reflected_resource&) {
            throw std::runtime_error("Unsupported Vulkan graphics shader resource.");
        });
    }
    if (stage == VK_SHADER_STAGE_VERTEX_BIT) {
        reflection.forResources(SPVC_RESOURCE_TYPE_STAGE_INPUT, [&](const spvc_reflected_resource& input) {
            const auto nativeType = spvc_compiler_get_type_handle(compiler, input.type_id);
            ShaderVertexInputLayout value;
            value.name = input.name;
            value.location = spvc_compiler_get_decoration(compiler, input.id, SpvDecorationLocation);
            value.type = spirvValueLayout(nativeType);
            if (!supportedVertexInput(value.type) ||
                spvc_compiler_get_decoration(compiler, input.id, SpvDecorationComponent) != 0)
                throw std::runtime_error("Vertex input requires whole 32-bit float or uvec4 locations. input=" + value.name);
            value.locationCount = value.type.columns;
            const auto dimensions = spvc_type_get_num_array_dimensions(nativeType);
            for (std::uint32_t dimension = 0; dimension < dimensions; ++dimension) {
                if (!spvc_type_array_dimension_is_literal(nativeType, dimension))
                    throw std::runtime_error("Vulkan vertex input array does not have a fixed length. input=" + value.name);
                const auto count = spvc_type_get_array_dimension(nativeType, dimension);
                if (!count || value.locationCount > owner.vertexLocationLimit / count)
                    throw std::runtime_error("Vulkan vertex input exceeds available locations. input=" + value.name);
                value.arrayDimensions.push_back(count);
                value.locationCount *= count;
            }
            if (value.location >= owner.vertexLocationLimit || value.locationCount > owner.vertexLocationLimit - value.location)
                throw std::runtime_error("Vulkan vertex input exceeds available locations. input=" + value.name);
            reflectedLayout.vertexInputs.push_back(std::move(value));
        });
    }
    const auto remap = [&](const spvc_reflected_resource& resource) {
        unsigned offset = 0;
        if (!spvc_compiler_get_binary_offset_for_decoration(compiler, resource.id, SpvDecorationBinding, &offset)) {
            throw std::runtime_error("A Vulkan shader resource has no SPIR-V binding.");
        }
        code[offset] = static_cast<std::uint32_t>(bindings.size());
        if (spvc_compiler_get_binary_offset_for_decoration(compiler, resource.id, SpvDecorationDescriptorSet, &offset)) code[offset] = 0;
    };
    reflection.forResources(SPVC_RESOURCE_TYPE_STORAGE_BUFFER, [&](const spvc_reflected_resource& resource) {
        if (reflectedLayout.fragmentStorageBuffers.empty()) validateStorageSpirvFeatures(compiler);
        const auto resourceType = spvc_compiler_get_type_handle(compiler, resource.type_id);
        if (stage != VK_SHADER_STAGE_FRAGMENT_BIT || !owner.compute ||
            reflectedLayout.fragmentStorageBuffers.size() >= owner.compute->maxStorageBuffersPerStage ||
            spvc_compiler_get_decoration(compiler, resource.id, SpvDecorationDescriptorSet) != 0 ||
            spvc_type_get_num_array_dimensions(resourceType) != 0 ||
            reflectedBufferAccess(compiler, resource.id) != BufferAccess::StorageRead)
            throw std::runtime_error("Vulkan graphics storage requires single readonly fragment buffers in set 0.");
        const auto slot = spvc_compiler_get_decoration(compiler, resource.id, SpvDecorationBinding);
        if (slot >= owner.compute->maxStorageBufferBindings ||
            std::any_of(reflectedLayout.fragmentStorageBuffers.begin(), reflectedLayout.fragmentStorageBuffers.end(),
                [slot](const auto& existing) { return existing.binding == slot; }))
            throw std::runtime_error("Vulkan fragment storage binding exceeds the limit or is duplicated.");
        const auto blockType = spvc_compiler_get_type_handle(compiler, resource.base_type_id);
        std::size_t bytes = 0;
        requireReflection(spvc_compiler_get_declared_struct_size_runtime_array(compiler, blockType, 1, &bytes),
            "Could not reflect the Vulkan fragment storage minimum size.");
        if (!bytes || bytes > owner.compute->maxStorageBufferRange)
            throw std::runtime_error("Vulkan fragment storage block exceeds the supported range.");
        remap(resource);
        Binding binding;
        binding.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        binding.stage = stage;
        binding.slot = static_cast<int>(slot);
        binding.minimumByteSize = bytes;
        const char* name = spvc_compiler_get_name(compiler, resource.base_type_id);
        reflectedLayout.fragmentStorageBuffers.push_back({name && *name ? name : resource.name, slot, bytes});
        bindings.push_back(std::move(binding));
    });
    reflection.forResources(SPVC_RESOURCE_TYPE_UNIFORM_BUFFER, [&](const spvc_reflected_resource& resource) {
        remap(resource);
        const auto type = spvc_compiler_get_type_handle(compiler, resource.base_type_id);
        std::size_t bytes = 0;
        requireReflection(spvc_compiler_get_declared_struct_size(compiler, type, &bytes), "Missing uniform block size.");
        if (!bytes || bytes > owner.uniformRange) throw std::runtime_error("Vulkan uniform block exceeds the device limit.");
        Binding binding;
        binding.type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        binding.stage = stage;
        binding.bytes.resize(bytes);
        bindings.push_back(std::move(binding));
        const char* name = spvc_compiler_get_name(compiler, resource.base_type_id);
        ShaderBlockLayout block;
        block.name = name && *name ? name : resource.name;
        block.scope = shaderParameterScope(block.name);
        block.stages = stageMask;
        const spvc_buffer_range* activeRanges = nullptr;
        std::size_t activeCount = 0;
        requireReflection(spvc_compiler_get_active_buffer_ranges(compiler, resource.id, &activeRanges, &activeCount),
            "Could not reflect active uniform block members.");
        if (activeCount) block.activeStages = stageMask;
        block.binding = static_cast<std::uint32_t>(bindings.size() - 1);
        block.byteSize = bytes;
        block.namedParameters = true;
        reflectMembers(compiler, type, "", 0, block);
        reflectedLayout.blocks.push_back(std::move(block));
    });
    reflection.forResources(SPVC_RESOURCE_TYPE_SAMPLED_IMAGE, [&](const spvc_reflected_resource& resource) {
        remap(resource);
        const auto type = spvc_compiler_get_type_handle(compiler, resource.type_id);
        const auto dim = spvc_type_get_image_dimension(type);
        if (spvc_type_get_num_array_dimensions(type) || spvc_type_get_image_arrayed(type) ||
            spvc_type_get_image_multisampled(type) || (dim != SpvDim2D && dim != SpvDim3D && dim != SpvDimCube)) {
            throw std::runtime_error("Vulkan shader sampled image must be a 2D, 3D or cube texture.");
        }
        Binding binding;
        binding.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        binding.stage = stage;
        binding.name = resource.name;
        binding.kind = dim == SpvDimCube ? TextureKind::Cube : dim == SpvDim3D ? TextureKind::ThreeD : TextureKind::TwoD;
        if (binding.kind == TextureKind::ThreeD) {
            const auto sampledType = spvc_compiler_get_type_handle(compiler, spvc_type_get_image_sampled_type(type));
            if (!sampledType || spvc_type_get_basetype(sampledType) != SPVC_BASETYPE_FP32)
                throw std::runtime_error("Vulkan 3D samplers must read floating-point values.");
        }
        reflectedLayout.samplers.push_back({binding.name, binding.kind, stageMask, {static_cast<std::int32_t>(bindings.size())}});
        bindings.push_back(std::move(binding));
    });
}

bool VulkanRenderContext::State::Program::compileAndReplace(const char* sourceVertex, const char* sourceFragment,
    const char* geometrySource) {
    if (!sourceVertex || !sourceFragment || (geometrySource && *geometrySource)) {
        Logger::Error("Vulkan program requires a vertex and fragment stage. name=" + debugName);
        return false;
    }
    try {
        shaderc::Compiler compiler;
        auto options = vulkanGlslOptions();
        // 将引擎已有的 GLSL 具名参数转换为统一缓冲块和描述符。
        options.SetVulkanRulesRelaxed(true);
        options.SetAutoBindUniforms(true);
        options.SetAutoMapLocations(true);
        std::string vertexText(sourceVertex);
        const auto end = glsl_source::versionDirectiveEnd(vertexText);
        if (end == std::string::npos) throw std::runtime_error("Engine GLSL shaders must declare a language version.");
        const bool followsLineEnding = vertexText[end - 1] == '\n' || vertexText[end - 1] == '\r';
        const auto nextLine = 1 + glsl_source::countLineBreaks(std::string_view(vertexText).substr(0, end));
        std::string wrapper = followsLineEnding ? "" : "\n";
        wrapper += "#define main engineVertexMain\n#line " + std::to_string(nextLine) + "\n";
        vertexText.insert(end, wrapper);
        vertexText += "\n#undef main\nvoid main() { engineVertexMain(); gl_Position.z = (gl_Position.z + gl_Position.w) * 0.5; }\n";
        auto vert = compileGlsl(compiler, options, vertexText, debugName, shaderc_vertex_shader);
        auto frag = compileGlsl(compiler, options, sourceFragment, debugName, shaderc_fragment_shader);
        Program replacement(owner, debugName);
        replacement.reflect(vert, VK_SHADER_STAGE_VERTEX_BIT);
        replacement.reflect(frag, VK_SHADER_STAGE_FRAGMENT_BIT);
        if (!validVulkanStageResources(replacement.reflectedLayout, GraphicsShaderStage::Vertex, owner.stageResourceLimit) ||
            !validVulkanStageResources(replacement.reflectedLayout, GraphicsShaderStage::Fragment, owner.stageResourceLimit))
            throw std::runtime_error("Vulkan graphics shader stage exceeds the device resource limit.");
        finalizeShaderProgramLayout(replacement.reflectedLayout);
        const auto uniformBindings = std::count_if(replacement.bindings.begin(), replacement.bindings.end(),
            [](const auto& binding) { return binding.type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER; });
        // 超过设备的动态 UBO 预算时仍使用普通 UBO 和每次绘制的描述符。
        replacement.cacheDescriptorSets = static_cast<std::size_t>(uniformBindings) <= owner.dynamicUniformBindingLimit;
        if (replacement.cacheDescriptorSets) {
            for (auto& binding : replacement.bindings) {
                if (binding.type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER) binding.type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
            }
        }
        replacement.vertex = createShaderModule(owner.device, vert);
        replacement.fragment = createShaderModule(owner.device, frag);
        std::vector<VkDescriptorSetLayoutBinding> descriptions;
        for (std::uint32_t index = 0; index < replacement.bindings.size(); ++index) {
            const auto& binding = replacement.bindings[index];
            descriptions.push_back({index, binding.type, 1, static_cast<VkShaderStageFlags>(binding.stage), nullptr});
        }
        VkDescriptorSetLayoutCreateInfo descriptors{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        descriptors.bindingCount = static_cast<std::uint32_t>(descriptions.size());
        descriptors.pBindings = descriptions.data();
        requireVulkan(vkCreateDescriptorSetLayout(owner.device, &descriptors, nullptr, &replacement.descriptorLayout),
            "Create Vulkan shader descriptor layout");
        VkPipelineLayoutCreateInfo pipeline{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pipeline.setLayoutCount = 1;
        pipeline.pSetLayouts = &replacement.descriptorLayout;
        requireVulkan(vkCreatePipelineLayout(owner.device, &pipeline, nullptr, &replacement.pipelineLayout),
            "Create Vulkan shader pipeline layout");
        std::swap(vertex, replacement.vertex);
        std::swap(fragment, replacement.fragment);
        std::swap(descriptorLayout, replacement.descriptorLayout);
        std::swap(pipelineLayout, replacement.pipelineLayout);
        bindings.swap(replacement.bindings);
        uniforms.swap(replacement.uniforms);
        std::swap(reflectedLayout, replacement.reflectedLayout);
        pipelines.swap(replacement.pipelines);
        std::swap(cacheDescriptorSets, replacement.cacheDescriptorSets);
        descriptorSets.clear();
        descriptorFrame.reset();
        markProgramPublished();
        Logger::Info("Vulkan shader program ready. name=" + debugName);
        return true;
    }
    catch (const std::exception& error) {
        Logger::Error("Vulkan shader compilation failed. name=" + debugName + ", reason=" + error.what());
        return false;
    }
}

void VulkanRenderContext::State::Program::bindResources() {
    if (bindings.empty()) return;
    if (cacheDescriptorSets && descriptorFrame.lock() != owner.frameSubmission) {
        descriptorSets.clear();
        descriptorFrame = owner.frameSubmission;
    }
    struct DescriptorBinding {
        VkDescriptorBufferInfo buffer{};
        VkDescriptorImageInfo image{};
    };
    std::vector<DescriptorBinding> resources(bindings.size());
    std::vector<std::uint32_t> uniformOffsets;
    std::vector<std::array<std::uint64_t, 3>> resourceDescriptors;
    static_assert(State::uniformCapacity <= (std::numeric_limits<std::uint32_t>::max)());
    // 只有所有绑定都可发布时才提交分配游标，失败的绘制可以安全重试。
    auto uniformAllocator = owner.uniformAllocator;
    for (std::uint32_t index = 0; index < bindings.size(); ++index) {
        const auto& binding = bindings[index];
        if (binding.type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) {
            const auto slot = static_cast<std::uint32_t>(binding.slot);
            const auto input = std::find_if(owner.fragmentStorage.begin(), owner.fragmentStorage.end(), [slot](const auto& item) {
                return item.binding == slot;
            });
            if (input == owner.fragmentStorage.end() || input->range.byteSize < binding.minimumByteSize)
                throw std::logic_error("Vulkan draw missing a required fragment storage buffer range. binding=" + std::to_string(slot));
            const auto& buffer = static_cast<const BufferResource&>(*input->buffer);
            resources[index].buffer = {buffer.native.buffer, input->range.offset, input->range.byteSize};
            if (cacheDescriptorSets) resourceDescriptors.push_back({handleValue(buffer.native.buffer), input->range.offset, input->range.byteSize});
        }
        else if (binding.type != VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) {
            const auto size = binding.bytes.size();
            const auto offset = uniformAllocator.allocate(size, static_cast<std::size_t>(owner.uniformAlignment),
                static_cast<std::size_t>(owner.uniformCapacity));
            if (!offset) throw std::runtime_error("Vulkan frame uniform storage exhausted.");
            std::memcpy(owner.mappedUniforms + *offset, binding.bytes.data(), size);
            const bool dynamic = binding.type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
            resources[index].buffer = {owner.uniforms.buffer, dynamic ? 0 : *offset, size};
            if (dynamic) uniformOffsets.push_back(static_cast<std::uint32_t>(*offset));
        }
        else {
            const auto& slots = owner.textureSlots(binding.kind);
            const auto inRange = binding.slot >= 0 && static_cast<std::size_t>(binding.slot) < slots.size();
            const auto* image = inRange ? slots[binding.slot] : nullptr;
            if (!image || image->desc().kind != binding.kind) {
                if (binding.kind == TextureKind::ThreeD)
                    throw std::logic_error("Vulkan draw missing the required 3D texture. sampler=" + binding.name);
                image = static_cast<const Texture*>(binding.kind == TextureKind::Cube ? owner.cubeFallback.get() : owner.fallback.get());
            }
            if (std::any_of(image->layouts.begin(), image->layouts.end(), [](VkImageLayout layout) {
                return layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            })) {
                throw std::logic_error("Missing Vulkan shader-read transition. texture=" + image->desc().debugName);
            }
            resources[index].image = {image->sampler, image->sampledView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            if (cacheDescriptorSets) resourceDescriptors.push_back({handleValue(image->sampler), handleValue(image->sampledView), 0});
        }
    }
    VkDescriptorSet set = VK_NULL_HANDLE;
    const auto cached = cacheDescriptorSets ? descriptorSets.find(resourceDescriptors) : descriptorSets.end();
    if (cached != descriptorSets.end()) {
        set = cached->second;
        ++owner.graphicsDescriptorStats.reused;
    } else {
        std::vector<VkWriteDescriptorSet> writes;
        writes.reserve(bindings.size());
        for (std::uint32_t index = 0; index < bindings.size(); ++index) {
            VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            write.dstBinding = index;
            write.descriptorCount = 1;
            write.descriptorType = bindings[index].type;
            if (write.descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) write.pImageInfo = &resources[index].image;
            else write.pBufferInfo = &resources[index].buffer;
            writes.push_back(write);
        }
        VkDescriptorSetAllocateInfo allocation{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        allocation.descriptorPool = owner.descriptors;
        allocation.descriptorSetCount = 1;
        allocation.pSetLayouts = &descriptorLayout;
        requireVulkan(vkAllocateDescriptorSets(owner.device, &allocation, &set), "Allocate Vulkan draw descriptors");
        for (auto& write : writes) write.dstSet = set;
        vkUpdateDescriptorSets(owner.device, static_cast<std::uint32_t>(writes.size()), writes.data(), 0, nullptr);
        if (cacheDescriptorSets) descriptorSets.emplace(std::move(resourceDescriptors), set);
        ++owner.graphicsDescriptorStats.created;
    }
    // 描述符公布后保持不变。逐物参数通过按绑定号排列的动态偏移选择。
    vkCmdBindDescriptorSets(owner.frame, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 0, 1, &set,
        static_cast<std::uint32_t>(uniformOffsets.size()), uniformOffsets.data());
    owner.uniformAllocator = uniformAllocator;
}

namespace {
VkBlendFactor blendFactor(BlendFactor value) {
    static const VkBlendFactor factors[] = {
        VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_SRC_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,
        VK_BLEND_FACTOR_DST_COLOR, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, VK_BLEND_FACTOR_SRC_ALPHA,
        VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_DST_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA,
        VK_BLEND_FACTOR_CONSTANT_COLOR, VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR, VK_BLEND_FACTOR_CONSTANT_ALPHA,
        VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA, VK_BLEND_FACTOR_SRC_ALPHA_SATURATE, VK_BLEND_FACTOR_SRC1_COLOR,
        VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR, VK_BLEND_FACTOR_SRC1_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA
    };
    return factors[static_cast<std::size_t>(value)];
}

VkBlendOp blendOp(BlendOp value) {
    static const VkBlendOp ops[] = {VK_BLEND_OP_ADD, VK_BLEND_OP_SUBTRACT, VK_BLEND_OP_REVERSE_SUBTRACT,
        VK_BLEND_OP_MIN, VK_BLEND_OP_MAX};
    return ops[static_cast<std::size_t>(value)];
}

bool usesBlendFactors(BlendOp operation) {
    return operation != BlendOp::Min && operation != BlendOp::Max;
}

std::uint32_t bits(float value) {
    std::uint32_t result;
    std::memcpy(&result, &value, sizeof(result));
    return result;
}
} // 匿名命名空间结束

VkPipeline VulkanRenderContext::State::Program::pipelineFor(const Mesh& mesh, PrimitiveTopology topology) {
    const auto& extent = *owner.active;
    if (!validVulkanStageResources(reflectedLayout, GraphicsShaderStage::Fragment, owner.stageResourceLimit, extent.colorFormats.size()))
        throw std::runtime_error("Vulkan fragment resources and color attachments exceed the device limit.");
    const auto& layout = mesh.desc.layout;
    if (!compatibleVertexInputs(reflectedLayout, layout))
        throw std::invalid_argument("Vulkan vertex layout does not match the active shader inputs.");
    const auto& raster = owner.pipeline.rasterizationState;
    const auto& depth = owner.depth;
    VkPipelineShaderStageCreateInfo stages[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vertex;
    stages[0].pName = "main";
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fragment;
    stages[1].pName = "main";
    VkVertexInputBindingDescription binding[] = {
        {0, static_cast<std::uint32_t>(layout.strideBytes), VK_VERTEX_INPUT_RATE_VERTEX},
        {1, 0, VK_VERTEX_INPUT_RATE_VERTEX}
    };
    std::vector<VkVertexInputAttributeDescription> attributes;
    for (const auto& input : reflectedLayout.vertexInputs) {
        // 浮点矩阵按列占用位置，数组的每个元素重复同一组位置。
        for (std::uint32_t slot = 0; slot < input.locationCount; ++slot) {
            const auto location = input.location + slot;
            const auto found = std::find_if(layout.attributes.begin(), layout.attributes.end(),
                [location](const VertexAttribute& attr) { return attr.location == location; });
            if (found == layout.attributes.end()) {
                // 缺失的整数输入已在布局校验时拒绝。浮点输入沿用零步长的默认向量。
                attributes.push_back({location, 1, attributeFormat(VertexFormat::Float32, input.type.components), 0});
            } else {
                attributes.push_back({location, 0, attributeFormat(found->format, found->components),
                    static_cast<std::uint32_t>(found->offsetBytes)});
            }
        }
    }
    if (std::none_of(attributes.begin(), attributes.end(), [](const auto& attribute) { return attribute.binding == 0; }))
        binding[0].stride = 0;
    VkPipelineVertexInputStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    input.vertexBindingDescriptionCount = 2;
    input.pVertexBindingDescriptions = binding;
    input.vertexAttributeDescriptionCount = static_cast<std::uint32_t>(attributes.size());
    input.pVertexAttributeDescriptions = attributes.data();
    VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = topology == PrimitiveTopology::Lines ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport.viewportCount = viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rasterizer{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rasterizer.lineWidth = 1.0f;
    rasterizer.cullMode = raster.cullMode == CullMode::Back ? VK_CULL_MODE_BACK_BIT :
        (raster.cullMode == CullMode::Front ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_NONE);
    const bool ccw = raster.frontFaceDir == FrontFaceDir::CCW;
    rasterizer.frontFace = ccw == owner.presenting ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;
    rasterizer.depthBiasEnable = raster.depthBiasConstant != 0.0f || raster.depthBiasSlope != 0.0f;
    rasterizer.depthBiasConstantFactor = raster.depthBiasConstant;
    rasterizer.depthBiasSlopeFactor = raster.depthBiasSlope;
    VkPipelineMultisampleStateCreateInfo samples{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    samples.rasterizationSamples = extent.samples;
    VkPipelineDepthStencilStateCreateInfo depthState{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    depthState.depthTestEnable = depth.depthTest && extent.depth;
    depthState.depthWriteEnable = depthState.depthTestEnable && depth.depthWrite;
    depthState.depthCompareOp = VK_COMPARE_OP_LESS;
    std::vector<VkPipelineColorBlendAttachmentState> blends(extent.colorFormats.size());
    for (auto& color : blends) {
        color.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    }
    for (const auto& color : raster.blendState.attachmentsBlendState) {
        if (color.attachment >= blends.size()) continue;
        auto& target = blends[color.attachment];
        const auto& source = color.blendState;
        const auto writeMask = color.writeColor ? target.colorWriteMask : VkColorComponentFlags{};
        target = {};
        target.colorWriteMask = writeMask;
        if (!source.enabled) continue;
        target.blendEnable = VK_TRUE;
        target.colorBlendOp = blendOp(source.colorOp);
        target.alphaBlendOp = blendOp(source.alphaOp);
        if (usesBlendFactors(source.colorOp)) {
            target.srcColorBlendFactor = blendFactor(source.srcColor);
            target.dstColorBlendFactor = blendFactor(source.destColor);
        }
        if (usesBlendFactors(source.alphaOp)) {
            target.srcAlphaBlendFactor = blendFactor(source.srcAlpha);
            target.dstAlphaBlendFactor = blendFactor(source.destAlpha);
        }
    }

    // 从实际提交给 Vulkan 的状态构造键。未绑定的附件、未使用的顶点属性和关闭混合时的因子不会分裂缓存。
    GraphicsPipelineKey key;
    key.layoutSignature = reflectedLayout.signature;
    key.stages = reflectedLayout.stages;
    key.topology = assembly.topology;
    key.vertexStride = binding[0].stride;
    for (const auto& attribute : attributes) key.vertexAttributes.push_back(
        {attribute.location, attribute.binding, static_cast<std::uint32_t>(attribute.format), attribute.offset});
    key.colorFormats = extent.colorFormats;
    key.depthFormat = extent.depthFormat;
    key.stencilFormat = extent.stencilFormat;
    key.samples = samples.rasterizationSamples;
    key.cullMode = rasterizer.cullMode;
    key.frontFace = rasterizer.frontFace;
    key.depthBiasConstant = rasterizer.depthBiasConstantFactor == 0.f ? 0 : bits(rasterizer.depthBiasConstantFactor);
    key.depthBiasSlope = rasterizer.depthBiasSlopeFactor == 0.f ? 0 : bits(rasterizer.depthBiasSlopeFactor);
    key.depthTest = depthState.depthTestEnable;
    key.depthWrite = depthState.depthWriteEnable;
    for (const auto& blend : blends) key.blends.push_back({blend.blendEnable, static_cast<std::uint32_t>(blend.srcColorBlendFactor),
        static_cast<std::uint32_t>(blend.dstColorBlendFactor), static_cast<std::uint32_t>(blend.colorBlendOp),
        static_cast<std::uint32_t>(blend.srcAlphaBlendFactor), static_cast<std::uint32_t>(blend.dstAlphaBlendFactor),
        static_cast<std::uint32_t>(blend.alphaBlendOp), blend.colorWriteMask});
    const auto cached = pipelines.find(key);
    if (cached != pipelines.end()) {
        ++owner.graphicsPipelineStats.reused;
        return cached->second;
    }
    VkPipelineColorBlendStateCreateInfo color{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    color.attachmentCount = static_cast<std::uint32_t>(blends.size());
    color.pAttachments = blends.data();
    const VkDynamicState states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = states;
    VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    rendering.colorAttachmentCount = color.attachmentCount;
    rendering.pColorAttachmentFormats = extent.colorFormats.data();
    rendering.depthAttachmentFormat = extent.depthFormat;
    rendering.stencilAttachmentFormat = extent.stencilFormat;
    VkGraphicsPipelineCreateInfo create{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    create.pNext = &rendering;
    create.stageCount = 2;
    create.pStages = stages;
    create.pVertexInputState = &input;
    create.pInputAssemblyState = &assembly;
    create.pViewportState = &viewport;
    create.pRasterizationState = &rasterizer;
    create.pMultisampleState = &samples;
    create.pDepthStencilState = &depthState;
    create.pColorBlendState = &color;
    create.pDynamicState = &dynamic;
    create.layout = pipelineLayout;
    VkPipeline pipeline = VK_NULL_HANDLE;
    requireVulkan(vkCreateGraphicsPipelines(owner.device, VK_NULL_HANDLE, 1, &create, nullptr, &pipeline), "Create Vulkan graphics pipeline");
    pipelines.emplace(std::move(key), pipeline);
    ++owner.graphicsPipelineStats.created;
    return pipeline;
}

void VulkanRenderContext::draw(const Geometry& geometry, std::uint32_t first, std::uint32_t count,
    PrimitiveTopology topology) {
    submitDraw(geometry, first, count, topology, false);
}

void VulkanRenderContext::drawIndexed(const Geometry& geometry, std::uint32_t first, std::uint32_t count,
    PrimitiveTopology topology) {
    submitDraw(geometry, first, count, topology, true);
}

bool VulkanRenderContext::drawIndirect(const Geometry& geometry, const Buffer& commands, std::size_t offset,
    PrimitiveTopology topology) {
    auto& s = *state_;
    const auto* buffer = dynamic_cast<const State::BufferResource*>(&commands);
    if (!s.rendering || !buffer || &buffer->owner != &s || !validIndirectDrawBuffer(commands, offset)) return false;
    try {
        submitDraw(geometry, 0, 0, topology, false, buffer->native.buffer, offset);
        return true;
    } catch (const std::exception& error) {
        Logger::Error(std::string("Vulkan indirect draw failed. reason=") + error.what());
        return false;
    }
}

void VulkanRenderContext::submitDraw(const Geometry& resource, std::uint32_t first, std::uint32_t count,
    PrimitiveTopology topology, bool indexed, VkBuffer indirect, VkDeviceSize offset) {
    auto& s = *state_;
    const auto* mesh = dynamic_cast<const State::Mesh*>(&resource);
    auto* program = dynamic_cast<State::Program*>(s.pipeline.shader);
    if (!s.rendering || !mesh || &mesh->owner != &s || !program || &program->owner != &s || !program->isValid()) {
        throw std::runtime_error("Vulkan draw requires geometry, a program, and an active compatible render pass.");
    }
    const auto limit = indexed ? mesh->desc.indexCount : mesh->desc.vertexCount;
    if (first > limit || count > limit - first || (indexed && !mesh->indices)) {
        throw std::out_of_range("Vulkan draw range exceeds uploaded geometry.");
    }

    const auto nativePipeline = program->pipelineFor(*mesh, topology);
    vkCmdBindPipeline(s.frame, VK_PIPELINE_BIND_POINT_GRAPHICS, nativePipeline);
    program->bindResources();
    const VkDeviceSize offsets[] = {0, 0};
    const VkBuffer buffers[] = {mesh->vertices.buffer, s.defaultVertexAttribute.buffer};
    vkCmdBindVertexBuffers(s.frame, 0, 2, buffers, offsets);
    if (indexed) {
        const auto type = mesh->desc.indexType == IndexType::UInt16 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
        vkCmdBindIndexBuffer(s.frame, mesh->indices->native.buffer, 0, type);
        vkCmdDrawIndexed(s.frame, count, 1, first, 0, 0);
    }
    else if (indirect) {
        static_assert(sizeof(DrawIndirectCommand) == sizeof(VkDrawIndirectCommand));
        vkCmdDrawIndirect(s.frame, indirect, offset, 1, sizeof(VkDrawIndirectCommand));
    } else {
        vkCmdDraw(s.frame, count, 1, first, 0);
    }
}

NAMESPACE_END
