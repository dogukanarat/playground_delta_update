/*
 * Flash-backed wiring for the DLTA applier.
 *
 *   base image  <- primary slot   (random access, read-only, currently running)
 *   delta       <- staging area   (sequential read)
 *   new image   -> secondary slot (sequential write, erased first)
 *
 * The three-area split is forced by the algorithm: COPY commands read the base
 * image while the target is being written, so the base cannot be overwritten in
 * place, and neither slot is free to hold the delta. That third partition is
 * the real cost of delta update, and it is why the flash budget - not the diff
 * algorithm - is usually what decides whether this technique fits a product.
 */

#include <delta_update/delta_update_flash.h>

#include <errno.h>
#include <stdbool.h>

#include <zephyr/devicetree.h>
#include <zephyr/logging/log.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/storage/stream_flash.h>
#include <zephyr/sys/util.h>

LOG_MODULE_REGISTER(delta_update_flash);

#define SLOT0_ID FIXED_PARTITION_ID(slot0_partition)
#define SLOT1_ID FIXED_PARTITION_ID(slot1_partition)

/*
 * FIXED_PARTITION_ID() needs a devicetree nodelabel token, not a string, so the
 * staging partition's name is fixed here rather than being a Kconfig string.
 * Every board overlay in boards/ must therefore label its staging partition
 * `delta_partition`.
 */
#define STAGE_ID FIXED_PARTITION_ID(delta_partition)

struct delta_flash_ctx
{
    const struct flash_area *source; /* primary slot, read-only */
    const struct flash_area *delta;  /* staging area */
    uint32_t delta_offset;           /* sequential cursor into `delta` */
    struct stream_flash_ctx target;  /* buffered writer over the secondary slot */
    uint8_t target_buf[CONFIG_DELTA_UPDATE_WRITE_BUF_SIZE];
};

static int ctx_read_source (void *vctx, uint32_t offset, void *buf, size_t len)
{
    struct delta_flash_ctx *ctx = vctx;

    return flash_area_read (ctx->source, offset, buf, len);
}

static int ctx_read_delta (void *vctx, void *buf, size_t len)
{
    struct delta_flash_ctx *ctx = vctx;
    int ret;

    if (ctx->delta_offset + len > ctx->delta->fa_size)
    {
        return -EINVAL;
    }

    ret = flash_area_read (ctx->delta, ctx->delta_offset, buf, len);
    if (ret == 0)
    {
        ctx->delta_offset += len;
    }

    return ret;
}

/*
 * stream_flash handles the part that bites everyone writing images by hand: the
 * target slot can only be programmed in write-block-size units, but COPY and
 * INSERT produce arbitrary lengths. It buffers, and flushes aligned chunks.
 */
static int ctx_write_target (void *vctx, const void *buf, size_t len)
{
    struct delta_flash_ctx *ctx = vctx;

    return stream_flash_buffered_write (&ctx->target, (const uint8_t *)buf, len, false);
}

int delta_update_flash_apply (void)
{
    static struct delta_flash_ctx ctx;
    const struct flash_area *target_fa = NULL;
    struct delta_update_header hdr;
    struct delta_update_io io;
    int ret;

    ret = flash_area_open (SLOT0_ID, &ctx.source);
    if (ret != 0)
    {
        LOG_ERR ("cannot open primary slot: %d", ret);
        return ret;
    }

    ret = flash_area_open (STAGE_ID, &ctx.delta);
    if (ret != 0)
    {
        LOG_ERR ("cannot open staging partition: %d", ret);
        goto close_source;
    }

    ret = flash_area_open (SLOT1_ID, &target_fa);
    if (ret != 0)
    {
        LOG_ERR ("cannot open secondary slot: %d", ret);
        goto close_delta;
    }

    ctx.delta_offset = 0;

    io.read_source = ctx_read_source;
    io.read_delta = ctx_read_delta;
    io.write_target = ctx_write_target;
    io.ctx = &ctx;

    /*
     * Validate the header, and check the delta was built against an image of
     * this size, before erasing anything. Erasing the secondary slot destroys
     * the only other bootable image on the device; do it as late as possible.
     */
    ret = delta_update_read_header (&io, &hdr);
    if (ret != DELTA_UPDATE_OK)
    {
        LOG_ERR ("staged delta rejected: %s", delta_update_strerror (ret));
        goto close_target;
    }

    if (hdr.source_size > ctx.source->fa_size)
    {
        LOG_ERR ("delta expects a %u byte base, slot holds %zu", hdr.source_size,
                 (size_t)ctx.source->fa_size);
        ret = DELTA_UPDATE_ERR_SOURCE_SIZE;
        goto close_target;
    }

    if (hdr.target_size > target_fa->fa_size)
    {
        LOG_ERR ("reconstructed image (%u) exceeds secondary slot (%zu)", hdr.target_size,
                 (size_t)target_fa->fa_size);
        ret = DELTA_UPDATE_ERR_TARGET_SIZE;
        goto close_target;
    }

    ret = stream_flash_init (
        &ctx.target,
        flash_area_get_device (target_fa),
        ctx.target_buf,
        sizeof (ctx.target_buf),
        target_fa->fa_off,
        target_fa->fa_size,
        NULL);
    if (ret != 0)
    {
        LOG_ERR ("stream_flash_init failed: %d", ret);
        goto close_target;
    }

    ret = flash_area_erase (target_fa, 0, target_fa->fa_size);
    if (ret != 0)
    {
        LOG_ERR ("cannot erase secondary slot: %d", ret);
        goto close_target;
    }

    LOG_INF ("applying delta: %u -> %u bytes", hdr.source_size, hdr.target_size);

    ret = delta_update_apply (&io, &hdr);
    if (ret != DELTA_UPDATE_OK)
    {
        LOG_ERR ("apply failed: %s", delta_update_strerror (ret));
        goto close_target;
    }

    /* Flush whatever is left in the write buffer before anyone trusts the slot. */
    ret = stream_flash_buffered_write (&ctx.target, NULL, 0, true);
    if (ret != 0)
    {
        LOG_ERR ("final flush failed: %d", ret);
        goto close_target;
    }

    LOG_INF ("secondary slot now holds the reconstructed image");
    ret = DELTA_UPDATE_OK;

close_target:
    flash_area_close (target_fa);
close_delta:
    flash_area_close (ctx.delta);
close_source:
    flash_area_close (ctx.source);

    return ret;
}

int delta_update_flash_stage_is_present (void)
{
    const struct flash_area *fa;
    uint8_t magic[4];
    int ret;

    ret = flash_area_open (STAGE_ID, &fa);
    if (ret != 0)
    {
        return ret;
    }

    ret = flash_area_read (fa, 0, magic, sizeof (magic));
    flash_area_close (fa);

    if (ret != 0)
    {
        return ret;
    }

    const bool present = magic[0] == DELTA_UPDATE_MAGIC_0 && magic[1] == DELTA_UPDATE_MAGIC_1 &&
                         magic[2] == DELTA_UPDATE_MAGIC_2 && magic[3] == DELTA_UPDATE_MAGIC_3;

    return present ? 1 : 0;
}

int delta_update_flash_stage_erase (void)
{
    const struct flash_area *fa;
    int ret;

    ret = flash_area_open (STAGE_ID, &fa);
    if (ret != 0)
    {
        return ret;
    }

    ret = flash_area_erase (fa, 0, fa->fa_size);
    flash_area_close (fa);

    return ret;
}

int delta_update_flash_stage_begin (struct delta_update_stage *stage)
{
    int ret;

    memset (stage, 0, sizeof (*stage));

    ret = flash_area_open (STAGE_ID, &stage->fa);
    if (ret != 0)
    {
        LOG_ERR ("cannot open staging partition: %d", ret);
        return ret;
    }

    ret = flash_area_erase (stage->fa, 0, stage->fa->fa_size);
    if (ret != 0)
    {
        LOG_ERR ("cannot erase staging partition: %d", ret);
        flash_area_close (stage->fa);
        return ret;
    }

    ret = stream_flash_init (
        &stage->stream,
        flash_area_get_device (stage->fa),
        stage->buf,
        sizeof (stage->buf),
        stage->fa->fa_off,
        stage->fa->fa_size,
        NULL);
    if (ret != 0)
    {
        LOG_ERR ("stream_flash_init failed: %d", ret);
        flash_area_close (stage->fa);
        return ret;
    }

    stage->open = true;

    LOG_INF ("staging partition ready (%zu bytes)", (size_t)stage->fa->fa_size);

    return 0;
}

int delta_update_flash_stage_write (
    struct delta_update_stage *stage,
    const void *data,
    size_t len)
{
    if (!stage->open)
    {
        return -EINVAL;
    }

    if (len > stage->fa->fa_size - stage->written)
    {
        LOG_ERR (
            "delta exceeds staging partition: %zu + %zu > %zu",
            stage->written,
            len,
            (size_t)stage->fa->fa_size);
        return -ENOSPC;
    }

    const int ret = stream_flash_buffered_write (&stage->stream, data, len, false);

    if (ret != 0)
    {
        return ret;
    }

    stage->written += len;

    return 0;
}

int delta_update_flash_stage_finish (struct delta_update_stage *stage)
{
    int ret = 0;

    if (!stage->open)
    {
        return -EINVAL;
    }

    /* Flush whatever is left in the write buffer before anyone trusts the area. */
    ret = stream_flash_buffered_write (&stage->stream, NULL, 0, true);
    if (ret != 0)
    {
        LOG_ERR ("final flush failed: %d", ret);
    }
    else
    {
        LOG_INF ("staged %zu bytes", stage->written);
    }

    flash_area_close (stage->fa);
    stage->open = false;

    return ret;
}

size_t delta_update_flash_stage_written (const struct delta_update_stage *stage)
{
    return stage->written;
}
