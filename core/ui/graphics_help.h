// Portions Copyright 2026 The Hollycast Authors
#pragma once

#include "imgui.h"

#include <algorithm>
#include <cstddef>

namespace graphics_help
{
// Settings rows intentionally overlap their labels and value widgets. Disabled
// rows may never own HoveredId, but their explanation should still be available.
inline void tooltip(const char *text)
{
	if (!text || !*text || !ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip
			| ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_AllowWhenOverlappedByItem))
		return;
	if (ImGui::BeginTooltip())
	{
		const float width = std::min(30.f * ImGui::GetFontSize(), 0.8f * ImGui::GetIO().DisplaySize.x);
		ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
		ImGui::TextUnformatted(text);
		ImGui::PopTextWrapPos();
		ImGui::EndTooltip();
	}
}

// The standard Combo helper hides the individual rows from its caller.
template<std::size_t N>
bool combo(const char *label, int& current, const char *const (&labels)[N], const char *help,
		const char *const (&optionHelp)[N])
{
	const char *preview = current >= 0 && current < static_cast<int>(N) ? labels[current] : "";
	if (!ImGui::BeginCombo(label, preview))
	{
		tooltip(help);
		return false;
	}
	bool changed = false;
	for (int i = 0; i < static_cast<int>(N); i++)
	{
		ImGui::PushID(i);
		const bool selected = current == i;
		if (ImGui::Selectable(labels[i], selected) && !selected)
		{
			current = i;
			changed = true;
		}
		if (selected)
			ImGui::SetItemDefaultFocus();
		tooltip(optionHelp[i]);
		ImGui::PopID();
	}
	ImGui::EndCombo();
	return changed;
}
}
