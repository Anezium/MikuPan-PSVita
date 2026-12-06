#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void MikuPan_PowerInit(void);
void MikuPan_PowerShutdown(void);
uint32_t MikuPan_PowerGetResumeEpoch(void);
int MikuPan_PowerIsSuspended(void);

#ifdef __cplusplus
}
#endif
