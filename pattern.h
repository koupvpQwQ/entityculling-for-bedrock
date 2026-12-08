#pragma once
#include <cstddef>
#include <cstdint>

size_t CountPattern(void* moduleBase, const char* pattern, uintptr_t* firstHit);