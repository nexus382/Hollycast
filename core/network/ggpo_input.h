/*
	Copyright 2021 flyinghead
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
#include "input/gamepad.h"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace ggpo
{
// Protocol 11 carries the pressure of both Dreamcast triggers on every frame.
constexpr std::uint32_t DREAMCAST_SESSION_PROTOCOL_VERSION = 11;

enum class ButtonLayout { Dreamcast, Arcade, ExtendedArcade };

#pragma pack(push, 1)
struct Inputs
{
	std::uint32_t kcode:20;
	// Protocol 8 uses the low four bits for mouse buttons and the high eight
	// for keyboard modifiers. Extended arcade games reuse this space.
	std::uint32_t auxiliary:12;

	union {
		struct {
			std::uint8_t x;
			std::uint8_t y;
			std::uint8_t leftTrigger;
			std::uint8_t rightTrigger;
		} analog;
		struct {
			std::int16_t x;
			std::int16_t y;
		} absPos;
		struct {
			std::int16_t x;
			std::int16_t y;
			std::int16_t wheel;
		} relPos;
		std::uint8_t keys[6];
	} u;

	// Arcade triggers occupy wire bits 18 and 19 even though the local kcode
	// now uses those positions for buttons 9 and 10.
	static constexpr std::uint32_t TriggerLeft = 1u << 18;
	static constexpr std::uint32_t TriggerRight = 1u << 19;
	static constexpr std::uint32_t BaseMask = TriggerLeft - 1;
	static constexpr std::uint32_t ExtraMask = ((DC_BTN_BITMAPPED_LAST << 1) - 1) >> 18;
	static_assert(DC_BTN_9 == TriggerLeft && ExtraMask < (1u << 12));

	void setButtons(ButtonLayout layout, std::uint32_t released, std::uint16_t left, std::uint16_t right)
	{
		const std::uint32_t pressed = ~released;
		kcode = pressed & BaseMask;
		auxiliary = layout == ButtonLayout::ExtendedArcade ? (pressed >> 18) & ExtraMask : 0;
		if (layout == ButtonLayout::Dreamcast)
			setDreamcastTriggers(left, right);
		else
		{
			if (left >= 0x4000)
				kcode |= TriggerLeft;
			if (right >= 0x4000)
				kcode |= TriggerRight;
		}
	}

	std::uint32_t getButtons(ButtonLayout layout, std::uint16_t& left, std::uint16_t& right) const
	{
		std::uint32_t pressed = kcode & BaseMask;
		if (layout == ButtonLayout::Dreamcast)
			getDreamcastTriggers(left, right);
		else
		{
			left = (kcode & TriggerLeft) ? 0xffff : 0;
			right = (kcode & TriggerRight) ? 0xffff : 0;
			if (layout == ButtonLayout::ExtendedArcade)
				pressed |= (auxiliary & ExtraMask) << 18;
		}
		return ~pressed;
	}

	// A stall can accumulate more movement than a single signed wire value.
	// Leave any excess in the accumulator for the next accepted input.
	void setMouseDeltas(float x, float y, float wheel)
	{
		const auto sample = [](float delta) {
			return static_cast<std::int16_t>(std::clamp(std::round(delta), -32768.f, 32767.f));
		};
		u.relPos = { sample(x), sample(y), sample(wheel) };
	}

	// Maple exposes the upper eight bits of each trigger to Dreamcast games.
	void setDreamcastTriggers(std::uint16_t left, std::uint16_t right)
	{
		u.analog.leftTrigger = left >> 8;
		u.analog.rightTrigger = right >> 8;
	}

	void getDreamcastTriggers(std::uint16_t& left, std::uint16_t& right) const
	{
		left = u.analog.leftTrigger * 0x101;
		right = u.analog.rightTrigger * 0x101;
	}
};
static_assert(sizeof(Inputs) == 10, "wrong Inputs size");
#pragma pack(pop)

// Always include both triggers, even when the user disables the stick axes.
constexpr std::size_t DreamcastInputSize = offsetof(Inputs, u) + sizeof(Inputs::u.analog);
static_assert(DreamcastInputSize == 8);
}
