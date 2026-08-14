/*
Lelegam fork — Ghost Mode (desktop). See lelegam_ghost_mode.h.
*/
#include "lelegam/lelegam_ghost_mode.h"

#include "core/application.h"
#include "core/core_settings.h"
#include "window/themes/window_theme.h"
#include "window/window_session_controller.h"

namespace Lelegam {
namespace {

rpl::event_stream<bool> &Changes() {
	static auto result = rpl::event_stream<bool>();
	return result;
}

void ApplyGhostTheme() {
	// Ghost is a dark palette, so it always ends up with night mode on. If we
	// are already in night mode the flag needs no change and swapping the theme
	// is enough; otherwise ToggleNightMode() flips the flag *and* applies our
	// path in one step.
	if (Window::Theme::IsNightMode()) {
		Window::Theme::Apply(QString(kGhostThemePath));
	} else {
		Window::Theme::ToggleNightMode(QString(kGhostThemePath));
	}
	Window::Theme::KeepApplied();
}

void RestorePreviousTheme() {
	const auto &settings = Core::App().settings();
	const auto path = settings.ghostPrevTheme();
	// Enabling Ghost Mode always leaves night mode on, so we are always coming
	// back *from* night here.
	if (settings.ghostPrevNightMode()) {
		Window::Theme::Apply(path.isEmpty()
			? Window::Theme::NightThemePath()
			: path);
	} else {
		Window::Theme::ToggleNightMode(path);
	}
	Window::Theme::KeepApplied();
}

void ShowToast(Window::SessionController *controller, bool on) {
	if (!controller) {
		return;
	}
	controller->showToast(on
		? u"Ghost Mode on — read receipts, typing and your online status are hidden."_q
		: u"Ghost Mode off — you're visible again."_q);
}

} // namespace

bool GhostModeOn() {
	return Core::App().settings().ghostMode();
}

rpl::producer<bool> GhostModeValue() {
	return rpl::single(GhostModeOn()) | rpl::then(Changes().events());
}

void ToggleGhostMode(Window::SessionController *controller) {
	auto &settings = Core::App().settings();
	const auto on = !settings.ghostMode();
	settings.setGhostMode(on);

	if (on) {
		// Remember what to put back. Cloud themes are restored by palette path
		// only — close enough, and it never leaves the user stranded.
		settings.setGhostPrevTheme(
			Window::Theme::Background()->themeObject().pathAbsolute,
			Window::Theme::IsNightMode());
		// Following the system dark mode would fight Ghost Mode for the theme,
		// so stand it down (same thing tdesktop's own night-mode confirmation
		// box does when the user accepts it).
		settings.setSystemDarkModeEnabled(false);
	}
	Core::App().saveSettingsDelayed();

	if (on) {
		ApplyGhostTheme();
	} else {
		RestorePreviousTheme();
	}

	Changes().fire_copy(on);
	ShowToast(controller, on);
}

} // namespace Lelegam
