#pragma once

namespace realtimerenderingengine {
class RenderContext;
}

namespace model_playback_tests {
void verifyAuthoredRootPalette(realtimerenderingengine::RenderContext& context);
void verifySharedSkinExtraction(realtimerenderingengine::RenderContext& context);
void verifyModelPlayback(realtimerenderingengine::RenderContext& context);
void verifyInstanceMorphOverride(realtimerenderingengine::RenderContext& context);
}
