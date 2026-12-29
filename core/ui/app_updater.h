// Portions Copyright 2026 The Hollycast Authors
#pragma once
#include <string>

namespace app_updates {
const std::string& currentVersion();
// Called on the UI thread after ImGui::NewFrame; startup results wait for an idle library.
void draw(bool idle);
void open();
void stop();
}
