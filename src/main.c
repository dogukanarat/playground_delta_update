/*
 * Delta update playground - demo application.
 *
 * The interesting sequence to watch is:
 *
 *   1. flash v1.0.0, note the image it reports
 *   2. build v1.0.1, generate a delta v1.0.0 -> v1.0.1 on the host
 *   3. write the delta into the staging partition
 *   4. reboot; this app reconstructs v1.0.1 into the secondary slot
 *   5. request an upgrade and reboot; MCUboot swaps
 *   6. confirm the new image, or let it revert on the next boot
 *
 * Step 6 is the one worth dwelling on: an unconfirmed image is a *trial*. If
 * the reconstructed image is subtly wrong in a way CRC32 did not catch, the
 * revert is what saves the device.
 *
 * Everything here is application policy. The reconstruction itself lives in
 * the delta library under lib/delta_update, reached only through <delta_update/delta_update.h>.
 */

#include "demo_shell.h"

#include <zephyr/app_version.h>
#include <zephyr/dfu/mcuboot.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(main, LOG_LEVEL_INF);

static void report_boot_state (void)
{
    LOG_INF ("playground_delta_update %s", APP_VERSION_STRING);

#ifndef CONFIG_MCUBOOT_IMG_MANAGER
    /* native_sim builds run without a bootloader; there is no trial state. */
    LOG_INF ("built without image management - no swap or revert in this configuration");
#else
    const int confirmed = boot_is_img_confirmed ();

    if (confirmed < 0)
    {
        LOG_WRN ("cannot read image confirmation state: %d", confirmed);
        return;
    }

    if (confirmed)
    {
        LOG_INF ("running a confirmed image");
    }
    else
    {
        /*
         * Deliberately not auto-confirming. Confirming immediately on boot
         * makes the revert mechanism decorative - the device would keep any
         * image that manages to reach main(), which is a very low bar.
         */
        LOG_WRN ("running an UNCONFIRMED image - it will revert on next reboot");
        LOG_WRN ("run `delta confirm` once you believe this image is good");
    }
#endif /* CONFIG_MCUBOOT_IMG_MANAGER */
}

int main (void)
{
    report_boot_state ();

#if defined(CONFIG_DELTA_UPDATE_FLASH) && defined(CONFIG_APP_DELTA_APPLY_ON_BOOT)
    demo_apply_staged_delta ();
#endif

    return 0;
}
