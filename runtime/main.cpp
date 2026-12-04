// Hybrid entry point: set up guest memory, load the 360 image, run the
// game's own entry point (_xstart) on a guest thread.
#include "rt.h"
#include <stdlib.h>

#ifndef HYBRID_TITLE_ID
#define HYBRID_TITLE_ID "SMBH00001"
#endif
#define USRDIR "/dev_hdd0/game/" HYBRID_TITLE_ID "/USRDIR/"

int main(int, char**)
{
    rt::log("Super Meat Boy hybrid: recompiled 360 code (%08X..%08X)",
            (uint32_t)PPC_CODE_BASE, (uint32_t)(PPC_CODE_BASE + PPC_CODE_SIZE));
    if (!rt::memoryInit())
        rt::fatal("can't allocate %u MB for guest memory", rt::kArenaMin >> 20);

    uint32_t entry = 0;
    if (!rt::loadImage(USRDIR "default_plain.xex", entry))
        rt::fatal("put default_plain.xex (tools/xex_uncompress.py) in " USRDIR);

    rt::checkDebugSwitches();
    rt::gfxInit();
    rt::runMainThread(entry);
    rt::log("main thread finished; heap used %u KB", rt::heapUsed() >> 10);
    return 0;
}
