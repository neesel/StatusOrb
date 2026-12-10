#include <assert.h>
#include <stdio.h>

#include "ota_version.h"

int main(void)
{
    assert(ota_version_newer("1.1.8", "1.1.7"));
    assert(ota_version_newer("1.1.10", "1.1.9"));
    assert(ota_version_newer("1.2.0", "1.1.99"));
    assert(ota_version_newer("2.0.0", "1.99.99"));
    assert(!ota_version_newer("1.1.7", "1.1.7"));
    assert(!ota_version_newer("1.1.6", "1.1.7"));
    assert(!ota_version_newer("1.01.8", "1.1.7"));
    assert(!ota_version_newer("1.1.8-beta", "1.1.7"));
    assert(!ota_version_newer("1.1.8", "unknown"));
    assert(!ota_version_newer("1.1.99999999999", "1.1.7"));
    puts("OTA version policy tests passed");
    return 0;
}
