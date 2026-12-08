#include <glad.h>
#define GLFW_INCLUDE_NONE
#include <glfw3.h>
#include <Engine/Base/AssetManager.h>
#include <Engine/Base/AssetTypes.h>
#include <Engine/Base/Scene.h>
#include <Engine/Base/Model.h>
#include <Engine/Base/Camera.h>
#include <Engine/Base/Shader.h>
#include <Engine/Base/Logger.h>
#include <Engine/Renderer/MaterialSystem.h>
#include <Engine/Renderer/IBLSystem.h>
#include <Engine/Renderer/Renderer.h>
#include <Engine/Renderer/RenderQueue.h>
#include <Engine/RHI/OpenGL/OpenGLRenderContext.h>
#include "../src/Example/ViewerScene.h"
#include <chrono>
#include <cstdio>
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
struct RecoveryShaderSource {
    explicit RecoveryShaderSource(const char* label)
        : path(std::string("logs/material-regression/recover-") + label + "-" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".frag") {}
    ~RecoveryShaderSource() { std::remove(path.c_str()); }
    void restore(const char* original) const {
        std::ofstream file(path, std::ios::binary);
        file << read(original);
        require(file.good(), "could not restore test shader");
    }
    std::string path;
};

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
    shader->use(); IBLSystem::bindToShader(*shader, nullptr);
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
    IBLSystem::bindToShader(surface, nullptr); surface.setVec3("viewPos",0,0,1);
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
        Camera camera(glm::vec3(0,0,3));
        auto& shaders = assets.getShaderLibrary();
        const glm::vec4 clearColor(.125f, .25f, .5f, 1.0f);
        RenderFrameOptions options;
        options.clearColor = clearColor;
        const auto* frameColor = renderer.render(scene, camera, options);
        require(frameColor && frameColor->isValid(), "empty scene has no frame output");
        require(renderer.getRenderStats().submittedItems == 0, "empty scene submitted geometry");
        std::vector<glm::vec4> pixels(64 * 64);
        glBindTexture(GL_TEXTURE_2D, frameColor->id);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_FLOAT, pixels.data());
        for (const auto& pixel : pixels)
            require(glm::length(pixel - clearColor) < 1e-5f, "empty scene changed the clear color");

        auto readFrame = [](const Texture2D* texture) {
            require(texture && texture->isValid(), "missing HDR color texture");
            std::vector<glm::vec4> color(texture->width * texture->height);
            glBindTexture(GL_TEXTURE_2D, texture->id);
            glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_FLOAT, color.data());
            return color;
        };
        auto centerPixel = [&](const Texture2D* texture) {
            const auto color = readFrame(texture);
            return color[(texture->height / 2) * texture->width + texture->width / 2];
        };
        const auto expectCenter = [&](const glm::vec4& expected) {
            require(glm::length(centerPixel(renderer.render(scene, camera, options)) - expected) < 1e-4f,
                "unexpected HDR center pixel");
        };

        options.effect = PostProcessEffect::MotionBlur;
        expectCenter(clearColor);
        options.clearColor = glm::vec4(.75f, .5f, .25f, 1.0f);
        expectCenter(glm::mix(options.clearColor, clearColor, .9f));
        options.effect = PostProcessEffect::None;
        expectCenter(options.clearColor);
        options.effect = PostProcessEffect::MotionBlur;
        expectCenter(options.clearColor);
        options.clearColor = clearColor;
        renderer.resize(65, 63);
        expectCenter(clearColor);
        renderer.resize(64, 64);
        expectCenter(clearColor);
        const glm::vec4 newViewColor(.5f, .75f, .125f, 1);
        options.clearColor = newViewColor;
        {
            Scene otherScene("separate temporal view");
            require(glm::length(centerPixel(renderer.render(otherScene, camera, options)) - newViewColor) < 1e-4f,
                "Motion Blur mixed the previous scene into a new scene");
        }
        options.clearColor = clearColor;
        expectCenter(clearColor);
        options.clearColor = newViewColor;
        {
            Camera otherCamera(glm::vec3(0, 0, 3));
            require(glm::length(centerPixel(renderer.render(scene, otherCamera, options)) - newViewColor) < 1e-4f,
                "Motion Blur mixed frames across cameras");
            context.deleteUniformBuffer(otherCamera.uboID);
        }
        expectCenter(newViewColor);
        options.clearColor = clearColor;
        options.resetMotionHistory = true;
        expectCenter(clearColor);
        options.resetMotionHistory = false;
        options.effect = PostProcessEffect::None;

        {
            std::unique_ptr<GameObject> firstParent(new GameObject("first parent"));
            std::unique_ptr<GameObject> nextParent(new GameObject("next parent"));
            std::unique_ptr<GameObject> model(Model::instantiate(red));
            auto* first = firstParent.get();
            auto* next = nextParent.get();
            auto* subtree = model.get();
            require(model && scene.attach(first), "mounting first parent failed");
            firstParent.release();
            require(scene.attach(next), "mounting next parent failed");
            nextParent.release();
            require(scene.attach(subtree, first), "could not attach a subtree to a mounted parent");
            model.release();
            require(scene.GetRenderableObjects().size() == 2, "mounted subtree lost renderables");
            require(scene.pickObject(camera, 32, 32, 64, 64) == subtree->getChildren().front(),
                "mounted subtree could not be picked");
            require(!scene.reparent(first, subtree), "cyclic reparent was accepted");
            next->GetTransform()->localPosition.x = 3.0f;
            require(scene.reparent(subtree, next) && first->getChildren().empty() && subtree->getParent() == next,
                "reparent did not update both sides");
            require(!scene.pickObject(camera, 32, 32, 64, 64), "picking used the previous parent's transform");
            {
                Scene otherScene("foreign scene");
                require(!otherScene.attach(subtree) && !otherScene.reparent(subtree), "foreign scene took a mounted node");
                require(!otherScene.attach(next->getParent()), "foreign scene took another scene's root");
            }
            require(scene.detach(subtree).get() == subtree, "detach did not transfer ownership");
            require(scene.GetRenderableObjects().empty(), "deleted subtree left stale renderables");
            renderer.render(scene, camera, options);
            require(renderer.getRenderStats().submittedItems == 0, "deleted subtree remained in the render queue");
            scene.detach(first);
            scene.detach(next);
        }

        RecoveryShaderSource debugSource("debug");
        const ShaderHandle debugHandle(ShaderLibrary::LightDebugShaderName());
        shaders.registerPass(debugHandle.name, ShaderPassType::Debug,
            {"resources/shaders/light_debug.vert", debugSource.path, ""});
        scene.AddLight(LightType::Point, glm::vec3(0, 0, -1), glm::vec3(0, 0, 1), 0);
        const auto withoutMarker = readFrame(renderer.render(scene, camera, options));
        const auto passCount = renderer.getLastRenderGraphStats().passCount;
        options.debugLightMarkers = true;
        require(readFrame(renderer.render(scene, camera, options)) == withoutMarker &&
            renderer.getLastRenderGraphStats().passCount == passCount, "unavailable debug shader affected the frame");
        require(!shaders.getPassStrict(debugHandle, ShaderPassType::Debug), "strict lookup returned an invalid debug shader");
        debugSource.restore("resources/shaders/light_debug.frag");
        shaders.requestReload();
        const auto withMarker = readFrame(renderer.render(scene, camera, options));
        require(renderer.getLastRenderGraphStats().passCount == passCount + 1, "missing separate light debug pass");
        require(withMarker[32 * 64 + 32].b > 3.0f &&
            withMarker[0] == withoutMarker[0], "light marker missing or changed other scene pixels");

        options.effect = PostProcessEffect::Bloom;
        const auto bloomWithMarker = readFrame(renderer.render(scene, camera, options));
        options.debugLightMarkers = false;
        const auto bloomWithoutMarker = readFrame(renderer.render(scene, camera, options));
        for (size_t i = 0; i < withMarker.size(); ++i) {
            const auto bloomDelta = (bloomWithMarker[i] - withMarker[i]) -
                (bloomWithoutMarker[i] - withoutMarker[i]);
            require(glm::length(bloomDelta) < 1e-4f, "light debug pass wrote to the bloom mask");
        }

        options.effect = PostProcessEffect::None;
        scene.createModel("tests/fixtures/red.gltf");
        auto* occluder = scene.GetRenderableObjects().front();
        auto* importedRoot = scene.getRootChildren().front();
        importedRoot->GetTransform()->localPosition.x = .05f;
        const auto noDebugOccluded = centerPixel(renderer.render(scene, camera, options));
        require(scene.pickObject(camera, 32, 32, 64, 64) == occluder, "pick did not use the renderer's world transform");
        require(std::abs(scene.GetRenderableObjects().back()->GetTransform()->worldMaterix[3].x - 2.05f) < 1e-5f,
            "renderer did not propagate instance transform through the imported hierarchy");
        options.debugLightMarkers = true;
        expectCenter(noDebugOccluded);
        renderer.resize(97, 61);
        const auto resizedOccluded = centerPixel(renderer.render(scene, camera, options));
        options.debugLightMarkers = false;
        expectCenter(resizedOccluded);
        for (auto* object : scene.GetRenderableObjects()) object->SetActive(false);
        options.debugLightMarkers = true;
        require(centerPixel(renderer.render(scene, camera, options)).b > 3.0f, "resized debug FBO lost its color attachment");
        renderer.resize(64, 64);
        options.debugLightMarkers = false;

        Mesh* floor = createViewerFloor(scene, assets);
        require(floor && floor->resolvedMaterial().hasDiffuseMap(), "Viewer floor failed to load");
        require(!scene.attach(scene.GetRenderableObjects().back()), "already mounted node registered twice");
        scene.AddLight(LightType::Direction, glm::vec3(-.5f,-.8f,-.5f), glm::vec3(1), 2);
        renderer.render(scene, camera, options);
        const auto& floorStats = renderer.getRenderStats();
        require(floorStats.visibleItems == 1 && floorStats.shadowItems == 1,
            "Viewer floor must be submitted once to each queue");
        const auto lit = shaders.getPassStrict(ShaderHandle(ShaderLibrary::DefaultLitShaderName()), ShaderPassType::Forward);
        require(lit && uniform(*lit, "hasIBL") == 0, "scene without an HDR path used IBL");
        scene.setEnvironmentHdrPath("resources/textures/hdr/newport_loft.hdr");
        renderer.render(scene, camera, options);
        require(uniform(*lit, "hasIBL") == 1, "valid environment did not enable IBL");
        glActiveTexture(GL_TEXTURE12);
        GLint irradiance = 0;
        glGetIntegerv(GL_TEXTURE_BINDING_CUBE_MAP, &irradiance);
        require(irradiance != 0, "IBL did not bind irradiance");

        scene.setEnvironmentHdrPath("./resources/textures/hdr/newport_loft.hdr");
        renderer.render(scene, camera, options);
        glActiveTexture(GL_TEXTURE12);
        GLint reused = 0;
        glGetIntegerv(GL_TEXTURE_BINDING_CUBE_MAP, &reused);
        require(reused == irradiance, "unchanged resolved HDR path re-baked IBL");

        scene.setEnvironmentHdrPath("tests/fixtures/missing-environment.hdr");
        renderer.render(scene, camera, options);
        renderer.render(scene, camera, options);
        require(uniform(*lit, "hasIBL") == 0, "failed HDR path kept prior IBL");
        glActiveTexture(GL_TEXTURE12);
        glGetIntegerv(GL_TEXTURE_BINDING_CUBE_MAP, &reused);
        require(reused == 0, "disabled IBL retained the irradiance binding");
        scene.setEnvironmentHdrPath("");
        renderer.render(scene, camera, options);
        require(uniform(*lit, "hasIBL") == 0, "clearing HDR path kept IBL");
        require(!shaders.getPassStrict(ShaderHandle(ShaderLibrary::LightDebugShaderName()), ShaderPassType::Shadow),
            "strict pass lookup returned a different technique");
        floor->ensureMaterialInstance().material.setDiffuseMap(r.diffuseMap);
        require(floor->resolvedMaterial().diffuseMap == r.diffuseMap &&
            floor->materialAsset->material.diffuseMap != r.diffuseMap, "floor override changed its base asset");

        g.alphaMode=MaterialAlphaMode::Blend; g.opacity=.5f;
        scene.createModel("tests/fixtures/red.gltf"); scene.createModel("tests/fixtures/green.gltf");
        renderer.render(scene, camera, options);
        auto* secondRed = scene.GetRenderableObjects()[3];
        require(secondRed->getMeshes().front()->resource == occluder->getMeshes().front()->resource &&
            std::abs(secondRed->GetTransform()->worldMaterix[3].x) < 1e-5f,
            "repeated model did not share geometry with independent world transforms");
        RecoveryShaderSource radialSource("radial");
        const std::string radialTechnique = std::string(ShaderLibrary::PostProcessShaderName()) + "/radial-blur";
        shaders.registerPass(radialTechnique, ShaderPassType::Forward,
            {"resources/shaders/fullscreen.vert", radialSource.path, ""});
        options.effect = PostProcessEffect::Bloom;
        const auto bloomPixels = readFrame(renderer.render(scene, camera, options));
        const auto bloomPasses = renderer.getLastRenderGraphStats().passCount;
        options.effect = PostProcessEffect::RadialBlur;
        require(readFrame(renderer.render(scene, camera, options)) == bloomPixels &&
            renderer.getLastRenderGraphStats().passCount == bloomPasses, "missing radial shader did not return Bloom output");
        radialSource.restore("resources/shaders/post_radial_blur.frag");
        shaders.requestReload();
        require(readFrame(renderer.render(scene, camera, options)) != bloomPixels &&
            renderer.getLastRenderGraphStats().passCount == bloomPasses + 1, "radial pass did not recover after reload");

        for (const auto effect : {PostProcessEffect::None, PostProcessEffect::Bloom, PostProcessEffect::RadialBlur,
            PostProcessEffect::MotionBlur, PostProcessEffect::Cartoon, PostProcessEffect::Ripple}) {
            options.effect = effect;
            frameColor = renderer.render(scene, camera, options);
            require(frameColor && frameColor->width == 64 && frameColor->height == 64, "invalid HDR frame output");
            const auto extraPasses = effect == PostProcessEffect::None ? 0 : effect == PostProcessEffect::Bloom ? 1 : 2;
            require(renderer.getLastRenderGraphStats().passCount == bloomPasses - 1 + extraPasses,
                "post effect was not scheduled");
            const auto active = renderer.getRenderTargetPoolStats().inUseTargets;
            require((active != 0) == (effect != PostProcessEffect::None), "frame lost its transient targets");
            require(glGetError() == GL_NO_ERROR, "GL error in material rendering scene");
        }
        renderer.resize(97,61);
        options.effect = PostProcessEffect::Bloom;
        frameColor = renderer.render(scene, camera, options);
        require(frameColor && frameColor->width == 97 && frameColor->height == 61, "invalid resized HDR output");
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
