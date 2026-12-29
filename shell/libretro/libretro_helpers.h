// Portions Copyright 2026 The Hollycast Authors
#pragma once

#include <cstddef>
#include <cstring>

inline void clearSerializePadding(void *data, size_t bufferSize, size_t serializedSize)
{
	if (data != nullptr && serializedSize < bufferSize)
		std::memset(static_cast<unsigned char *>(data) + serializedSize, 0,
				bufferSize - serializedSize);
}
