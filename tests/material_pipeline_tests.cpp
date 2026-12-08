#include <glad.h>
#define GLFW_INCLUDE_NONE
#include <glfw3.h>
#include <Engine/Base/AssetManager.h>
#include <Engine/Base/AssetTypes.h>
#include <Engine/Base/Scene.h>
#include <Engine/Base/Camera.h>
#include <Engine/Base/Shader.h>
#include <Engine/Base/Logger.h>
#include <Engine/Renderer/MaterialSystem.h>
#include <Engine/Renderer/IBLSystem.h>
#include <Engine/Renderer/Renderer.h>
#include <Engine/RHI/OpenGL/OpenGLRenderContext.h>
#include <fstream>
#include <sstream>
#include <iostream>
#include <stdexcept>
#include <cmath>
using namespace realtimerenderingengine;
static unsigned int debugErrorCount = 0;
static void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}
static std::string read(const char* path) {
    std::ifstream file(path); std::ostringstream stream; stream << file.rdbuf();
    require(file.good() || file.eof(), "shader file missing"); return stream.str();
}
static int uniform(const Shader& shader, const char* name) {
    GLint location = glGetUniformLocation(shader.ID, name), value = -1;
    require(location >= 0, "expected active uniform missing");
    glGetUniformiv(shader.ID, location, &value); return value;
}
static void run() {
    Logger::Initialize("logs/material-regression", false);
    if (glDebugMessageCallback) {
        glEnable(GL_DEBUG_OUTPUT); glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS);
        glDebugMessageCallback([](GLenum, GLenum type, GLuint, GLenum severity, GLsizei, const GLchar* message, const void*) {
            if (type == GL_DEBUG_TYPE_ERROR || severity == GL_DEBUG_SEVERITY_HIGH)
            {
                ++debugErrorCount;
                Logger::Error(std::string("OpenGL debug: ") + message);
            }
        }, nullptr);
    }
    OpenGLRenderContext context; context.windowsWidth = 64; context.windowsHeight = 64;
    AssetManager assets(context, ".");
    auto red = assets.loadModelAsset("tests/fixtures/red.gltf");
    auto green = assets.loadModelAsset("tests/fixtures/green.gltf");
    require(red && green && red->meshes.size() == 1, "shared source mesh import failed");
    Material& r = red->meshes[0]->material->material;
    Material& g = green->meshes[0]->material->material;
    require(r.hasDiffuseMap() && g.hasDiffuseMap(), "embedded base color missing");
    auto linear = assets.loadTexture2D("resources/textures/wood.png", false);
    auto srgbTexture = assets.loadTexture2D("resources/textures/wood.png", true);
    require(linear && srgbTexture && linear != srgbTexture, "color-space texture cache collision");
    require(srgbTexture == assets.loadTexture2D("resources/textures/../textures/wood.png", true), "equivalent path duplicated texture");
    require(r.diffuseMap != g.diffuseMap, "different model embedded images collided");
    require(!r.hasNormalMap(), "missing normal enabled its channel");
    auto packed = assets.loadModelAsset("tests/fixtures/packed.gltf");
    require(packed && !packed->meshes.empty(), "packed MR model import failed");
    const Material& packedMaterial = packed->meshes[0]->material->material;
    require(packedMaterial.hasMetallicRoughnessMap(), "combined MR texture semantic lost");
    require(packedMaterial.hasAoMap(), "occlusion texture semantic lost");
    require(std::abs(packedMaterial.occlusionStrength - .4f) < .001f, "occlusion strength lost");
    require(packedMaterial.hasNormalMap(), "normal texture semantic lost");
    require(std::abs(r.metallic - .3f) < .001f && std::abs(r.roughness - .7f) < .001f,
        "PBR factors were not imported");
    require(std::abs(r.emissiveColor.y - .3f) < .001f, "emissive factor missing");
    require(r.alphaMode == MaterialAlphaMode::Mask && r.doubleSided && !r.isTransparent(),
        "alpha/double-sided semantics missing");
    glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, r.diffuseMap->id);
    GLint format = 0; glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &format);
    require(format == GL_SRGB8_ALPHA8, "base color is not sRGB storage");
    unsigned char pixel[4] = {}; glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    require(pixel[0] == 255 && pixel[1] == 0, "wrong red embedded texture");
    glBindTexture(GL_TEXTURE_2D, g.diffuseMap->id);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    require(pixel[0] == 0 && pixel[1] == 255, "wrong green embedded texture");
    auto legacy = assets.loadModelAsset("tests/fixtures/legacy.obj");
    require(legacy && !legacy->meshes.empty(), "legacy model import failed");
    const Material& old = legacy->meshes[0]->material->material;
    require(!old.hasNormalMap() && !old.hasReflectionMap(), "legacy aliases enabled wrong channels");
    require(old.workflow != MaterialWorkflow::MetallicRoughness, "legacy model misclassified as MR");
    require(std::abs(old.diffuseColor.y - .5f) < .001f && old.isTransparent(), "legacy factors missing");
    require(!assets.loadTexture2D("tests/fixtures/missing.png"), "missing texture returned a usable resource");
    require(!assets.loadEmbeddedTexture2D("bad", reinterpret_cast<const unsigned char*>("bad"), 3), "bad image decoded");
    auto shader = assets.getShaderLibrary().get(ShaderHandle(ShaderLibrary::DefaultLitShaderName(), {"MATERIAL_NORMAL_MAP"}));
    require(shader && shader->isValid(), "PBR variant failed");
    require(shader == assets.getShaderLibrary().getPass(
        ShaderHandle(ShaderLibrary::DefaultLitShaderName(), {"MATERIAL_NORMAL_MAP"}), ShaderPassType::Forward),
        "getPass ignored ShaderHandle defines");
    require(shader == assets.getShaderLibrary().getPass(
        ShaderHandle(ShaderLibrary::DefaultLitShaderName(), {"MATERIAL_NORMAL_MAP"}),
        ShaderPassType::Forward, {"MATERIAL_NORMAL_MAP"}), "variant defines were not deduplicated");
    MaterialInstance addedNormal(red->meshes[0]->material);
    addedNormal.material.normalMap = packedMaterial.normalMap;
    const auto addedHandle = MaterialSystem::resolveShaderHandle(red->meshes[0]->material.get(), &addedNormal, true);
    require(assets.getShaderLibrary().get(addedHandle) == shader, "instance normal did not select normal variant");
    require(!r.hasNormalMap(), "instance changed shared material");
    MaterialInstance removedNormal(packed->meshes[0]->material);
    removedNormal.material.normalMap.reset();
    const auto removedHandle = MaterialSystem::resolveShaderHandle(packed->meshes[0]->material.get(), &removedNormal, true);
    require(assets.getShaderLibrary().get(removedHandle) != shader, "removed instance normal retained normal variant");
    require(packedMaterial.hasNormalMap(), "removing instance map changed shared material");
    const auto noBasis = MaterialSystem::resolveShaderHandle(packed->meshes[0]->material.get(), nullptr, false);
    require(assets.getShaderLibrary().get(noBasis) == assets.getShaderLibrary().get(removedHandle),
        "mesh without tangent basis selected normal variant");
    {
        Texture2D resized("resources/textures/wood.png", true);
        resized.resize(2, 2); glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, resized.id);
        GLint internalFormat = 0; glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &internalFormat);
        require(internalFormat == GL_SRGB8_ALPHA8, "resize lost sRGB storage");
        Texture2D missing("tests/fixtures/missing-resize.png"); missing.resize(2, 2);
        require(!missing.isValid(), "resize made failed texture valid");
    }
    IBLSystem disabledIBL; disabledIBL.bindToShader(*shader);
    Material full; full.workflow = MaterialWorkflow::MetallicRoughness;
    full.diffuseMap = r.diffuseMap; full.normalMap = r.diffuseMap;
    full.metallicMap = r.diffuseMap; full.roughnessMap = r.diffuseMap;
    full.aoMap = r.diffuseMap; full.emissiveMap = r.diffuseMap;
    Material empty, single; single.workflow = MaterialWorkflow::MetallicRoughness;
    single.roughnessMap = r.diffuseMap;
    for (const Material* m : {&full, &empty, &single, &empty, &full}) {
        MaterialSystem::bindMaterial(*m, *shader);
        require(uniform(*shader, "hasNormalMap") == int(m->hasNormalMap()), "stale normal flag");
        require(uniform(*shader, "hasDiffuseMap") == int(m->hasDiffuseMap()), "stale diffuse flag");
        require(uniform(*shader, "roughnessMap") == 7, "roughness slot moved");
        glActiveTexture(GL_TEXTURE3); GLint bound = 0;
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
        require(bound == (m->hasNormalMap() ? GLint(r.diffuseMap->id) : 0), "stale normal binding");
        glValidateProgram(shader->ID); GLint valid = 0; glGetProgramiv(shader->ID, GL_VALIDATE_STATUS, &valid);
        require(valid == GL_TRUE, "sampler validation failed with disabled IBL");
    }

    GraphicsPipeline facingPipeline;
    facingPipeline.shader = shader.get();
    facingPipeline.rasterizationState.cullMode = CullMode::Back;
    facingPipeline.rasterizationState.frontFaceDir = FrontFaceDir::CW;
    context.bindPipeline(facingPipeline);
    facingPipeline.rasterizationState.cullMode = CullMode::None;
    facingPipeline.rasterizationState.frontFaceDir = FrontFaceDir::CCW;
    context.bindPipeline(facingPipeline);
    GLint frontFace = 0;
    glGetIntegerv(GL_FRONT_FACE, &frontFace);
    require(!glIsEnabled(GL_CULL_FACE) && frontFace == GL_CCW,
        "double-sided pipeline inherited the previous front-face winding");

    // Evaluate the actual production GGX function into a float target, without screenshot comparisons.
    std::string fragment = read("resources/shaders/default_lit.frag");
    auto main = fragment.find("void main()"); require(main != std::string::npos, "main missing");
    fragment.replace(main, 11, "void unusedMain()");
    fragment += "\nvoid main(){ SceneColor=vec4(DistributionGGX(vec3(0,0,1),vec3(0,0,1),0.1),0,0,1); }";
    Shader numeric("#version 330 core\nvoid main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);gl_Position=vec4(p*2.0-1.0,0,1);}", fragment.c_str());
    require(numeric.isValid(), "numeric shader failed");
    auto target = std::unique_ptr<Texture2D>(context.createTexture2D(TextureUsage::RenderTarget, TextureFormat::RGBA32F, 1, 1));
    FrameBufferInfo fbo; ColorAttachment color; color.texture = target.get();
    color.clearColor = glm::vec4(0); fbo.colorAttachments.push_back(color);
    context.beginRendering(fbo); glViewport(0,0,1,1); glDisable(GL_DEPTH_TEST); glDisable(GL_BLEND); glDisable(GL_CULL_FACE);
    GLuint vao=0; glGenVertexArrays(1,&vao); glBindVertexArray(vao); numeric.use(); glDrawArrays(GL_TRIANGLES,0,3);
    float result[4]={}; glReadPixels(0,0,1,1,GL_RGBA,GL_FLOAT,result);
    require(std::abs(result[0] - 3183.09886f) < 1.0f, "GGX low-roughness peak was crushed");
    const char* surfaceVertex = R"(#version 330 core
out VS_OUT { vec3 FragPos; vec3 Normal; vec2 TexCoords; vec4 FragPosLightSpace; mat3 TBN; } vs_out;
void main() {
    vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);
    gl_Position=vec4(p*2.0-1.0,0,1);
    vs_out.FragPos=vec3(0); vs_out.Normal=vec3(0,0,1); vs_out.TexCoords=vec2(.5);
    vs_out.FragPosLightSpace=vec4(0,0,0,1); vs_out.TBN=mat3(1);
})";
    auto body = fragment.rfind("void main()");
    fragment.erase(body);
    fragment += "void main(){SceneColor=vec4(getMetallic(),getRoughness(),getAmbientOcclusion(),1);}";
    Shader channels(surfaceVertex,fragment.c_str());
    require(channels.isValid(), "channel shader failed");
    MaterialSystem::bindMaterial(packedMaterial,channels); glDrawArrays(GL_TRIANGLES,0,3);
    glReadPixels(0,0,1,1,GL_RGBA,GL_FLOAT,result);
    require(std::abs(result[0]-.3f*224.f/255.f)<.001f, "metallic used wrong channel/color space");
    require(std::abs(result[1]-.7f*128.f/255.f)<.001f, "roughness used wrong channel/color space");
    require(std::abs(result[2]-(.6f+.4f*32.f/255.f))<.001f, "AO channel/strength incorrect");
    Shader surface(surfaceVertex, read("resources/shaders/default_lit.frag").c_str());
    require(surface.isValid(), "surface shader failed");
    disabledIBL.bindToShader(surface); surface.setVec3("viewPos",0,0,1);
    Material plain; plain.ambientColor=glm::vec3(1); plain.diffuseColor=glm::vec3(.2f,.4f,.6f); plain.opacity=.25f;
    for (auto mode : {MaterialAlphaMode::Opaque, MaterialAlphaMode::Blend, MaterialAlphaMode::Mask}) {
        plain.alphaMode=mode; context.beginRendering(fbo); MaterialSystem::bindMaterial(plain,surface);
        glDrawArrays(GL_TRIANGLES,0,3); glReadPixels(0,0,1,1,GL_RGBA,GL_FLOAT,result);
        if(mode==MaterialAlphaMode::Mask) require(std::abs(result[0])<1e-5f, "masked fragment was not discarded");
        else {
            require(std::abs(result[0]-.2f)<1e-5f, "untextured material sampled stale image");
            require(std::abs(result[3]-(mode==MaterialAlphaMode::Blend?.25f:1.f))<1e-5f, "alpha mode output incorrect");
        }
    }
    context.endRendering(); glDeleteVertexArrays(1,&vao);
    require(glGetError() == GL_NO_ERROR, "GL error during binding/numeric tests");
    {
        Renderer renderer(context, assets); Scene scene("material regression"); scene.setAssetManager(&assets);
        g.alphaMode=MaterialAlphaMode::Blend; g.opacity=.5f;
        scene.createModel("tests/fixtures/red.gltf"); scene.createModel("tests/fixtures/green.gltf");
        scene.AddLight(LightType::Direction, glm::vec3(-.5f,-.8f,-.5f), glm::vec3(1), 2);
        Camera camera(glm::vec3(0,0,3));
        for (int effect=0; effect<=5; ++effect) {
            renderer.render(scene,camera,effect);
            require(glGetError() == GL_NO_ERROR, "GL error in material rendering scene");
        }
        renderer.resize(97,61); renderer.render(scene,camera,1);
        require(glGetError() == GL_NO_ERROR, "GL error after resize");
        context.deleteUniformBuffer(camera.uboID); camera.uboID=0;
    }
    Light::deleteUBO();
    require(debugErrorCount == 0, "OpenGL debug reported an error");
    Logger::Info("Material pipeline regression passed.");
}
int main() {
    if (!glfwInit()) return 2;
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE); glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR,4);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR,2); glfwWindowHint(GLFW_OPENGL_PROFILE,GLFW_OPENGL_CORE_PROFILE);
    GLFWwindow* window=glfwCreateWindow(64,64,"material regression",nullptr,nullptr);
    if (!window) { glfwTerminate(); return 2; }
    glfwMakeContextCurrent(window); int code=0;
    if (!gladLoadGLLoader((GLADloadproc)glfwGetProcAddress)) code=2;
    else try { run(); std::cout << "Material pipeline regression passed\n"; }
    catch(const std::exception& error) { std::cerr << error.what() << '\n'; code=1; }
    Logger::Shutdown(); glfwDestroyWindow(window); glfwTerminate(); return code;
}
