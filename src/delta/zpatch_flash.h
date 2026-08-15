/*
 * Flash-backed entry points for the ZPAT applier.
 *
 * Everything here assumes the standard MCUboot slot layout plus a third
 * `patch_partition` for staging; see boards/ for the layouts and
 * docs/requirements.md for why the third area is not optional.
 */

#ifndef ZPATCH_FLASH_H_
#define ZPATCH_FLASH_H_

#include "zpatch.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Reconstruct the image described by the staged patch into the secondary slot.
 *
 * Validates the patch header and confirms the base image matches before the
 * secondary slot is erased, so a patch meant for a different build is rejected
 * without destroying the fallback image.
 *
 * On success the secondary slot holds a complete image, but nothing has been
 * marked bootable - call boot_request_upgrade() separately once you are
 * satisfied. Returns 0 on success, a ZPATCH_ERR_* code on format or content
 * failure, or a negative errno from the flash layer.
 */
int zpatch_flash_apply (void);

/*
 * Cheap check for "is there something that looks like a patch staged?", by
 * probing for the magic at offset 0. Returns 1 if present, 0 if not, negative
 * errno if the staging partition could not be read.
 *
 * This only looks at four bytes; a positive result says a patch is staged, not
 * that it is valid or applicable to this image.
 */
int zpatch_flash_stage_is_present (void);

/* Erase the staging partition, e.g. after a patch has been applied or rejected. */
int zpatch_flash_stage_erase (void);

#ifdef __cplusplus
}
#endif

#endif /* ZPATCH_FLASH_H_ */
