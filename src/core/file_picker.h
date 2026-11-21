#pragma once

#include <string>

namespace slidal
{

enum class file_pick_status { picked,
                              cancelled,
                              failed };

struct FilePickResult {
    file_pick_status status{file_pick_status::cancelled};
    std::string path;
    std::string error;
};

FilePickResult pick_image_file(void *owner_window);

} // namespace slidal
