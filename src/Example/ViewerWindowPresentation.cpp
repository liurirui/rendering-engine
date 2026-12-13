#include "ViewerWindowPresentation.h"

#include <fstream>
#include <stdexcept>

namespace realtimerenderingengine {

void writeViewerWindowSnapshot(const std::filesystem::path& path, glm::ivec2 size,
    const std::vector<std::uint8_t>& rgb) {
    if (size.x <= 0 || size.y <= 0 || rgb.size() != std::size_t(size.x) * size.y * 3)
        throw std::runtime_error("Viewer window snapshot has an invalid framebuffer size.");
    std::ofstream output(path, std::ios::binary);
    output << "P6\n" << size.x << " " << size.y << "\n255\n";
    output.write(reinterpret_cast<const char*>(rgb.data()), static_cast<std::streamsize>(rgb.size()));
    output.close();
    if (!output) throw std::runtime_error("Could not write Viewer window snapshot. path=" + path.u8string());
}

}
