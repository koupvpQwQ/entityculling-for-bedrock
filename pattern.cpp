#include "pattern.h"
#include <windows.h>
#include <vector>
#include <cstdlib>

static std::vector<int> ParsePattern(const char* s)
{
    std::vector<int> v;
    const char* p = s;
    while (*p) {
        while (*p == ' ') ++p;
        if (!*p) break;
        if (*p == '?') {
            v.push_back(-1);
            while (*p == '?') ++p;
        }
        else {
            v.push_back((int)strtoul(p, nullptr, 16));
            while (*p && *p != ' ') ++p;
        }
    }
    return v;
}

size_t CountPattern(void* moduleBase, const char* pattern, uintptr_t* firstHit)
{
    std::vector<int> pat = ParsePattern(pattern);
    if (pat.empty()) return 0;
    if (firstHit) *firstHit = 0;

    const uint8_t* base = (const uint8_t*)moduleBase;
    const IMAGE_DOS_HEADER* dos = (const IMAGE_DOS_HEADER*)base;
    const IMAGE_NT_HEADERS* nt = (const IMAGE_NT_HEADERS*)(base + dos->e_lfanew);
    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);

    size_t count = 0;
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        if (!(sec[i].Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        const uint8_t* s = base + sec[i].VirtualAddress;
        size_t len = sec[i].Misc.VirtualSize;
        if (len < pat.size()) continue;
        for (size_t j = 0; j + pat.size() <= len; ++j) {
            size_t k = 0;
            while (k < pat.size() && (pat[k] < 0 || s[j + k] == (uint8_t)pat[k])) ++k;
            if (k == pat.size()) {
                if (count == 0 && firstHit) *firstHit = (uintptr_t)(s + j);
                ++count;
            }
        }
    }
    return count;
}