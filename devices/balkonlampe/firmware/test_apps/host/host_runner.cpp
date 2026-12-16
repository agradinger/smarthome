// Host runner for the Unity tests in test_apps/lamp_core/main/test_*.c (MSVC, C++20).
// Every test file is its own translation unit with host_unity.h force-included.
#include <vector>

#include "host_unity.h"

struct HostTest {
    const char *name;
    host_test_fn fn;
    const char *file;
    int line;
};

static std::vector<HostTest> &tests()
{
    static std::vector<HostTest> v;
    return v;
}

int host_register(const char *name, host_test_fn fn, const char *file, int line)
{
    tests().push_back({ name, fn, file, line });
    return (int)tests().size();
}

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

int main()
{
    UnityBegin("lamp_core");
    for (const HostTest &t : tests()) {
        Unity.TestFile = t.file;
        UnityDefaultTestRun(t.fn, t.name, t.line);
    }
    return UnityEnd() == 0 ? 0 : 1;
}
