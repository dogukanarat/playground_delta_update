#include <delta_update/delta_update.h>

#include <string.h>

#include <zephyr/logging/log.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/crc.h>
#include <zephyr/sys/util.h>

LOG_MODULE_REGISTER(delta_update);

/*
 * Present when built as part of the application; absent when the core is linked
 * standalone into the host unit tests.
 */
#ifndef CONFIG_DELTA_UPDATE_COPY_BUF_SIZE
#define CONFIG_DELTA_UPDATE_COPY_BUF_SIZE 256
#endif

#define COPY_BUF_SIZE CONFIG_DELTA_UPDATE_COPY_BUF_SIZE

/* Header field offsets, mirroring the layout documented in delta.h. */
#define HDR_OFF_MAGIC       0x00
#define HDR_OFF_VERSION     0x04
#define HDR_OFF_FLAGS       0x05
#define HDR_OFF_RESERVED    0x06
#define HDR_OFF_SOURCE_SIZE 0x08
#define HDR_OFF_SOURCE_CRC  0x0c
#define HDR_OFF_TARGET_SIZE 0x10
#define HDR_OFF_TARGET_CRC  0x14
#define HDR_OFF_CMD_COUNT   0x18
#define HDR_OFF_HEADER_CRC  0x1c

/*
 * Zephyr's crc32_ieee_update() inverts on entry and exit, so feeding it its own
 * previous result continues the same CRC. Starting from 0 makes it agree
 * byte-for-byte with Python's zlib.crc32(), which is what scripts/delta.py
 * uses to stamp the header.
 */
#define CRC32_SEED 0u

static int read_delta_exact (struct delta_update_io *io, void *buf, size_t len)
{
    int ret = io->read_delta (io->ctx, buf, len);

    return (ret < 0) ? DELTA_UPDATE_ERR_IO : DELTA_UPDATE_OK;
}

static int parse_header (const uint8_t *raw, struct delta_update_header *out)
{
    if (raw[HDR_OFF_MAGIC + 0] != DELTA_UPDATE_MAGIC_0 || raw[HDR_OFF_MAGIC + 1] != DELTA_UPDATE_MAGIC_1 ||
        raw[HDR_OFF_MAGIC + 2] != DELTA_UPDATE_MAGIC_2 || raw[HDR_OFF_MAGIC + 3] != DELTA_UPDATE_MAGIC_3)
    {
        return DELTA_UPDATE_ERR_MAGIC;
    }

    /*
     * CRC before version: a corrupted version byte should be reported as
     * corruption, not as an unsupported format.
     */
    const uint32_t stored_crc = sys_get_le32 (&raw[HDR_OFF_HEADER_CRC]);
    const uint32_t actual_crc = crc32_ieee (raw, HDR_OFF_HEADER_CRC);

    if (stored_crc != actual_crc)
    {
        LOG_ERR ("header crc mismatch: stored %08x actual %08x", stored_crc, actual_crc);
        return DELTA_UPDATE_ERR_HEADER_CRC;
    }

    if (raw[HDR_OFF_VERSION] != DELTA_UPDATE_FORMAT_VERSION)
    {
        LOG_ERR ("unsupported format version %u", raw[HDR_OFF_VERSION]);
        return DELTA_UPDATE_ERR_VERSION;
    }

    out->version = raw[HDR_OFF_VERSION];
    out->flags = raw[HDR_OFF_FLAGS];
    out->source_size = sys_get_le32 (&raw[HDR_OFF_SOURCE_SIZE]);
    out->source_crc = sys_get_le32 (&raw[HDR_OFF_SOURCE_CRC]);
    out->target_size = sys_get_le32 (&raw[HDR_OFF_TARGET_SIZE]);
    out->target_crc = sys_get_le32 (&raw[HDR_OFF_TARGET_CRC]);
    out->command_count = sys_get_le32 (&raw[HDR_OFF_CMD_COUNT]);

    return DELTA_UPDATE_OK;
}

int delta_update_read_header (struct delta_update_io *io, struct delta_update_header *out)
{
    uint8_t raw[DELTA_UPDATE_HEADER_SIZE];
    int ret;

    ret = read_delta_exact (io, raw, sizeof (raw));
    if (ret != DELTA_UPDATE_OK)
    {
        return ret;
    }

    return parse_header (raw, out);
}

/*
 * Confirm the base image is the exact image this delta was generated against.
 * Done before a single byte is written, so a mismatched base costs nothing but
 * a read pass - the target slot is left untouched and still bootable.
 */
static int verify_source (struct delta_update_io *io, const struct delta_update_header *hdr)
{
    uint8_t buf[COPY_BUF_SIZE];
    uint32_t crc = CRC32_SEED;
    uint32_t offset = 0;

    while (offset < hdr->source_size)
    {
        const uint32_t chunk = MIN ((uint32_t)sizeof (buf), hdr->source_size - offset);

        if (io->read_source (io->ctx, offset, buf, chunk) < 0)
        {
            return DELTA_UPDATE_ERR_IO;
        }

        crc = crc32_ieee_update (crc, buf, chunk);
        offset += chunk;
    }

    if (crc != hdr->source_crc)
    {
        LOG_ERR ("base image mismatch: expected crc %08x, found %08x", hdr->source_crc, crc);
        return DELTA_UPDATE_ERR_SOURCE_CRC;
    }

    return DELTA_UPDATE_OK;
}

/* Emit `len` bytes to the target, folding them into the running target CRC. */
static int emit (struct delta_update_io *io, const void *buf, size_t len, uint32_t *crc)
{
    if (io->write_target (io->ctx, buf, len) < 0)
    {
        return DELTA_UPDATE_ERR_IO;
    }

    *crc = crc32_ieee_update (*crc, buf, len);

    return DELTA_UPDATE_OK;
}

static int do_copy (
    struct delta_update_io *io,
    const struct delta_update_header *hdr,
    uint32_t source_offset,
    uint32_t length,
    uint32_t *produced,
    uint32_t *crc)
{
    uint8_t buf[COPY_BUF_SIZE];

    /* Phrased to avoid overflowing uint32_t on a hostile or corrupt delta. */
    if (length > hdr->source_size || source_offset > hdr->source_size - length)
    {
        return DELTA_UPDATE_ERR_RANGE;
    }

    if (length > hdr->target_size - *produced)
    {
        return DELTA_UPDATE_ERR_TARGET_SIZE;
    }

    while (length > 0)
    {
        const uint32_t chunk = MIN ((uint32_t)sizeof (buf), length);
        int ret;

        if (io->read_source (io->ctx, source_offset, buf, chunk) < 0)
        {
            return DELTA_UPDATE_ERR_IO;
        }

        ret = emit (io, buf, chunk, crc);
        if (ret != DELTA_UPDATE_OK)
        {
            return ret;
        }

        source_offset += chunk;
        *produced += chunk;
        length -= chunk;
    }

    return DELTA_UPDATE_OK;
}

static int do_insert (
    struct delta_update_io *io,
    const struct delta_update_header *hdr,
    uint32_t length,
    uint32_t *produced,
    uint32_t *crc)
{
    uint8_t buf[COPY_BUF_SIZE];

    if (length > hdr->target_size - *produced)
    {
        return DELTA_UPDATE_ERR_TARGET_SIZE;
    }

    while (length > 0)
    {
        const uint32_t chunk = MIN ((uint32_t)sizeof (buf), length);
        int ret;

        ret = read_delta_exact (io, buf, chunk);
        if (ret != DELTA_UPDATE_OK)
        {
            return ret;
        }

        ret = emit (io, buf, chunk, crc);
        if (ret != DELTA_UPDATE_OK)
        {
            return ret;
        }

        *produced += chunk;
        length -= chunk;
    }

    return DELTA_UPDATE_OK;
}

int delta_update_apply (struct delta_update_io *io, const struct delta_update_header *header)
{
    struct delta_update_header hdr;
    uint32_t produced = 0;
    uint32_t crc = CRC32_SEED;
    uint8_t operands[8];
    uint8_t op;
    int ret;

    if (header == NULL)
    {
        ret = delta_update_read_header (io, &hdr);
        if (ret != DELTA_UPDATE_OK)
        {
            return ret;
        }
    }
    else
    {
        hdr = *header;
    }

    ret = verify_source (io, &hdr);
    if (ret != DELTA_UPDATE_OK)
    {
        return ret;
    }

    for (uint32_t i = 0; i < hdr.command_count; i++)
    {
        ret = read_delta_exact (io, &op, sizeof (op));
        if (ret != DELTA_UPDATE_OK)
        {
            return ret;
        }

        switch (op)
        {
        case DELTA_UPDATE_OP_COPY:
            ret = read_delta_exact (io, operands, 8);
            if (ret != DELTA_UPDATE_OK)
            {
                return ret;
            }

            ret = do_copy (
                io,
                &hdr,
                sys_get_le32 (&operands[0]),
                sys_get_le32 (&operands[4]),
                &produced,
                &crc);
            break;

        case DELTA_UPDATE_OP_INSERT:
            ret = read_delta_exact (io, operands, 4);
            if (ret != DELTA_UPDATE_OK)
            {
                return ret;
            }

            ret = do_insert (io, &hdr, sys_get_le32 (&operands[0]), &produced, &crc);
            break;

        case DELTA_UPDATE_OP_END:
            /* The count in the header promised more commands than the stream holds. */
            LOG_ERR ("END after %u of %u commands", i, hdr.command_count);
            return DELTA_UPDATE_ERR_TRUNCATED;

        default:
            LOG_ERR ("unknown opcode %u at command %u", op, i);
            return DELTA_UPDATE_ERR_OPCODE;
        }

        if (ret != DELTA_UPDATE_OK)
        {
            return ret;
        }
    }

    /*
     * A trailing END is what distinguishes "the stream ended exactly here" from
     * "the stream was cut short at a command boundary".
     */
    ret = read_delta_exact (io, &op, sizeof (op));
    if (ret != DELTA_UPDATE_OK)
    {
        return ret;
    }

    if (op != DELTA_UPDATE_OP_END)
    {
        return DELTA_UPDATE_ERR_TRUNCATED;
    }

    if (produced != hdr.target_size)
    {
        LOG_ERR ("produced %u bytes, expected %u", produced, hdr.target_size);
        return DELTA_UPDATE_ERR_TARGET_SIZE;
    }

    if (crc != hdr.target_crc)
    {
        LOG_ERR ("target crc mismatch: expected %08x, produced %08x", hdr.target_crc, crc);
        return DELTA_UPDATE_ERR_TARGET_CRC;
    }

    LOG_INF ("reconstructed %u bytes from %u commands", produced, hdr.command_count);

    return DELTA_UPDATE_OK;
}

const char *delta_update_strerror (int err)
{
    switch (err)
    {
    case DELTA_UPDATE_OK:
        return "ok";
    case DELTA_UPDATE_ERR_IO:
        return "io error";
    case DELTA_UPDATE_ERR_MAGIC:
        return "not a DLTA delta";
    case DELTA_UPDATE_ERR_VERSION:
        return "unsupported format version";
    case DELTA_UPDATE_ERR_HEADER_CRC:
        return "corrupt header";
    case DELTA_UPDATE_ERR_SOURCE_SIZE:
        return "base image has unexpected size";
    case DELTA_UPDATE_ERR_SOURCE_CRC:
        return "delta does not match the running image";
    case DELTA_UPDATE_ERR_TARGET_CRC:
        return "reconstructed image failed crc";
    case DELTA_UPDATE_ERR_TARGET_SIZE:
        return "reconstructed image has wrong size";
    case DELTA_UPDATE_ERR_OPCODE:
        return "unknown opcode";
    case DELTA_UPDATE_ERR_RANGE:
        return "copy outside base image";
    case DELTA_UPDATE_ERR_TRUNCATED:
        return "delta truncated";
    default:
        return "unknown error";
    }
}
