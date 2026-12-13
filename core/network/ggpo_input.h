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
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace ggpo
{
// Protocol 11 carries the pressure of both Dreamcast triggers on every frame.
constexpr std::uint32_t DREAMCAST_SESSION_PROTOCOL_VERSION = 11;

#pragma pack(push, 1)
struct Inputs
{
	std::uint32_t kcode:20;
	std::uint32_t mouseButtons:4;
	std::uint32_t kbModifiers:8;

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
