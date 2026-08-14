/*
Lelegam fork — Ghost Mode (desktop).

Ghost Mode already suppresses read receipts, online status and typing
indicators (hooks in api_send_progress / api_updates / data_histories, gated on
Core::App().settings().ghostMode()). This module owns the *visible* half: while
it is on the app wears a dedicated dark violet "Ghost" palette, so incognito
state is never ambiguous.

The switch lives at the top of the folders side bar (Window::FiltersMenu),
directly above "All Chats".
*/
#pragma once

namespace Window {
class SessionController;
} // namespace Window

namespace Lelegam {

// Palette worn while Ghost Mode is on (embedded, see telegram.qrc).
inline constexpr auto kGhostThemePath = ":/gui/ghost.tdesktop-theme";

[[nodiscard]] bool GhostModeOn();

// Fires on every toggle, so UI (the side bar button) can follow along.
[[nodiscard]] rpl::producer<bool> GhostModeValue();

// Flip Ghost Mode: swap the theme, remember what to put back, and explain the
// change with a toast. `controller` may be null (then no toast is shown).
void ToggleGhostMode(Window::SessionController *controller);

} // namespace Lelegam
