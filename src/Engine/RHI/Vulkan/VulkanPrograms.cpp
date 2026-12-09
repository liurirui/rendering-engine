#include "VulkanInternal.h"

#include <Base/Logger.h>
#include <shaderc/shaderc.hpp>
#include <spirv_cross/spirv_cross_c.h>
#include <algorithm>
#include <cstring>
#include <stdexcept>

NAMESPACE_START

struct VulkanRenderContext::State::Program final : Shader {
    struct Binding {
        VkDescriptorType type;
        VkShaderStageFlagBits stage;
        std::string name;
        std::vector<unsigned char> bytes;
        TextureKind kind = TextureKind::TwoD;
        int slot = 0;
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
    // Uniform writes are stored with the program and snapshotted at draw submission.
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
        const std::string& prefix, std::size_t base, std::size_t binding);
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
    std::vector<std::pair<std::uint32_t, std::uint32_t>> vertexInputs;
    std::map<std::vector<std::uint32_t>, VkPipeline> pipelines;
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
    auto oldPipelines = std::move(pipelines);
    owner.defer([logical, oldVertex, oldFragment, oldDescriptors, oldLayout, oldPipelines] {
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
void requireReflection(spvc_result result, const char* operation) {
    if (result != SPVC_SUCCESS) throw std::runtime_error(operation);
}
} // namespace

void VulkanRenderContext::State::Program::reflectMembers(spvc_compiler compiler, spvc_type type,
    const std::string& prefix, std::size_t base, std::size_t binding) {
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
                reflectMembers(compiler, member, elementName + ".", elementOffset, binding);
            }
            else {
                const auto columns = spvc_type_get_columns(member);
                const auto components = spvc_type_get_vector_size(member);
                if (columns > 1) {
                    unsigned matrixStride = 0;
                    requireReflection(spvc_compiler_type_struct_member_matrix_stride(compiler, type, index, &matrixStride),
                        "Missing uniform matrix stride.");
                    if (columns != 4 || components != 4 || matrixStride != 16) {
                        throw std::runtime_error("Unsupported GLSL uniform matrix layout.");
                    }
                }
                const auto size = static_cast<std::size_t>(columns) * components * sizeof(float);
                if (elementOffset + size > bindings[binding].bytes.size()) throw std::runtime_error("Uniform exceeds Vulkan block size.");
                uniforms.emplace(elementName, Uniform{binding, elementOffset, size});
            }
        }
    }
}

void VulkanRenderContext::State::Program::reflect(std::vector<std::uint32_t>& code, VkShaderStageFlagBits stage) {
    spvc_context handle = nullptr;
    requireReflection(spvc_context_create(&handle), "Could not create a SPIR-V reflection context.");
    std::unique_ptr<spvc_context_s, decltype(&spvc_context_destroy)> context(handle, spvc_context_destroy);
    spvc_parsed_ir parsed = nullptr;
    requireReflection(spvc_context_parse_spirv(handle, code.data(), code.size(), &parsed), "Could not parse SPIR-V.");
    spvc_compiler compiler = nullptr;
    requireReflection(spvc_context_create_compiler(handle, SPVC_BACKEND_NONE, parsed, SPVC_CAPTURE_MODE_TAKE_OWNERSHIP, &compiler),
        "Could not reflect SPIR-V.");
    spvc_resources resources = nullptr;
    requireReflection(spvc_compiler_create_shader_resources(compiler, &resources), "Could not reflect shader resources.");
    const auto forResources = [&](spvc_resource_type kind, const std::function<void(const spvc_reflected_resource&)>& act) {
        const spvc_reflected_resource* list = nullptr;
        std::size_t count = 0;
        requireReflection(spvc_resources_get_resource_list_for_type(resources, kind, &list, &count),
            "Could not enumerate shader resources.");
        for (std::size_t index = 0; index < count; ++index) act(list[index]);
    };
    const spvc_resource_type unsupported[] = {SPVC_RESOURCE_TYPE_STORAGE_BUFFER, SPVC_RESOURCE_TYPE_STORAGE_IMAGE,
        SPVC_RESOURCE_TYPE_PUSH_CONSTANT, SPVC_RESOURCE_TYPE_SEPARATE_IMAGE, SPVC_RESOURCE_TYPE_SEPARATE_SAMPLERS};
    for (auto kind : unsupported) {
        forResources(kind, [](const spvc_reflected_resource&) {
            throw std::runtime_error("The engine GLSL interface supports uniform blocks and combined samplers.");
        });
    }
    if (stage == VK_SHADER_STAGE_VERTEX_BIT) {
        forResources(SPVC_RESOURCE_TYPE_STAGE_INPUT, [&](const spvc_reflected_resource& input) {
            const auto location = spvc_compiler_get_decoration(compiler, input.id, SpvDecorationLocation);
            vertexInputs.emplace_back(location, spvc_type_get_vector_size(spvc_compiler_get_type_handle(compiler, input.type_id)));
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
    forResources(SPVC_RESOURCE_TYPE_UNIFORM_BUFFER, [&](const spvc_reflected_resource& resource) {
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
        reflectMembers(compiler, type, "", 0, bindings.size() - 1);
    });
    forResources(SPVC_RESOURCE_TYPE_SAMPLED_IMAGE, [&](const spvc_reflected_resource& resource) {
        remap(resource);
        const auto type = spvc_compiler_get_type_handle(compiler, resource.type_id);
        const auto dim = spvc_type_get_image_dimension(type);
        if (spvc_type_get_num_array_dimensions(type) || spvc_type_get_image_arrayed(type) ||
            spvc_type_get_image_multisampled(type) || (dim != SpvDim2D && dim != SpvDimCube)) {
            throw std::runtime_error("Vulkan shader sampled image must be a 2D or a cube texture.");
        }
        Binding binding;
        binding.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        binding.stage = stage;
        binding.name = resource.name;
        binding.kind = dim == SpvDimCube ? TextureKind::Cube : TextureKind::TwoD;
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
        shaderc::CompileOptions options;
        options.SetTargetEnvironment(shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_3);
        options.SetTargetSpirv(shaderc_spirv_version_1_3);
        // Lower the engine's existing named GLSL parameters to uniform blocks and descriptors.
        options.SetVulkanRulesRelaxed(true);
        options.SetAutoBindUniforms(true);
        options.SetAutoMapLocations(true);
        std::string vertexText(sourceVertex);
        const auto version = vertexText.find("#version");
        const auto end = version == std::string::npos ? std::string::npos : vertexText.find('\n', version);
        if (end == std::string::npos) throw std::runtime_error("Engine GLSL shaders must declare a language version.");
        vertexText.insert(end + 1, "#define main engineVertexMain\n");
        vertexText += "\n#undef main\nvoid main() { engineVertexMain(); gl_Position.z = (gl_Position.z + gl_Position.w) * 0.5; }\n";
        const auto load = [&](const std::string& source, shaderc_shader_kind kind) {
            const auto compiled = compiler.CompileGlslToSpv(source, kind, debugName.c_str(), options);
            if (compiled.GetCompilationStatus() != shaderc_compilation_status_success) {
                throw std::runtime_error(compiled.GetErrorMessage());
            }
            return std::vector<std::uint32_t>(compiled.cbegin(), compiled.cend());
        };
        auto vert = load(vertexText, shaderc_vertex_shader);
        auto frag = load(sourceFragment, shaderc_fragment_shader);
        Program replacement(owner, debugName);
        replacement.reflect(vert, VK_SHADER_STAGE_VERTEX_BIT);
        replacement.reflect(frag, VK_SHADER_STAGE_FRAGMENT_BIT);
        const auto makeModule = [&](const std::vector<std::uint32_t>& code, VkShaderModule* module) {
            VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            info.codeSize = code.size() * sizeof(std::uint32_t);
            info.pCode = code.data();
            requireVulkan(vkCreateShaderModule(owner.device, &info, nullptr, module), "Create Vulkan shader module");
        };
        makeModule(vert, &replacement.vertex);
        makeModule(frag, &replacement.fragment);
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
        vertexInputs.swap(replacement.vertexInputs);
        pipelines.swap(replacement.pipelines);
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
    VkDescriptorSetAllocateInfo allocation{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocation.descriptorPool = owner.descriptors;
    allocation.descriptorSetCount = 1;
    allocation.pSetLayouts = &descriptorLayout;
    VkDescriptorSet set = VK_NULL_HANDLE;
    requireVulkan(vkAllocateDescriptorSets(owner.device, &allocation, &set), "Allocate Vulkan draw descriptors");
    std::vector<VkDescriptorBufferInfo> buffers(bindings.size());
    std::vector<VkDescriptorImageInfo> images(bindings.size());
    std::vector<VkWriteDescriptorSet> writes;
    writes.reserve(bindings.size());
    for (std::uint32_t index = 0; index < bindings.size(); ++index) {
        const auto& binding = bindings[index];
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = set;
        write.dstBinding = index;
        write.descriptorCount = 1;
        write.descriptorType = binding.type;
        if (binding.type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER) {
            const auto offset = (owner.uniformOffset + owner.uniformAlignment - 1) & ~(owner.uniformAlignment - 1);
            const auto size = binding.bytes.size();
            if (offset + size > owner.uniformCapacity) throw std::runtime_error("Vulkan frame uniform storage exhausted.");
            std::memcpy(owner.mappedUniforms + offset, binding.bytes.data(), size);
            owner.uniformOffset = offset + size;
            buffers[index] = {owner.uniforms.buffer, offset, size};
            write.pBufferInfo = &buffers[index];
        }
        else {
            const auto inRange = binding.slot >= 0 && static_cast<std::size_t>(binding.slot) < owner.sampled.size();
            const auto* image = inRange ? owner.sampled[binding.slot] : nullptr;
            if (!image || image->desc().kind != binding.kind) {
                image = static_cast<const Texture*>(binding.kind == TextureKind::Cube ? owner.cubeFallback.get() : owner.fallback.get());
            }
            if (std::any_of(image->layouts.begin(), image->layouts.end(), [](VkImageLayout layout) {
                return layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            })) {
                throw std::logic_error("Missing Vulkan shader-read transition. texture=" + image->desc().debugName);
            }
            images[index] = {image->sampler, image->sampledView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            write.pImageInfo = &images[index];
        }
        writes.push_back(write);
    }
    vkUpdateDescriptorSets(owner.device, static_cast<std::uint32_t>(writes.size()), writes.data(), 0, nullptr);
    vkCmdBindDescriptorSets(owner.frame, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 0, 1, &set, 0, nullptr);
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

std::uint32_t bits(float value) {
    std::uint32_t result;
    std::memcpy(&result, &value, sizeof(result));
    return result;
}
} // namespace

VkPipeline VulkanRenderContext::State::Program::pipelineFor(const Mesh& mesh, PrimitiveTopology topology) {
    const auto& extent = *owner.active;
    const auto& layout = mesh.desc.layout;
    const auto& raster = owner.pipeline.rasterizationState;
    const auto& depth = owner.depth;
    std::vector<std::uint32_t> key{static_cast<std::uint32_t>(topology), static_cast<std::uint32_t>(layout.strideBytes),
        static_cast<std::uint32_t>(raster.cullMode), static_cast<std::uint32_t>(raster.frontFaceDir),
        bits(raster.depthBiasConstant), bits(raster.depthBiasSlope), depth.depthTest, depth.depthWrite,
        static_cast<std::uint32_t>(extent.depthFormat), static_cast<std::uint32_t>(extent.stencilFormat),
        static_cast<std::uint32_t>(extent.colorFormats.size()), static_cast<std::uint32_t>(extent.samples), owner.presenting};
    for (auto format : extent.colorFormats) key.push_back(format);
    key.push_back(static_cast<std::uint32_t>(layout.attributes.size()));
    for (const auto& attribute : layout.attributes) {
        key.insert(key.end(), {attribute.location, attribute.components, static_cast<std::uint32_t>(attribute.offsetBytes)});
    }
    for (const auto& color : raster.blendState.attachmentsBlendState) {
        const auto& blend = color.blendState;
        key.insert(key.end(), {color.attachment, blend.enabled, static_cast<std::uint32_t>(blend.srcColor),
            static_cast<std::uint32_t>(blend.destColor), static_cast<std::uint32_t>(blend.colorOp),
            static_cast<std::uint32_t>(blend.srcAlpha), static_cast<std::uint32_t>(blend.destAlpha),
            static_cast<std::uint32_t>(blend.alphaOp)});
    }
    const auto cached = pipelines.find(key);
    if (cached != pipelines.end()) return cached->second;

    VkPipelineShaderStageCreateInfo stages[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vertex;
    stages[0].pName = "main";
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fragment;
    stages[1].pName = "main";
    const VkVertexInputBindingDescription binding[] = {
        {0, static_cast<std::uint32_t>(layout.strideBytes), VK_VERTEX_INPUT_RATE_VERTEX},
        {1, 0, VK_VERTEX_INPUT_RATE_VERTEX}
    };
    std::vector<VkVertexInputAttributeDescription> attributes;
    for (const auto& input : vertexInputs) {
        const auto found = std::find_if(layout.attributes.begin(), layout.attributes.end(), [&](const VertexAttribute& attr) {
            return attr.location == input.first;
        });
        if (found == layout.attributes.end()) {
            attributes.push_back({input.first, 1, attributeFormat(input.second), 0});
        }
        else {
            attributes.push_back({found->location, 0, attributeFormat(found->components), static_cast<std::uint32_t>(found->offsetBytes)});
        }
    }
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
    depthState.depthWriteEnable = depth.depthWrite && extent.depth;
    depthState.depthCompareOp = VK_COMPARE_OP_LESS;
    std::vector<VkPipelineColorBlendAttachmentState> blends(extent.colorFormats.size());
    for (auto& color : blends) {
        color.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    }
    for (const auto& color : raster.blendState.attachmentsBlendState) {
        if (color.attachment >= blends.size()) continue;
        auto& target = blends[color.attachment];
        const auto& source = color.blendState;
        target.blendEnable = source.enabled;
        target.srcColorBlendFactor = blendFactor(source.srcColor);
        target.dstColorBlendFactor = blendFactor(source.destColor);
        target.colorBlendOp = blendOp(source.colorOp);
        target.srcAlphaBlendFactor = blendFactor(source.srcAlpha);
        target.dstAlphaBlendFactor = blendFactor(source.destAlpha);
        target.alphaBlendOp = blendOp(source.alphaOp);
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

void VulkanRenderContext::submitDraw(const Geometry& resource, std::uint32_t first, std::uint32_t count,
    PrimitiveTopology topology, bool indexed) {
    auto& s = *state_;
    const auto* mesh = dynamic_cast<const State::Mesh*>(&resource);
    auto* program = dynamic_cast<State::Program*>(s.pipeline.shader);
    if (!s.rendering || !mesh || &mesh->owner != &s || !program || &program->owner != &s || !program->isValid()) {
        throw std::runtime_error("Vulkan draw requires geometry, a program, and an active compatible render pass.");
    }
    const auto limit = indexed ? mesh->desc.indexCount : mesh->desc.vertexCount;
    if (first > limit || count > limit - first || (indexed && !mesh->indices.buffer)) {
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
        vkCmdBindIndexBuffer(s.frame, mesh->indices.buffer, 0, type);
        vkCmdDrawIndexed(s.frame, count, 1, first, 0, 0);
    }
    else {
        vkCmdDraw(s.frame, count, 1, first, 0);
    }
}

NAMESPACE_END
