// SPDX-License-Identifier: GPL-2.0-or-later
#include "save_editor_cases.h"
#include <cstdio>

int main()
{
	using namespace vmu_editor_test;
	try {
		allocation();
		damaged();
		packages();
		manualBackups();
		restoreBackups();
		automaticBackups();
		transactions();
		pairedPublication();
	} catch (const std::exception& e) {
		std::fprintf(stderr, "%s\n", e.what());
		return 1;
	}
	return 0;
}
