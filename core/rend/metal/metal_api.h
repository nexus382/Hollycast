// Copyright 2026 The Hollycast Authors
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once
class Renderer;
// Standalone Apple mobile frontends pass their borrowed CAMetalLayer as window.
void metalCreateContext(void *window, void *display);
Renderer *rend_Metal();
Renderer *rend_Metal_OIT();
bool metalIsAvailable();
bool metalSupportsPerPixel();
bool metalSupportsSpatialFX();
bool metalSupportsTemporalFX();
