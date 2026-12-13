// Portions Copyright 2026 The Hollycast Authors
#pragma once

#include "achievements/achievements.h"
#include "community_cheats.h"

#include <optional>

struct InspectorNotes
{
	std::vector<achievements::CodeNote> ra;
	std::vector<CommunityCodeNote> hollycast;
	std::string raError, hollycastError;
	bool loading = false;
};

const InspectorNotes& inspectCodeNotes(unsigned generation, bool refresh);
GameIdentity currentInspectorRelease();
const GameIdentity& inspectorNotesRelease();
bool submitInspectorNote(const CommunityCodeNote& note);
std::optional<u32> drawInspectorNotes(unsigned generation, std::optional<u32> selected, u32 ramSize);
