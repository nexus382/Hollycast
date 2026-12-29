/*
 * Portions Copyright 2026 The Hollycast Authors
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "graphics_compare_view.h"
#include "graphics_help.h"
#include "imgui_internal.h"
#include "oslib/i18n.h"

#include <algorithm>
#include <cmath>

namespace graphics_compare {
using i18n::T;

namespace {

constexpr ImU32 colors[] = { IM_COL32(109, 225, 255, 255), IM_COL32(255, 198, 103, 255), IM_COL32(147, 239, 160, 255) };
constexpr float minShare = 3.f;
constexpr ImGuiSliderFlags sliderFlags = ImGuiSliderFlags_NoInput | ImGuiSliderFlags_NoRoundToFormat;

ImRect fit(const ImRect& area, float aspect)
{
	if (!std::isfinite(aspect) || aspect <= 0.f)
		return area;
	const ImVec2 half(std::min(area.GetWidth(), area.GetHeight() * aspect) * .5f,
			std::min(area.GetHeight(), area.GetWidth() / aspect) * .5f);
	return { area.GetCenter() - half, area.GetCenter() + half };
}

void badge(ImDrawList *draw, const ImRect& area, int index, char bank, const char *label, bool bottom = false)
{
	const char letter[] = { bank, 0 };
	const float gap = ImGui::GetFontSize() * .25f;
	const ImVec2 text = ImGui::CalcTextSize(letter);
	if (area.GetWidth() < text.x + 4 * gap || area.GetHeight() < text.y + 4 * gap)
		return;
	float width = text.x + 2 * gap;
	const float extra = label && *label ? gap + ImGui::CalcTextSize(label).x : 0.f;
	const bool showLabel = extra > 0 && width + extra + 2 * gap <= area.GetWidth();
	if (showLabel)
		width += extra;
	const ImVec2 pos(index ? area.Max.x - gap - width : area.Min.x + gap,
			bottom ? area.Max.y - text.y - 3 * gap : area.Min.y + gap);
	draw->AddRectFilled(pos, pos + ImVec2(width, text.y + 2 * gap), IM_COL32(8, 12, 18, 224), gap);
	draw->AddText(pos + ImVec2(gap, gap), colors[index], letter);
	if (showLabel)
		draw->AddText(pos + ImVec2(2 * gap + text.x, gap), IM_COL32_WHITE, label);
}

void divider(ImDrawList *draw, const ImRect& area, int axis, float cut, int index)
{
	ImVec2 start = area.Min;
	ImVec2 end = area.Max;
	start[axis] = end[axis] = cut;
	draw->AddLine(start, end, IM_COL32_BLACK, 3.f);
	draw->AddLine(start, end, IM_COL32_WHITE);
	const ImVec2 center = (start + end) * .5f;
	const float radius = std::min(ImGui::GetFontSize() * .65f, area.GetSize()[1 - axis] * .25f);
	draw->AddCircleFilled(center, radius, IM_COL32(8, 12, 18, 220));
	draw->AddCircle(center, radius, IM_COL32_WHITE);
	for (int sign : { -1, 1 })
	{
		ImVec2 tip = center;
		ImVec2 base = center;
		ImVec2 offset;
		tip[axis] += sign * radius * .69f;
		base[axis] += sign * radius * .2f;
		offset[1 - axis] = radius * .4f;
		draw->AddTriangleFilled(tip, base + offset, base - offset, colors[sign < 0 ? index : index + 1]);
	}
}

// All inspection panes sample the same screen-space rectangle, including when
// the profiles have different resolutions or aspect ratios.
void detail(ImDrawList *draw, ImTextureID texture, const ImRect& frame, const ImRect& source,
		const ImRect& pane, int index, char bank)
{
	draw->AddImage(texture, pane.Min, pane.Max, (source.Min - frame.Min) / frame.GetSize(),
			(source.Max - frame.Min) / frame.GetSize());
	draw->AddRect(pane.Min, pane.Max, colors[index]);
	badge(draw, pane, index, bank, nullptr);
}

} // namespace

void View::selectProfiles(int selection)
{
	triple = selection == 3;
	left = selection == 2 ? 'B' : 'A';
	right = selection == 0 || triple ? 'B' : 'C';
	if (triple || mode == Mode::C)
		mode = mode == Mode::Horizontal ? Mode::Horizontal : Mode::Vertical;
}

View::Mode View::nextFrame() const
{
	if (mode == Mode::B)
		return triple ? Mode::C : Mode::A;
	return mode == Mode::C ? Mode::A : Mode::B;
}

void View::flip()
{
	mode = nextFrame();
}

bool View::toolbar(ImVec2 position, float width, bool canZoom)
{
	const auto only = [](char bank) { return bank == 'A' ? T("A only") : bank == 'B' ? T("B only") : T("C only"); };
	const char *names[] = { T("Vertical split"), T("Horizontal split"), T("Blend"), only(left), only(right), only('C'),
			T("Color difference"), T("Sharpness"), T("Edge changes") };
	const char *flipText = T("Flip");
	const char *flipHelp = T("Cycle through the selected captures at full size.");
	const char *holdText = T("Hold");
	const float gap = ImGui::GetStyle().ItemSpacing.x;
	const float padding = ImGui::GetStyle().FramePadding.x * 2.f;
	const float height = ImGui::GetFrameHeight();
	const float zoomWidth = std::max(height, ImGui::CalcTextSize("4x").x + padding);
	float modeWidth = 0.f;
	for (const char *name : names)
		modeWidth = std::max(modeWidth, ImGui::CalcTextSize(name).x + padding + height);
	const float actionsWidth = ImGui::CalcTextSize(flipText).x + ImGui::CalcTextSize(holdText).x
			+ 2 * padding + gap + (canZoom ? gap + zoomWidth : 0.f);
	const float minSlider = std::max(3 * height, ImGui::CalcTextSize("A 100%").x + padding) * (triple ? 2.f : 1.f);
	const float available = width - actionsWidth - minSlider - 2 * gap;
	const bool narrow = available < std::min(modeWidth, 4 * height);
	bool peeking = false;
	auto actions = [&] {
		if (ImGui::Button(flipText))
			flip();
		graphics_help::tooltip(flipHelp);
		ImGui::SameLine();
		ImGui::Button(holdText);
		peeking = ImGui::IsItemActive();
		graphics_help::tooltip(T("Hold to see the next capture. Release to return."));
		if (canZoom)
		{
			ImGui::SameLine();
			const bool changeZoom = ImGui::Button(zoom == 1 ? "1x###zoom" : zoom == 2 ? "2x###zoom" : "4x###zoom",
					ImVec2(zoomWidth, 0));
			graphics_help::tooltip(zoom == 1 ? T("Magnify the same area in each capture at 2x. Move the pointer over the image or use the X and Y sliders.")
					: zoom == 2 ? T("Increase magnification to 4x for a closer look at each capture.")
					: T("Return to 1x and hide the magnified views."));
			if (changeZoom)
				zoom = zoom == 4 ? 1 : zoom * 2;
		}
	};

	// In a small live preview keep the slider on screen and move the other
	// buttons into the mode picker, where they remain reachable by gamepad.
	modeWidth = std::min(modeWidth, narrow ? width * .48f : available);
	const int index = static_cast<int>(mode);
	const char shortNames[][6] = { { left, ' ', '|', ' ', right }, { left, ' ', '/', ' ', right },
			{ left, ' ', '+', ' ', right }, { left }, { right }, { 'C' } };
	const char *compact = triple && mode == Mode::Vertical ? "A|B|C" : triple && mode == Mode::Horizontal ? "A/B/C"
			: mode == Mode::Color ? "RGB" : mode == Mode::Sharpness ? T("Detail") : mode == Mode::Edges ? T("Edges")
			: shortNames[index];
	const char *preview = ImGui::CalcTextSize(names[index]).x + padding + height <= modeWidth
			? names[index] : compact;
	ImGui::SetCursorScreenPos(position);
	ImGui::SetNextItemWidth(modeWidth);
	if (ImGui::BeginCombo("##mode", preview))
	{
		const auto onlyHelp = [](char bank) {
			return bank == 'A' ? T("Show the full capture from A.")
					: bank == 'B' ? T("Show the full capture from B.") : T("Show the full capture from C.");
		};
		const char *modeHelp[] = {
			T("Show the profiles from left to right. Drag a divider sideways."),
			T("Show the profiles from top to bottom. Drag a divider up or down."),
			T("Overlay both captures. Adjust the percentage to fade between them."),
			onlyHelp(left), onlyHelp(right), onlyHelp('C'),
			T("Highlight color differences between matching positions. Black pixels match exactly."),
			T("Compare fine detail. Cyan marks stronger local contrast in the first profile and amber marks stronger contrast in the second."),
			T("Show changes in edge strength or direction. Matching edges stay black.")
		};
		static_assert(IM_ARRAYSIZE(modeHelp) == IM_ARRAYSIZE(names));
		for (int i = 0; i < IM_ARRAYSIZE(names); ++i)
		{
			const auto option = static_cast<Mode>(i);
			if (triple ? (option == Mode::Blend || option > Mode::C) : option == Mode::C)
				continue;
			const bool selected = mode == option;
			if (ImGui::Selectable(names[i], selected))
				mode = option;
			if (selected)
				ImGui::SetItemDefaultFocus();
			graphics_help::tooltip(modeHelp[i]);
		}
		if (narrow)
		{
			ImGui::Separator();
			actions();
		}
		ImGui::EndCombo();
	}
	else
		graphics_help::tooltip(T("Choose a split or a full capture. Select a pair to blend or compare color, sharpness and edges."));
	ImGui::SameLine();
	const float sliderWidth = width - modeWidth - gap - (narrow ? 0.f : actionsWidth + gap);
	const bool single = mode == Mode::A || mode == Mode::B || mode == Mode::C;
	if (showingDifference())
	{
		ImGui::SetNextItemWidth(sliderWidth);
		ImGui::SliderInt("##gain", &gain, 1, 16, T("Gain %dx"), ImGuiSliderFlags_NoInput);
		graphics_help::tooltip(T("Increase gain to reveal small differences. Matching pixels stay black."));
	}
	else if (narrow && single)
	{
		if (ImGui::Button(flipText, ImVec2(sliderWidth, 0)))
			flip();
		graphics_help::tooltip(flipHelp);
	}
	else if (triple && !single)
	{
		const float half = (sliderWidth - gap) * .5f;
		ImGui::SetNextItemWidth(half);
		ImGui::SliderFloat("##firstShare", &cuts[0], minShare, cuts[1] - minShare, "A %.0f%%", sliderFlags);
		graphics_help::tooltip(T("Adjust the share of the split occupied by A. B fills the space between A and C."));
		ImGui::SameLine();
		ImGui::SetNextItemWidth(half);
		float third = 100.f - cuts[1];
		if (ImGui::SliderFloat("##thirdShare", &third, minShare, 100.f - cuts[0] - minShare, "C %.0f%%", sliderFlags))
			cuts[1] = 100.f - third;
		graphics_help::tooltip(T("Adjust the share of the split occupied by C. B fills the space between A and C."));
	}
	else
	{
		float full = mode == Mode::A ? 100.f : 0.f;
		ImGui::BeginDisabled(single);
		ImGui::SetNextItemWidth(sliderWidth);
		const char *format = left == 'A' ? "A %.0f%%" : "B %.0f%%";
		ImGui::SliderFloat("##amount", single ? &full : mode == Mode::Blend ? &blend : &split,
				0.f, 100.f, format, sliderFlags);
		if (single)
			graphics_help::tooltip(T("Choose a split or Blend to adjust how much of each capture is visible."));
		else if (mode == Mode::Blend)
			graphics_help::tooltip(T("Raise the percentage to make the first capture more visible over the second."));
		else
			graphics_help::tooltip(mode == Mode::Vertical
					? T("Move the divider right to reveal more of the first capture.")
					: T("Move the divider down to reveal more of the first capture."));
		ImGui::EndDisabled();
	}
	if (!narrow)
	{
		ImGui::SameLine();
		actions();
	}
	return peeking;
}

void View::draw(const Frame (&frames)[3], ImVec2 position, ImVec2 size, bool compact, ImTextureID difference)
{
	if (size.x < 1.f || size.y < 1.f)
		return;
	ImGui::PushID(this);
	ImGui::PushClipRect(position, position + size, true);
	ImDrawList *draw = ImGui::GetWindowDrawList();
	// The live-preview host can be transparent. Cover the running game even in
	// the gutters between controls and magnified crops.
	draw->AddRectFilled(position, position + size, IM_COL32_BLACK);
	const float height = ImGui::GetFrameHeight();
	const float gap = std::max(1.f, ImGui::GetFontSize() * .2f);
	const int count = this->size();
	const auto a = frames[0].texture;
	const auto b = frames[1].texture;
	const bool complete = a && b && (!triple || frames[2].texture);
	const bool controls = complete && size.x >= 4 * height && size.y >= 2 * height;
	const bool canZoom = controls && size.y >= 5 * height;
	ImRect canvas(position, position + size);
	bool peek = hold;
	if (controls)
	{
		canvas.Max.y -= height;
		draw->AddRectFilled(canvas.GetBL(), position + size, ImGui::GetColorU32(ImGuiCol_WindowBg));
		const auto previous = mode;
		peek |= toolbar(canvas.GetBL(), size.x, canZoom);
		if (previous != mode)
			difference = {};
		canvas.Max.y -= gap;
	}
	const bool inspect = canZoom && zoom > 1;
	float detailHeight = 0.f;
	if (inspect)
	{
		canvas.Max.y -= height;
		ImGui::SetCursorScreenPos(canvas.GetBL());
		const float half = (size.x - gap) * .5f;
		ImGui::SetNextItemWidth(half);
		ImGui::SliderFloat("##x", &focus.x, 0.f, 100.f, "X %.0f%%", sliderFlags);
		graphics_help::tooltip(T("Move the magnified area left or right in all captures."));
		ImGui::SameLine(0, gap);
		ImGui::SetNextItemWidth(half);
		ImGui::SliderFloat("##y", &focus.y, 0.f, 100.f, "Y %.0f%%", sliderFlags);
		graphics_help::tooltip(T("Move the magnified area up or down in all captures."));
		detailHeight = canvas.GetHeight() * .32f;
		canvas.Max.y -= detailHeight + 2 * gap;
	}

	ImRect image[3] { fit(canvas, frames[0].aspect) };
	ImRect bounds = image[0], common = image[0];
	for (int i = 1; i < count; ++i)
	{
		image[i] = fit(canvas, frames[i].aspect);
		bounds.Add(image[i]);
		common.ClipWith(image[i]);
	}
	const auto& frameA = image[0];
	const auto& frameB = image[1];
	const Mode shown = !complete ? Mode::Vertical : peek ? nextFrame() : mode;
	const bool divided = shown == Mode::Vertical || shown == Mode::Horizontal;
	const int axis = shown == Mode::Horizontal ? 1 : 0;
	const float paneWidth = (size.x - gap * (count - 1)) / count;
	const ImVec2 paneSize = ImMin(ImVec2(paneWidth, detailHeight), common.GetSize() * float(zoom));
	const ImVec2 cropSize = paneSize / float(zoom);
	const ImVec2 travel = common.GetSize() - cropSize;
	const auto cut = [&](int i) {
		return std::round(bounds.Min[axis] + bounds.GetSize()[axis] * (triple ? cuts[i] : split) * .01f);
	};
	if (divided || inspect)
	{
		ImGui::SetCursorScreenPos(canvas.Min);
		// Hollycast's button handling otherwise converts a long drag into scrolling.
		ImGui::InvisibleButton("##image", canvas.GetSize(), ImGuiButtonFlags_NoNavFocus);
		const ImVec2 mouse = ImGui::GetMousePos();
		const int nearest = triple && std::abs(mouse[axis] - cut(1)) < std::abs(mouse[axis] - cut(0)) ? 1 : 0;
		const bool nearDivider = divided && std::abs(mouse[axis] - cut(nearest)) < height * .5f;
		const bool onSplit = divided && (!inspect || nearDivider);
		if (ImGui::IsItemActivated())
			draggingSplit = onSplit ? nearest : -1;
		const bool dragging = ImGui::IsItemActive() && draggingSplit >= 0 && divided;
		const ImVec2 delta = ImGui::GetIO().MouseDelta;
		const bool moved = delta.x != 0.f || delta.y != 0.f;
		if (ImGui::IsMousePosValid(&mouse))
		{
			if (dragging)
			{
				const float amount = (mouse[axis] - bounds.Min[axis]) * 100.f / bounds.GetSize()[axis];
				if (!triple)
					split = std::clamp(amount, 0.f, 100.f);
				else if (draggingSplit == 0)
					cuts[0] = std::clamp(amount, minShare, cuts[1] - minShare);
				else
					cuts[1] = std::clamp(amount, cuts[0] + minShare, 100.f - minShare);
			}
			// A stationary cursor must not fight gamepad adjustments.
			else if (inspect && (ImGui::IsItemActive() || (moved && ImGui::IsItemHovered())))
				focus = ImClamp((mouse - common.Min - cropSize * .5f) * 100.f / ImMax(travel, ImVec2(1, 1)),
						ImVec2(0, 0), ImVec2(100, 100));
		}
		if (dragging || (!ImGui::IsItemActive() && ImGui::IsItemHovered() && onSplit))
			ImGui::SetMouseCursor(axis == 0 ? ImGuiMouseCursor_ResizeEW : ImGuiMouseCursor_ResizeNS);
		if (!ImGui::IsItemActive() && (nearDivider || inspect))
			graphics_help::tooltip(nearDivider ? T("Drag the divider to reveal more of either adjacent capture.")
					: T("Move the pointer to magnify this area in every capture."));
	}

	draw->PushClipRect(canvas.Min, canvas.Max, true);
	ImRect sides[3] { bounds, bounds, bounds };
	if (divided)
	{
		for (int i = 0; i < count - 1; ++i)
			sides[i].Max[axis] = sides[i + 1].Min[axis] = cut(i);
		for (int i = 0; i < count; ++i)
		{
			if (!frames[i].texture)
				continue;
			draw->PushClipRect(sides[i].Min, sides[i].Max, true);
			draw->AddImage(frames[i].texture, image[i].Min, image[i].Max);
			draw->PopClipRect();
		}
		for (int i = 0; i < count - 1; ++i)
			divider(draw, bounds, axis, cut(i), i);
	}
	else if (shown == Mode::Blend)
	{
		// Where B extends beyond A's letterbox, fade B against the black matte.
		const int alpha = static_cast<int>(blend * 2.55f + .5f);
		const bool outside = !frameA.Contains(frameB);
		if (outside)
		{
			draw->AddImage(b, frameB.Min, frameB.Max, { 0, 0 }, { 1, 1 }, IM_COL32(255, 255, 255, 255 - alpha));
			draw->PushClipRect(frameA.Min, frameA.Max, true);
		}
		draw->AddImage(b, frameB.Min, frameB.Max);
		if (outside)
			draw->PopClipRect();
		draw->AddImage(a, frameA.Min, frameA.Max, { 0, 0 }, { 1, 1 }, IM_COL32(255, 255, 255, alpha));
		sides[0].Max.x = sides[1].Min.x = bounds.GetCenter().x;
	}
	else if (shown == Mode::Color || shown == Mode::Sharpness || shown == Mode::Edges)
	{
		if (difference)
			draw->AddImage(difference, frameA.Min, frameA.Max);
		else
		{
			const char *message = T("Calculating difference...");
			draw->AddText(canvas.GetCenter() - ImGui::CalcTextSize(message) * .5f, IM_COL32_WHITE, message);
		}
		sides[0].Max.x = sides[1].Min.x = bounds.GetCenter().x;
	}
	const int single = shown == Mode::A ? 0 : shown == Mode::B ? 1 : shown == Mode::C ? 2 : -1;
	if (single >= 0)
		draw->AddImage(frames[single].texture, image[single].Min, image[single].Max);
	for (int i = 0; i < count; ++i)
		if (single < 0 || single == i)
			badge(draw, sides[i], i, letter(i), compact ? nullptr : frames[i].label.c_str(),
					shown == Mode::Horizontal && i == count - 1);
	draw->PopClipRect();

	if (inspect && paneSize.x > 0.f && paneSize.y > 0.f)
	{
		const ImVec2 start = common.Min + travel * (focus * .01f);
		const ImRect source(start, start + cropSize);
		draw->AddRect(source.Min, source.Max, IM_COL32_BLACK, 0.f, 0, 3.f);
		draw->AddRect(source.Min, source.Max, IM_COL32_WHITE);
		const float width = count * paneSize.x + (count - 1) * gap;
		ImVec2 pos(canvas.GetCenter().x - width * .5f, canvas.Max.y + gap);
		for (int i = 0; i < count; ++i)
		{
			detail(draw, frames[i].texture, image[i], source, { pos, pos + paneSize }, i, letter(i));
			pos.x += paneSize.x + gap;
		}
	}
	ImGui::PopClipRect();
	ImGui::PopID();
	ImGui::SetCursorScreenPos(position);
	ImGui::Dummy(size);
}

} // namespace graphics_compare
