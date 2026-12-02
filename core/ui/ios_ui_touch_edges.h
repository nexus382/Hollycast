// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "imgui.h"

#include <cfloat>

#include <mutex>
#include <vector>

// UIKit can deliver a down and up before the next UI frame. Keep each edge
// and its coordinates so ImGui's own input queue can deliver both in order.
class IosUiTouchEdges
{
public:
	void setActive(bool active)
	{
		std::lock_guard lock(mutex);
		this->active = active;
		if (!active)
			edges.clear();
	}

	void record(const ImVec2& position, bool pressed)
	{
		std::lock_guard lock(mutex);
		if (active)
			edges.push_back({position, pressed});
	}

	void submit(ImGuiIO& io, const ImVec2& displaySize)
	{
		std::lock_guard lock(mutex);
		for (const Edge& edge : edges)
		{
			const ImVec2& position = edge.position;
			const bool inDisplay = position.x >= 0 && position.x < displaySize.x
				&& position.y >= 0 && position.y < displaySize.y;
			io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
			io.AddMousePosEvent(inDisplay ? position.x : -FLT_MAX, inDisplay ? position.y : -FLT_MAX);
			io.AddMouseButtonEvent(ImGuiMouseButton_Left, edge.pressed);
		}
		edges.clear();
	}

private:
	struct Edge
	{
		ImVec2 position;
		bool pressed;
	};

	std::mutex mutex;
	std::vector<Edge> edges;
	// Initial GuiState is Main.
	bool active = true;
};
