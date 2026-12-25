// The native test program. Tests register themselves (see ../support/registry.h).
#include <unity.h>

#include "../support/registry.h"

void setUp() {}
void tearDown() {}

int main(int, char**)
{
    UNITY_BEGIN();
    testreg::runAll();
    return UNITY_END();
}
