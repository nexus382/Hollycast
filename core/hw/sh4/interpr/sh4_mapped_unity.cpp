// Portions Copyright 2026 The Hollycast Authors
// Place the canonical opcode definitions in the same translation unit as
// mapped dispatch. Their standalone objects must not also be linked.
#include "sh4_opcodes.cpp"
#if defined(HOLLYCAST_JITLESS) && !defined(STRICT_MODE)
#include "sh4_integer_groups.h"
#endif
#undef GetN
#undef GetM
#include "sh4_fpu.cpp"
#ifndef STRICT_MODE
#define HOLLYCAST_SH4_MAPPED_UNITY
#endif
#include "sh4_interpreter.cpp"
