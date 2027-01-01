/*
	Copyright 2024 flyinghead
	Portions Copyright 2026 The Hollycast Authors

	This file is part of Flycast.

    Flycast is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 2 of the License, or
    (at your option) any later version.

    Flycast is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with Flycast.  If not, see <https://www.gnu.org/licenses/>.
*/
#pragma once
#include "types.h"
#include <memory>
#include <vector>
#include <string>

#ifdef HOLLYCAST_APK_ASSETS
struct AAssetManager;
#endif

namespace resource
{

#ifdef HOLLYCAST_APK_ASSETS
void setAssetManager(AAssetManager *manager);
#endif

std::unique_ptr<u8[]> load(const std::string& path, size_t& size);
std::vector<std::string> listDirectory(const std::string& path);
// Full resource paths of embedded files beneath a directory; no host filesystem IO.
std::vector<std::string> listFiles(const std::string& path);

}
