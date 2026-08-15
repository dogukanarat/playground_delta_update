/*
 * Flash-backed entry points for the DLTA applier.
 *
 * Everything here assumes the standard MCUboot slot layout plus a third
 * `delta_partition` for staging; see boards/ for the layouts and
 * docs/requirements.md for why the third area is not optional.
 */

#ifndef DELTA_UPDATE_FLASH_H_
#define DELTA_UPDATE_FLASH_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/storage/flash_map.h>
#include <zephyr/storage/stream_flash.h>

#include <delta_update/delta_update.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Staging writer: receives a delta from wherever the application gets one and
 * lands it in the staging partition.
 *
 * This exists so that transports do not need to know which partition holds a
 * staged delta, or that it is located by devicetree nodelabel. A transport
 * should be able to say "here are the next N bytes" and nothing more - keeping
 * that knowledge here is what lets CoAP, a UART, or a test harness all feed the
 * same applier without duplicating flash logic.
 *
 * Treat the fields as private; they are exposed only so callers can allocate it.
 */
struct delta_update_stage
{
    const struct flash_area *fa;
    struct stream_flash_ctx stream;
    size_t written;
    bool open;
    uint8_t buf[CONFIG_DELTA_UPDATE_WRITE_BUF_SIZE];
};

/*
 * Open the staging partition for writing and erase it.
 *
 * Erasing here means an interrupted transfer leaves no partially-valid delta
 * behind: the magic is the first thing erased and the last thing written, so
 * delta_update_flash_stage_is_present() cannot report a torn transfer as staged.
 *
 * Returns 0, or a negative errno.
 */
int delta_update_flash_stage_begin (struct delta_update_stage *stage);

/*
 * Append bytes. Callers may write in whatever sizes their transport produces;
 * alignment to the flash write block size is handled internally.
 *
 * Returns 0, -ENOSPC if the delta would overrun the partition, or a negative
 * errno from the flash layer.
 */
int delta_update_flash_stage_write (
    struct delta_update_stage *stage,
    const void *data,
    size_t len);

/*
 * Flush and close. Must be called even on the error path, to release the flash
 * area. Returns 0, or a negative errno.
 */
int delta_update_flash_stage_finish (struct delta_update_stage *stage);

/* Bytes written so far - useful for progress reporting during a transfer. */
size_t delta_update_flash_stage_written (const struct delta_update_stage *stage);

/*
 * Reconstruct the image described by the staged delta into the secondary slot.
 *
 * Validates the delta header and confirms the base image matches before the
 * secondary slot is erased, so a delta meant for a different build is rejected
 * without destroying the fallback image.
 *
 * On success the secondary slot holds a complete image, but nothing has been
 * marked bootable - call boot_request_upgrade() separately once you are
 * satisfied. Returns 0 on success, a DELTA_UPDATE_ERR_* code on format or content
 * failure, or a negative errno from the flash layer.
 */
int delta_update_flash_apply (void);

/*
 * Cheap check for "is there something that looks like a delta staged?", by
 * probing for the magic at offset 0. Returns 1 if present, 0 if not, negative
 * errno if the staging partition could not be read.
 *
 * This only looks at four bytes; a positive result says a delta is staged, not
 * that it is valid or applicable to this image.
 */
int delta_update_flash_stage_is_present (void);

/* Erase the staging partition, e.g. after a delta has been applied or rejected. */
int delta_update_flash_stage_erase (void);

#ifdef __cplusplus
}
#endif

#endif /* DELTA_UPDATE_FLASH_H_ */
