#include "player/videodec2_probe_ps4.h"

#include <orbis/Sysmodule.h>
#include <orbis/libkernel.h>

#include <cstdio>
#include <iterator>

#include "app/log.h"

namespace player {
namespace {

// Logged before and after: if the console hangs here, the log shows where.
int load(const char* path) {
    app::logf("videodec2: loading %s", path);
    const int rc =
        static_cast<int>(sceKernelLoadStartModule(path, 0, nullptr, 0, nullptr, nullptr));
    app::logf("videodec2:   -> 0x%08X", static_cast<unsigned>(rc));
    return rc;
}

}  // namespace

std::string probe_videodec2() {
    // Libraries the decoder depends on. Failures only matter if it then fails.
    app::logf("videodec2: loading VdecCore through sysmodule");
    app::logf("videodec2:   -> 0x%08X",
              static_cast<unsigned>(sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_VDECCORE)));
    app::logf("videodec2: loading Videodec2 through sysmodule");
    const int sysmodule = sceSysmoduleLoadModule(ORBIS_SYSMODULE_VIDEODEC2);
    app::logf("videodec2:   -> 0x%08X", static_cast<unsigned>(sysmodule));

    if (sysmodule < 0)
        for (const char* path :
             {"/system/common/lib/libSceVdecCore.sprx", "/system/common/lib/libSceVdecSavc.sprx",
              "/system/common/lib/libSceVdecSavc2.sprx", "/system/common/lib/libSceVdecwrap.sprx"})
            load(path);

    // Needed even when sysmodule loaded it: only this returns a handle.
    int module = load("/system/common/lib/libSceVideodec2.sprx");
    if (module < 0) module = load("libSceVideodec2.sprx");

    char text[128];
    if (module < 0) {
        std::snprintf(text, sizeof text, "Videodec2: %s (sysmodule 0x%08X, file 0x%08X)",
                      sysmodule < 0 ? "NOT AVAILABLE" : "loaded, functions not checked",
                      static_cast<unsigned>(sysmodule), static_cast<unsigned>(module));
    } else {
        constexpr const char* kFunctions[] = {
            "sceVideodec2QueryComputeMemoryInfo", "sceVideodec2AllocateComputeQueue",
            "sceVideodec2ReleaseComputeQueue",    "sceVideodec2QueryDecoderMemoryInfo",
            "sceVideodec2CreateDecoder",          "sceVideodec2DeleteDecoder",
            "sceVideodec2Decode",                 "sceVideodec2Flush",
            "sceVideodec2Reset"};
        int found = 0;
        for (const char* name : kFunctions) {
            void* address = nullptr;
            const int rc = sceKernelDlsym(module, name, &address);
            if (rc >= 0 && address) ++found;
            else app::logf("videodec2: %s missing, 0x%08X", name, static_cast<unsigned>(rc));
        }
        const int total = static_cast<int>(std::size(kFunctions));
        std::snprintf(text, sizeof text, "Videodec2: %s (%d/%d functions, sysmodule 0x%08X, file 0x%08X)",
                      found == total ? "can be loaded" : "INCOMPLETE", found, total,
                      static_cast<unsigned>(sysmodule), static_cast<unsigned>(module));
    }
    app::logf("%s", text);
    return text;
}

}  // namespace player
