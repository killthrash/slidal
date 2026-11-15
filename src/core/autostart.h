#pragma once

namespace slidal::autostart {

// Current per-user launch-at-login state, read from the OS registration.
[[nodiscard]] bool enabled();

// Registers or removes slidal as a launch-at-login application. The OS
// registry stays the single source of truth; enabled() after a failed
// call reflects reality, so callers can re-read to self-correct.
void set_enabled(bool enable);

} // namespace slidal::autostart
