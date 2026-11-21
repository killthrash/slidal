#pragma once

#include <functional>

namespace slidal
{

using Dispatcher = std::function<void(std::function<void()>)>;

} // namespace slidal
