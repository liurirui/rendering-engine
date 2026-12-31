#pragma once

namespace realtimerenderingengine { class RenderContext; }

namespace project_document_tests {
void verifyProjectDocument(realtimerenderingengine::RenderContext& context);
void verifyNonFiniteMaterialSection(realtimerenderingengine::RenderContext& context);
}
