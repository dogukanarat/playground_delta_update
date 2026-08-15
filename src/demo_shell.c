/*
 * `delta` shell command, plus the shared apply path used by both the shell and
 * the boot-time hook in main.c.
 *
 * This file is application policy. It decides when to reconstruct, when to ask
 * MCUboot for a swap, and when to confirm - none of which the delta library
 * has an opinion about.
 */

#include "demo_shell.h"

#include <zephyr/app_version.h>
#include <zephyr/dfu/mcuboot.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/reboot.h>

#include <delta_update/delta_update.h>

#ifdef CONFIG_DELTA_UPDATE_FLASH
#include <delta_update/delta_update_flash.h>
#endif

#ifdef CONFIG_APP_DELTA_FETCH
#include "delta_fetch.h"
#endif

#ifdef CONFIG_APP_DELTA_SHELL
#include <zephyr/shell/shell.h>
#endif

LOG_MODULE_REGISTER(demo_shell, LOG_LEVEL_INF);

#ifdef CONFIG_DELTA_UPDATE_FLASH

void demo_apply_staged_delta (void)
{
    const int staged = delta_update_flash_stage_is_present ();

    if (staged < 0)
    {
        LOG_ERR ("cannot inspect staging partition: %d", staged);
        return;
    }

    if (staged == 0)
    {
        LOG_INF ("no delta staged");
        return;
    }

    const int ret = delta_update_flash_apply ();

    if (ret != DELTA_UPDATE_OK)
    {
        LOG_ERR ("staged delta not applied: %s", delta_update_strerror (ret));

        /*
         * Left in place on purpose. A delta that fails because it targets a
         * different base image becomes applicable again after some other
         * update, and erasing it here would silently discard a valid payload.
         */
        return;
    }

    LOG_INF ("delta applied; run `delta upgrade` to request a swap");
}

#else /* !CONFIG_DELTA_UPDATE_FLASH */

void demo_apply_staged_delta (void)
{
    LOG_WRN ("built without CONFIG_DELTA_UPDATE_FLASH - nothing to apply from");
}

#endif /* CONFIG_DELTA_UPDATE_FLASH */

#ifdef CONFIG_APP_DELTA_SHELL

/*
 * The swap/confirm commands only exist where there is a bootloader to talk to.
 * native_sim builds the applier without image management, and calling into
 * MCUboot's image manager there would not link.
 */
#ifdef CONFIG_MCUBOOT_IMG_MANAGER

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

static int cmd_upgrade (const struct shell *sh, size_t argc, char **argv)
{
    ARG_UNUSED (argc);
    ARG_UNUSED (argv);

    /* BOOT_UPGRADE_TEST, not PERMANENT: the swap is revertible unless confirmed. */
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

#endif /* CONFIG_MCUBOOT_IMG_MANAGER */

#ifdef CONFIG_APP_DELTA_FETCH

static int cmd_fetch (const struct shell *sh, size_t argc, char **argv)
{
    const char *server = (argc > 1) ? argv[1] : NULL;

    shell_print (sh, "fetching from %s ...", server ? server : CONFIG_APP_DELTA_COAP_SERVER);

    const int ret = delta_fetch (server);

    if (ret != 0)
    {
        shell_error (sh, "fetch failed: %d", ret);
        return ret;
    }

    shell_print (sh, "delta staged; run `delta apply` next");

    return 0;
}

#endif /* CONFIG_APP_DELTA_FETCH */

#ifdef CONFIG_DELTA_UPDATE_FLASH

static int cmd_apply (const struct shell *sh, size_t argc, char **argv)
{
    ARG_UNUSED (argc);
    ARG_UNUSED (argv);

    const int ret = delta_update_flash_apply ();

    if (ret != DELTA_UPDATE_OK)
    {
        shell_error (sh, "apply failed: %s (%d)", delta_update_strerror (ret), ret);
        return ret;
    }

    shell_print (sh, "secondary slot rebuilt from the staged delta");

    return 0;
}

static int cmd_erase (const struct shell *sh, size_t argc, char **argv)
{
    ARG_UNUSED (argc);
    ARG_UNUSED (argv);

    const int ret = delta_update_flash_stage_erase ();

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
    shell_print (sh, "staged:    %d", delta_update_flash_stage_is_present ());

#ifdef CONFIG_MCUBOOT_IMG_MANAGER
    shell_print (sh, "confirmed: %d", boot_is_img_confirmed ());
#else
    shell_print (sh, "confirmed: n/a (no bootloader in this build)");
#endif

    return 0;
}

#endif /* CONFIG_DELTA_UPDATE_FLASH */

/* clang-format off */
SHELL_STATIC_SUBCMD_SET_CREATE(
    delta_cmds,
#ifdef CONFIG_DELTA_UPDATE_FLASH
    SHELL_CMD(status,  NULL, "Show version, confirmation and staging state", cmd_status),
    SHELL_CMD(apply,   NULL, "Rebuild the secondary slot from the staged delta", cmd_apply),
    SHELL_CMD(erase,   NULL, "Erase the staging partition", cmd_erase),
#endif
#ifdef CONFIG_APP_DELTA_FETCH
    SHELL_CMD_ARG(fetch, NULL, "Fetch a delta over CoAP: fetch [server-ip]", cmd_fetch, 1, 1),
#endif
#ifdef CONFIG_MCUBOOT_IMG_MANAGER
    SHELL_CMD(upgrade, NULL, "Request a revertible swap and reboot", cmd_upgrade),
    SHELL_CMD(confirm, NULL, "Confirm the running image", cmd_confirm),
#endif
    SHELL_SUBCMD_SET_END);
/* clang-format on */

SHELL_CMD_REGISTER(delta, &delta_cmds, "Delta update playground", NULL);

#endif /* CONFIG_APP_DELTA_SHELL */
