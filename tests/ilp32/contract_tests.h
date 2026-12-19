#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* Runs ILP32 / layout / endianness / pointer-widening contract checks.
 * Returns 1 on PASS, 0 on FAIL (details logged via MikuPan_DiagLog). */
int MikuPan_RunIlp32ContractTests(void);

#ifdef __cplusplus
}
#endif
