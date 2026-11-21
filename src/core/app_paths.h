#pragma once

#include <filesystem>

namespace slidal
{

std::filesystem::path covers_dir();
std::filesystem::path settings_file();
std::filesystem::path recent_searches_file();

} // namespace slidal
