#pragma once
#include <stdint.h>
#include <vector>

namespace rt {

struct XexInfo
{
    uint32_t stackSize = 0x40000;
    uint32_t tlsSlots = 0;
    uint32_t tlsRawData = 0;
    uint32_t tlsDataSize = 0;
    uint32_t tlsRawSize = 0;
};
extern XexInfo g_xex;

// kernel_data.cpp: guest address for a kernel/xam variable import
uint32_t kernelVariable(const char* library, uint32_t ordinal);

} // namespace rt
