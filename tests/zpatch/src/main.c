/*
 * Unit tests for the ZPAT format core.
 *
 * These run against plain RAM buffers, not flash, which is the reason
 * zpatch.c takes an io struct at all. The flash glue is exercised separately on
 * hardware; what is worth testing here is the format handling, and above all
 * the *rejection* paths - a patch applier that accepts a bad patch is worse
 * than one that does not work, because it produces a plausible-looking image.
 */

#include "test_vector.h"

#include <stdbool.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "delta/zpatch.h"

struct test_ctx
{
    const uint8_t *source;
    size_t source_size;

    const uint8_t *patch;
    size_t patch_size;
    size_t patch_pos;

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

static int t_read_patch (void *vctx, void *buf, size_t len)
{
    struct test_ctx *ctx = vctx;

    if (ctx->patch_pos + len > ctx->patch_size)
    {
        return -1;
    }

    memcpy (buf, ctx->patch + ctx->patch_pos, len);
    ctx->patch_pos += len;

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

static void ctx_init (struct test_ctx *ctx, const uint8_t *patch, size_t patch_size)
{
    memset (ctx, 0, sizeof (*ctx));

    ctx->source = tv_base;
    ctx->source_size = sizeof (tv_base);
    ctx->patch = patch;
    ctx->patch_size = patch_size;
}

static void io_init (struct zpatch_io *io, struct test_ctx *ctx)
{
    io->read_source = t_read_source;
    io->read_patch = t_read_patch;
    io->write_target = t_write_target;
    io->ctx = ctx;
}

/*
 * The headline test: the C applier reproduces, byte for byte, the target that
 * the Python generator was given. If this fails after a format change, the two
 * implementations have drifted apart.
 */
ZTEST (zpatch, test_round_trip_matches_python)
{
    struct test_ctx ctx;
    struct zpatch_io io;

    ctx_init (&ctx, tv_patch, sizeof (tv_patch));
    io_init (&io, &ctx);

    zassert_equal (zpatch_apply (&io, NULL), ZPATCH_OK, "apply failed");
    zassert_equal (ctx.target_pos, sizeof (tv_target), "wrong output length");
    zassert_mem_equal (ctx.target, tv_target, sizeof (tv_target), "output differs from target");
}

ZTEST (zpatch, test_header_fields)
{
    struct test_ctx ctx;
    struct zpatch_io io;
    struct zpatch_header hdr;

    ctx_init (&ctx, tv_patch, sizeof (tv_patch));
    io_init (&io, &ctx);

    zassert_equal (zpatch_read_header (&io, &hdr), ZPATCH_OK, "header rejected");
    zassert_equal (hdr.version, ZPATCH_FORMAT_VERSION, "wrong version");
    zassert_equal (hdr.source_size, sizeof (tv_base), "wrong source size");
    zassert_equal (hdr.target_size, sizeof (tv_target), "wrong target size");
    zassert_true (hdr.command_count > 0, "no commands");
}

/* A header read must leave the stream positioned for zpatch_apply() to continue. */
ZTEST (zpatch, test_apply_with_prefetched_header)
{
    struct test_ctx ctx;
    struct zpatch_io io;
    struct zpatch_header hdr;

    ctx_init (&ctx, tv_patch, sizeof (tv_patch));
    io_init (&io, &ctx);

    zassert_equal (zpatch_read_header (&io, &hdr), ZPATCH_OK, "header rejected");
    zassert_equal (zpatch_apply (&io, &hdr), ZPATCH_OK, "apply failed");
    zassert_mem_equal (ctx.target, tv_target, sizeof (tv_target), "output differs");
}

ZTEST (zpatch, test_rejects_bad_magic)
{
    struct test_ctx ctx;
    struct zpatch_io io;
    uint8_t patch[sizeof (tv_patch)];

    memcpy (patch, tv_patch, sizeof (patch));
    patch[0] = 'X';

    ctx_init (&ctx, patch, sizeof (patch));
    io_init (&io, &ctx);

    zassert_equal (zpatch_apply (&io, NULL), ZPATCH_ERR_MAGIC, "bad magic accepted");
    zassert_equal (ctx.target_pos, 0, "wrote output despite bad magic");
}

ZTEST (zpatch, test_rejects_corrupt_header)
{
    struct test_ctx ctx;
    struct zpatch_io io;
    uint8_t patch[sizeof (tv_patch)];

    memcpy (patch, tv_patch, sizeof (patch));
    patch[0x08] ^= 0xff; /* source_size */

    ctx_init (&ctx, patch, sizeof (patch));
    io_init (&io, &ctx);

    zassert_equal (zpatch_apply (&io, NULL), ZPATCH_ERR_HEADER_CRC, "corrupt header accepted");
    zassert_equal (ctx.target_pos, 0, "wrote output despite corrupt header");
}

/*
 * The most important rejection: this patch is well-formed, but the device is
 * running something other than the image it was built against. Applying it
 * would produce coherent-looking garbage.
 */
ZTEST (zpatch, test_rejects_wrong_base_image)
{
    struct test_ctx ctx;
    struct zpatch_io io;
    uint8_t wrong_base[sizeof (tv_base)];

    memcpy (wrong_base, tv_base, sizeof (wrong_base));
    wrong_base[100] ^= 0xff;

    ctx_init (&ctx, tv_patch, sizeof (tv_patch));
    ctx.source = wrong_base;
    io_init (&io, &ctx);

    zassert_equal (zpatch_apply (&io, NULL), ZPATCH_ERR_SOURCE_CRC, "wrong base accepted");
    zassert_equal (ctx.target_pos, 0, "wrote output before validating the base image");
}

ZTEST (zpatch, test_rejects_truncated_patch)
{
    struct test_ctx ctx;
    struct zpatch_io io;

    ctx_init (&ctx, tv_patch, sizeof (tv_patch) - 8);
    io_init (&io, &ctx);

    zassert_not_equal (zpatch_apply (&io, NULL), ZPATCH_OK, "truncated patch accepted");
}

ZTEST (zpatch, test_rejects_unknown_opcode)
{
    struct test_ctx ctx;
    struct zpatch_io io;
    uint8_t patch[sizeof (tv_patch)];

    memcpy (patch, tv_patch, sizeof (patch));
    patch[ZPATCH_HEADER_SIZE] = 0x7f; /* first opcode */

    ctx_init (&ctx, patch, sizeof (patch));
    io_init (&io, &ctx);

    zassert_equal (zpatch_apply (&io, NULL), ZPATCH_ERR_OPCODE, "unknown opcode accepted");
}

ZTEST_SUITE (zpatch, NULL, NULL, NULL, NULL, NULL);
