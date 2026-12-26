// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// SPDX-FileCopyrightText: Copyright (c) 2026 CreationTV
// Required by LeviLamina's unified allocator check: export the marker and route
// all global new/delete calls in this DLL through LeviLamina's allocator.
#define LL_MEMORY_OPERATORS

#include "ll/api/memory/MemoryOperators.h" // IWYU pragma: keep
