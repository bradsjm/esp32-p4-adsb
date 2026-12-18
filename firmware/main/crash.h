#pragma once
#include "cJSON.h"

// Collect retained evidence before starting either service.
void crash_prepare(void);
// Save the last panic after settings initialize NVS.
void crash_load(void);
// Report the last captured crash independently of the current reset reason.
void crash_report(cJSON *doc);
