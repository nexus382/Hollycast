/*
	Portions Copyright 2026 The Hollycast Authors
*/
#pragma once
#include "ta_ctx.h"
#if defined(TARGET_IPHONE)
#include <TargetConditionals.h>
#if TARGET_OS_SIMULATOR
void spg_recordDisplayScene();
#endif
#endif

extern bool SH4FastEnough;

bool spg_Init();
void spg_Term();
void spg_Reset(bool Manual);
void spg_Serialize(Serializer& ser);
void spg_Deserialize(Deserializer& deser);

void CalculateSync();
void read_lightgun_position(int x, int y);
void scheduleRenderDone(TA_context *cntx);
void rescheduleSPG();
u32 spg_getFrameCycles();
float spg_getSh4ExecutionRate();
