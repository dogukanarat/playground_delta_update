/*
 * Patch-update playground.
 *
 * The interesting sequence to watch is:
 *
 *   1. flash v1.0.0, note the image it reports
 *   2. build v1.0.1, generate a patch v1.0.0 -> v1.0.1 on the host
 *   3. write the patch into the staging partition
 *   4. reboot; this app reconstructs v1.0.1 into the secondary slot
 *   5. request an upgrade and reboot; MCUboot swaps
 *   6. confirm the new image, or let it revert on the next boot
 *
 * Step 6 is the one worth dwelling on: an unconfirmed image is a *trial*. If
 * the reconstructed image is subtly wrong in a way CRC32 did not catch, the
 * revert is what saves the device.
 */

#include "delta/zpatch.h"

#include <zephyr/app_version.h>
#include <zephyr/devicetree.h>
#include <zephyr/dfu/mcuboot.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/reboot.h>

#ifdef CONFIG_ZPATCH_FLASH
#include "delta/zpatch_flash.h"
#endif

#ifdef CONFIG_SHELL
#include <zephyr/shell/shell.h>
#endif

LOG_MODULE_REGISTER(main, LOG_LEVEL_INF);

static void report_boot_state (void)
{
    LOG_INF ("playground_patch_update %s", APP_VERSION_STRING);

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
        LOG_WRN ("run `zpatch confirm` once you believe this image is good");
    }
#endif /* CONFIG_MCUBOOT_IMG_MANAGER */
}

#ifdef CONFIG_ZPATCH_FLASH
static void try_staged_patch (void)
{
    const int staged = zpatch_flash_stage_is_present ();

    if (staged < 0)
    {
        LOG_ERR ("cannot inspect staging partition: %d", staged);
        return;
    }

    if (staged == 0)
    {
        LOG_INF ("no patch staged");
        return;
    }

    const int ret = zpatch_flash_apply ();

    if (ret != ZPATCH_OK)
    {
        LOG_ERR ("staged patch not applied: %s", zpatch_strerror (ret));

        /*
         * Left in place on purpose. A patch that fails because it targets a
         * different base image becomes applicable again after some other
         * update, and erasing it here would silently discard a valid payload.
         */
        return;
    }

    LOG_INF ("patch applied; run `zpatch upgrade` to request a swap");
}
#endif /* CONFIG_ZPATCH_FLASH */

int main (void)
{
    report_boot_state ();

#if defined(CONFIG_ZPATCH_FLASH) && defined(CONFIG_ZPATCH_APPLY_ON_BOOT)
    try_staged_patch ();
#endif

    return 0;
}

#ifdef CONFIG_SHELL

static int cmd_confirm (const struct shell *sh, size_t argc, char **argv)
{
    ARG_UNUSED (argc);
    ARG_UNUSED (argv);

    const int ret = boot_write_img_confirmed ();

    if (ret != 0)
    {
        shell_error (sh, "confirm failed: %d", ret);
        return ret;
    }

    shell_print (sh, "image confirmed; it will persist across reboots");

    return 0;
}

#ifdef CONFIG_ZPATCH_FLASH

static int cmd_apply (const struct shell *sh, size_t argc, char **argv)
{
    ARG_UNUSED (argc);
    ARG_UNUSED (argv);

    const int ret = zpatch_flash_apply ();

    if (ret != ZPATCH_OK)
    {
        shell_error (sh, "apply failed: %s (%d)", zpatch_strerror (ret), ret);
        return ret;
    }

    shell_print (sh, "secondary slot rebuilt from patch");

    return 0;
}

static int cmd_upgrade (const struct shell *sh, size_t argc, char **argv)
{
    ARG_UNUSED (argc);
    ARG_UNUSED (argv);

    /* Permanent=0: the swap is a trial, revertible unless confirmed. */
    const int ret = boot_request_upgrade (BOOT_UPGRADE_TEST);

    if (ret != 0)
    {
        shell_error (sh, "upgrade request failed: %d", ret);
        return ret;
    }

    shell_print (sh, "upgrade requested; rebooting");
    k_sleep (K_MSEC (200));
    sys_reboot (SYS_REBOOT_COLD);

    return 0;
}

static int cmd_erase (const struct shell *sh, size_t argc, char **argv)
{
    ARG_UNUSED (argc);
    ARG_UNUSED (argv);

    const int ret = zpatch_flash_stage_erase ();

    if (ret != 0)
    {
        shell_error (sh, "erase failed: %d", ret);
        return ret;
    }

    shell_print (sh, "staging partition erased");

    return 0;
}

static int cmd_status (const struct shell *sh, size_t argc, char **argv)
{
    ARG_UNUSED (argc);
    ARG_UNUSED (argv);

    shell_print (sh, "version:   %s", APP_VERSION_STRING);
    shell_print (sh, "confirmed: %d", boot_is_img_confirmed ());
    shell_print (sh, "staged:    %d", zpatch_flash_stage_is_present ());

    return 0;
}

#endif /* CONFIG_ZPATCH_FLASH */

/* clang-format off */
SHELL_STATIC_SUBCMD_SET_CREATE(
    zpatch_cmds,
#ifdef CONFIG_ZPATCH_FLASH
    SHELL_CMD(status,  NULL, "Show version, confirmation and staging state", cmd_status),
    SHELL_CMD(apply,   NULL, "Apply the staged patch into the secondary slot", cmd_apply),
    SHELL_CMD(upgrade, NULL, "Request a revertible swap and reboot", cmd_upgrade),
    SHELL_CMD(erase,   NULL, "Erase the staging partition", cmd_erase),
#endif
    SHELL_CMD(confirm, NULL, "Confirm the running image", cmd_confirm),
    SHELL_SUBCMD_SET_END);
/* clang-format on */

SHELL_CMD_REGISTER(zpatch, &zpatch_cmds, "Patch update playground", NULL);

#endif /* CONFIG_SHELL */
