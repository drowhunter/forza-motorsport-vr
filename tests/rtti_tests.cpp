// rtti::FindVTables / ClassNameOf against this test executable's own RTTI.
#include <windows.h>

#include <cstdio>
#include <cstring>

#include "common/rtti.h"

namespace probe {
struct RttiProbeBase {
    virtual ~RttiProbeBase() = default;
    virtual int Value() const { return 1; }
};
struct RttiProbeSecond {
    virtual ~RttiProbeSecond() = default;
    virtual int Other() const { return 2; }
};
struct RttiProbeDerived : RttiProbeBase, RttiProbeSecond {
    int Value() const override { return 3; }
    int Other() const override { return 4; }
};
}  // namespace probe

int g_failures = 0;
void Check(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        ++g_failures;
    }
}

int main() {
    volatile auto* object = new probe::RttiProbeDerived;
    const HMODULE self = ::GetModuleHandleW(nullptr);

    std::vector<const char*> names;
    const auto tables = fmvr::rtti::FindVTables(self, "RttiProbeDerived", &names);
    Check(tables.size() == 2, "derived class has two vtables (two bases)");
    bool sawPrimary = false, sawSecondary = false;
    for (size_t i = 0; i < tables.size(); ++i) {
        Check(std::strstr(names[i], "RttiProbeDerived@probe") != nullptr, "decorated name");
        const void* actual =
            *reinterpret_cast<const void* const*>(reinterpret_cast<const char*>(
                const_cast<probe::RttiProbeDerived*>(object)) + tables[i].objectOffset);
        Check(actual == tables[i].table, "table matches the live object's pointer");
        sawPrimary |= tables[i].objectOffset == 0;
        sawSecondary |= tables[i].objectOffset == sizeof(void*);
    }
    Check(sawPrimary && sawSecondary, "both object offsets found");

    const char* name = fmvr::rtti::ClassNameOf(self, const_cast<probe::RttiProbeDerived*>(object));
    Check(name != nullptr && std::strstr(name, "RttiProbeDerived") != nullptr, "ClassNameOf");
    int notAnObject = 0;
    Check(fmvr::rtti::ClassNameOf(self, &notAnObject) == nullptr, "non-object rejected");
    Check(fmvr::rtti::ClassNameOf(self, reinterpret_cast<void*>(0x10)) == nullptr,
          "unreadable rejected");
    Check(fmvr::rtti::FindVTables(self, "NoSuchClassAnywhere").empty(), "absent class");

    delete const_cast<probe::RttiProbeDerived*>(object);
    std::printf(g_failures == 0 ? "rtti tests passed\n" : "%d rtti test(s) failed\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
