#pragma once
#include <windows.h>

namespace cull
{
    struct Opt
    {
        volatile LONG dist;    
        volatile LONG occ;      
        volatile LONG radius;  
    };
    inline Opt g_mob{ 0, 0, 48 };
    inline Opt g_be{ 0, 0, 48 };
}