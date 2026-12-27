#ifndef ECHO_PATCH_LOADER_H
#define ECHO_PATCH_LOADER_H

#ifdef __cplusplus
extern "C" {
#endif

/* Scan $ECHO_MODS_DIR/<mod>/patches/ (.ini files) for enabled mods and apply
 * validated guest memory patches (addr + expected original bytes -> new bytes).
 * Safe no-op when no patches exist or when ECHO_PATCHES=0. */
void patch_loader_init(void);

int patch_loader_applied_count(void);

#ifdef __cplusplus
}
#endif

#endif /* ECHO_PATCH_LOADER_H */
