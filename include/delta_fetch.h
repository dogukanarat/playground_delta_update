/*
 * CoAP transport: fetch a delta from the host update server into the staging
 * partition.
 *
 * Application-side, deliberately. The delta library owns reconstruction and
 * knows nothing about where a delta comes from; this file is one answer to
 * "where from", and a UART or MCUmgr transport would sit alongside it without
 * the library changing.
 */

#ifndef DELTA_FETCH_H_
#define DELTA_FETCH_H_

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Fetch coap://<server>:<port>/<path> and stage it.
 *
 * `server` may be NULL to use CONFIG_APP_DELTA_COAP_SERVER. Blocks until the
 * transfer completes, fails, or CONFIG_APP_DELTA_FETCH_TIMEOUT_MS elapses.
 *
 * The staging partition is erased before the first block is written, so a
 * failed fetch leaves nothing staged rather than leaving a truncated delta that
 * looks plausible. Returns 0 on success, or a negative errno.
 *
 * On success the delta is staged but *not* applied: run `delta apply` (or
 * reboot with CONFIG_APP_DELTA_APPLY_ON_BOOT) to reconstruct. Staging is
 * deliberately separate from applying - a delta that arrives intact can still
 * be for the wrong base image, and that is checked at apply time.
 */
int delta_fetch (const char *server);

#ifdef __cplusplus
}
#endif

#endif /* DELTA_FETCH_H_ */
