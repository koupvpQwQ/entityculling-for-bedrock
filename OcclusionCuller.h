#pragma once
#include <cstdint>

namespace occ
{
    void Start();

    void SetViewApprox(const float p[3]);

    bool IsHidden(uintptr_t key, const float box[6]);

    void Stats(uint32_t& rays, uint32_t& hidden, uint32_t& tested);

    bool IsOpaqueAt(int wx, int wy, int wz);

    bool GetEye(float out[3]);
}