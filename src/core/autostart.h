#pragma once

namespace slidal::autostart
{

// Current per-user launch-at-login state, as last confirmed by the OS.
[[nodiscard]] bool enabled();

// Registers or removes Slidal as a launch-at-login application.
// On Linux this can wait for a portal response, so call it off the UI thread.
void set_enabled(bool enable);

} // namespace slidal::autostart
