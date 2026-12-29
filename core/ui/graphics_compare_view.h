/*
 * Portions Copyright 2026 The Hollycast Authors
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include "imgui.h"
#include <string>

namespace graphics_compare {

struct View
{
	struct Frame
	{
		ImTextureID texture {};
		float aspect = 1.f;
		std::string label;
	};
	enum class Mode { Vertical, Horizontal, Blend, A, B, C, Color, Sharpness, Edges };
	Mode mode = Mode::Vertical;
	// External bindings can temporarily show the opposite bank without changing the view.
	bool hold = false;
	void flip();
	char left = 'A', right = 'B';
	bool triple = false;
	void selectProfiles(int selection);
	int size() const { return triple ? 3 : 2; }
	char letter(int i) const { return i == 0 ? left : i == 1 ? right : 'C'; }
	int gain = 4;
	bool showingDifference() const { return mode == Mode::Color || mode == Mode::Sharpness || mode == Mode::Edges; }

	// The screen-space rectangle includes the toolbar. Texture ownership stays with the caller.
	void draw(const Frame (&frames)[3], ImVec2 position, ImVec2 area, bool compact, ImTextureID difference);

private:
	float split = 50.f;
	float cuts[2] { 100.f / 3, 200.f / 3 };
	float blend = 50.f;
	int zoom = 1;
	ImVec2 focus { 50.f, 50.f };
	int draggingSplit = -1;

	Mode nextFrame() const;
	bool toolbar(ImVec2 position, float width, bool canZoom);
};

} // namespace graphics_compare
