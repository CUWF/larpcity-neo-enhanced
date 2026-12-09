// The settings menu's host (larp/hle/settings_menu.h): see menu_host.cpp.
#pragma once

namespace larp::app {

// Before the settings file is loaded (`hle::settings::load` gives the
// first-person view its value through it).
void install_menu_host();

}  // namespace larp::app
