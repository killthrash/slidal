#pragma once

#include <slint.h>

#include <functional>

namespace slidal
{

inline void dispatch_to_ui(std::function<void()> fn)
{
    slint::invoke_from_event_loop(std::move(fn));
}

} // namespace slidal
