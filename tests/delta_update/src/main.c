/*
 * Unit tests for the DLTA format core.
 *
 * These run against plain RAM buffers, not flash, which is the reason
 * delta_update.c takes an io struct at all. The flash glue is exercised separately on
 * hardware; what is worth testing here is the format handling, and above all
 * the *rejection* paths - an applier that accepts a bad delta is worse than one
 * that does not work at all, because it produces a plausible-looking image.
 */

#include "test_vector.h"

#include <stdbool.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <delta_update/delta_update.h>

struct test_ctx
{
    const uint8_t *source;
    size_t source_size;

    const uint8_t *delta;
    size_t delta_size;
    size_t delta_pos;

    uint8_t target[1024];
    size_t target_pos;
    bool overflowed;
};

static int t_read_source (void *vctx, uint32_t offset, void *buf, size_t len)
{
    struct test_ctx *ctx = vctx;

    if (offset + len > ctx->source_size)
    {
        return -1;
    }

    memcpy (buf, ctx->source + offset, len);

    return 0;
}

static int t_read_delta (void *vctx, void *buf, size_t len)
{
    struct test_ctx *ctx = vctx;

    if (ctx->delta_pos + len > ctx->delta_size)
    {
        return -1;
    }

    memcpy (buf, ctx->delta + ctx->delta_pos, len);
    ctx->delta_pos += len;

    return 0;
}

static int t_write_target (void *vctx, const void *buf, size_t len)
{
    struct test_ctx *ctx = vctx;

    if (ctx->target_pos + len > sizeof (ctx->target))
    {
        ctx->overflowed = true;
        return -1;
    }

    memcpy (ctx->target + ctx->target_pos, buf, len);
    ctx->target_pos += len;

    return 0;
}

static void ctx_init (struct test_ctx *ctx, const uint8_t *delta, size_t delta_size)
{
    memset (ctx, 0, sizeof (*ctx));

    ctx->source = tv_base;
    ctx->source_size = sizeof (tv_base);
    ctx->delta = delta;
    ctx->delta_size = delta_size;
}

static void io_init (struct delta_update_io *io, struct test_ctx *ctx)
{
    io->read_source = t_read_source;
    io->read_delta = t_read_delta;
    io->write_target = t_write_target;
    io->ctx = ctx;
}

/*
 * The headline test: the C applier reproduces, byte for byte, the target that
 * the Python generator was given. If this fails after a format change, the two
 * implementations have drifted apart.
 */
ZTEST (delta_update, test_round_trip_matches_python)
{
    struct test_ctx ctx;
    struct delta_update_io io;

    ctx_init (&ctx, tv_delta, sizeof (tv_delta));
    io_init (&io, &ctx);

    zassert_equal (delta_update_apply (&io, NULL), DELTA_UPDATE_OK, "apply failed");
    zassert_equal (ctx.target_pos, sizeof (tv_target), "wrong output length");
    zassert_mem_equal (ctx.target, tv_target, sizeof (tv_target), "output differs from target");
}

ZTEST (delta_update, test_header_fields)
{
    struct test_ctx ctx;
    struct delta_update_io io;
    struct delta_update_header hdr;

    ctx_init (&ctx, tv_delta, sizeof (tv_delta));
    io_init (&io, &ctx);

    zassert_equal (delta_update_read_header (&io, &hdr), DELTA_UPDATE_OK, "header rejected");
    zassert_equal (hdr.version, DELTA_UPDATE_FORMAT_VERSION, "wrong version");
    zassert_equal (hdr.source_size, sizeof (tv_base), "wrong source size");
    zassert_equal (hdr.target_size, sizeof (tv_target), "wrong target size");
    zassert_true (hdr.command_count > 0, "no commands");
}

/* A header read must leave the stream positioned for delta_update_apply() to continue. */
ZTEST (delta_update, test_apply_with_prefetched_header)
{
    struct test_ctx ctx;
    struct delta_update_io io;
    struct delta_update_header hdr;

    ctx_init (&ctx, tv_delta, sizeof (tv_delta));
    io_init (&io, &ctx);

    zassert_equal (delta_update_read_header (&io, &hdr), DELTA_UPDATE_OK, "header rejected");
    zassert_equal (delta_update_apply (&io, &hdr), DELTA_UPDATE_OK, "apply failed");
    zassert_mem_equal (ctx.target, tv_target, sizeof (tv_target), "output differs");
}

ZTEST (delta_update, test_rejects_bad_magic)
{
    struct test_ctx ctx;
    struct delta_update_io io;
    uint8_t delta[sizeof (tv_delta)];

    memcpy (delta, tv_delta, sizeof (delta));
    delta[0] = 'X';

    ctx_init (&ctx, delta, sizeof (delta));
    io_init (&io, &ctx);

    zassert_equal (delta_update_apply (&io, NULL), DELTA_UPDATE_ERR_MAGIC, "bad magic accepted");
    zassert_equal (ctx.target_pos, 0, "wrote output despite bad magic");
}

ZTEST (delta_update, test_rejects_corrupt_header)
{
    struct test_ctx ctx;
    struct delta_update_io io;
    uint8_t delta[sizeof (tv_delta)];

    memcpy (delta, tv_delta, sizeof (delta));
    delta[0x08] ^= 0xff; /* source_size */

    ctx_init (&ctx, delta, sizeof (delta));
    io_init (&io, &ctx);

    zassert_equal (delta_update_apply (&io, NULL), DELTA_UPDATE_ERR_HEADER_CRC, "corrupt header accepted");
    zassert_equal (ctx.target_pos, 0, "wrote output despite corrupt header");
}

/*
 * The most important rejection: this delta is well-formed, but the device is
 * running something other than the image it was built against. Applying it
 * would produce coherent-looking garbage.
 */
ZTEST (delta_update, test_rejects_wrong_base_image)
{
    struct test_ctx ctx;
    struct delta_update_io io;
    uint8_t wrong_base[sizeof (tv_base)];

    memcpy (wrong_base, tv_base, sizeof (wrong_base));
    wrong_base[100] ^= 0xff;

    ctx_init (&ctx, tv_delta, sizeof (tv_delta));
    ctx.source = wrong_base;
    io_init (&io, &ctx);

    zassert_equal (delta_update_apply (&io, NULL), DELTA_UPDATE_ERR_SOURCE_CRC, "wrong base accepted");
    zassert_equal (ctx.target_pos, 0, "wrote output before validating the base image");
}

ZTEST (delta_update, test_rejects_truncated_delta)
{
    struct test_ctx ctx;
    struct delta_update_io io;

    ctx_init (&ctx, tv_delta, sizeof (tv_delta) - 8);
    io_init (&io, &ctx);

    zassert_not_equal (delta_update_apply (&io, NULL), DELTA_UPDATE_OK, "truncated delta accepted");
}

ZTEST (delta_update, test_rejects_unknown_opcode)
{
    struct test_ctx ctx;
    struct delta_update_io io;
    uint8_t delta[sizeof (tv_delta)];

    memcpy (delta, tv_delta, sizeof (delta));
    delta[DELTA_UPDATE_HEADER_SIZE] = 0x7f; /* first opcode */

    ctx_init (&ctx, delta, sizeof (delta));
    io_init (&io, &ctx);

    zassert_equal (delta_update_apply (&io, NULL), DELTA_UPDATE_ERR_OPCODE, "unknown opcode accepted");
}

ZTEST_SUITE (delta_update, NULL, NULL, NULL, NULL, NULL);
