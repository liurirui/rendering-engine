#pragma once

namespace realtimerenderingengine {
class AssetManager;
class RenderContext;
}

namespace project_edit_tests {
void verifyProjectMaterials(realtimerenderingengine::RenderContext& context);
void checkMaterialPreview(realtimerenderingengine::AssetManager& assets);
void checkTransformHistory(realtimerenderingengine::AssetManager& assets);
}
