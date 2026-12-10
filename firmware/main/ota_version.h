#pragma once

#include <stdbool.h>

bool ota_version_newer(const char *candidate, const char *running);
