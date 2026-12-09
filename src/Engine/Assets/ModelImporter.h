#pragma once

#include <Base/Constants.h>
#include <functional>
#include <memory>
#include <string>

NAMESPACE_START

class Texture2D;
struct ModelAsset;

struct ModelTextureRequests {
    std::function<std::shared_ptr<Texture2D>(const std::string& path, bool useSrgb)> file;
    // The importer owns the encoded bytes for the duration of the synchronous request.
    std::function<std::shared_ptr<Texture2D>(const std::string& key, const unsigned char* data,
        int size, bool useSrgb)> embedded;
};

std::shared_ptr<ModelAsset> importModelAsset(const std::string& path, const ModelTextureRequests& textures);

NAMESPACE_END
