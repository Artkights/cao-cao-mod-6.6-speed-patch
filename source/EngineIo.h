#pragma once
#include <stdint.h>
#include <stddef.h>

// Narrow read/write surface used by the legacy (6.4) byte-patch module so it
// shares the engine's page-protection handling and journal semantics instead
// of duplicating VirtualProtect logic.
bool EngineReadRange(uintptr_t address, void* buffer, size_t length);
bool EngineWriteProtectedRange(uintptr_t address, const void* bytes, size_t length,
    bool executable);
