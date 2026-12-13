#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Interactive Hardware Bring-up CLI following hardware/bringup_checklist.md.
 *        Runs when CONFIG_KX_BRINGUP_MODE=y.
 */
void kx_bringup_run(void);

#ifdef __cplusplus
}
#endif
