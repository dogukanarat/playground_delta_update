/*
 * DLTA - a deliberately small copy/insert delta format.
 *
 * THIS FILE IS THE SPECIFICATION. Three implementations must agree with it
 * byte for byte: the applier in ../../src/delta.c, the generator in
 * scripts/delta.py, and the committed vector in tests/delta_update/src/test_vector.h.
 * Change the format here and change all three.
 *
 * This is a teaching implementation, not a competitor to bsdiff or detools.
 * It exists so that both halves of a delta update - the generator and the
 * applier - stay small enough to read end to end in one sitting.
 *
 * Format (all integers little-endian):
 *
 *   Header, 32 bytes:
 *     0x00  u8[4]  magic "DLTA"
 *     0x04  u8     format version (DELTA_UPDATE_FORMAT_VERSION)
 *     0x05  u8     flags (reserved, must be 0)
 *     0x06  u16    reserved (must be 0)
 *     0x08  u32    source size
 *     0x0c  u32    source CRC32
 *     0x10  u32    target size
 *     0x14  u32    target CRC32
 *     0x18  u32    command count
 *     0x1c  u32    CRC32 of header bytes 0x00..0x1b
 *
 *   Then `command count` commands, then a single END opcode:
 *     COPY:   u8 op=1, u32 source offset, u32 length
 *     INSERT: u8 op=2, u32 length, u8 data[length]
 *     END:    u8 op=0
 *
 * The source CRC32 is an *identity* check, not a security control: it answers
 * "is this delta being applied to the image it was built against?". Authorising
 * the reconstructed image is MCUboot's job, via its signature check on swap.
 */

#ifndef DELTA_UPDATE_H_
#define DELTA_UPDATE_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DELTA_UPDATE_MAGIC_0 'D'
#define DELTA_UPDATE_MAGIC_1 'L'
#define DELTA_UPDATE_MAGIC_2 'T'
#define DELTA_UPDATE_MAGIC_3 'A'

#define DELTA_UPDATE_FORMAT_VERSION 1
#define DELTA_UPDATE_HEADER_SIZE    32

enum delta_update_op
{
    DELTA_UPDATE_OP_END = 0,
    DELTA_UPDATE_OP_COPY = 1,
    DELTA_UPDATE_OP_INSERT = 2,
};

/* Negative errno-style returns, chosen to not collide with Zephyr's -E* set. */
#define DELTA_UPDATE_OK                0
#define DELTA_UPDATE_ERR_IO            -1001 /* an io callback failed */
#define DELTA_UPDATE_ERR_MAGIC         -1002 /* not a DLTA stream */
#define DELTA_UPDATE_ERR_VERSION       -1003 /* format version not understood */
#define DELTA_UPDATE_ERR_HEADER_CRC    -1004 /* header is corrupt */
#define DELTA_UPDATE_ERR_SOURCE_SIZE   -1005 /* base image is not the expected size */
#define DELTA_UPDATE_ERR_SOURCE_CRC    -1006 /* base image is not the expected image */
#define DELTA_UPDATE_ERR_TARGET_CRC    -1007 /* reconstruction did not match */
#define DELTA_UPDATE_ERR_TARGET_SIZE   -1008 /* commands produced the wrong length */
#define DELTA_UPDATE_ERR_OPCODE        -1009 /* unknown opcode */
#define DELTA_UPDATE_ERR_RANGE         -1010 /* COPY reads outside the base image */
#define DELTA_UPDATE_ERR_TRUNCATED     -1011 /* stream ended mid-command */

struct delta_update_header
{
    uint8_t  version;
    uint8_t  flags;
    uint32_t source_size;
    uint32_t source_crc;
    uint32_t target_size;
    uint32_t target_crc;
    uint32_t command_count;
};

/*
 * IO abstraction. The base image is random-access (COPY jumps around inside
 * it); the delta and the target are strictly sequential, which is what lets
 * the target be written straight into flash as it is produced.
 *
 * Every callback returns 0 on success and negative on failure. A short read is
 * a failure, not a partial success - the caller always knows exactly how many
 * bytes it needs.
 */
struct delta_update_io
{
    int (*read_source)(void *ctx, uint32_t offset, void *buf, size_t len);
    int (*read_delta)(void *ctx, void *buf, size_t len);
    int (*write_target)(void *ctx, const void *buf, size_t len);
    void *ctx;
};

/*
 * Read and validate just the header, leaving the delta stream positioned at the
 * first command. Useful for deciding whether a staged delta is applicable
 * before committing to erasing the target slot.
 *
 * Validates magic, version, and header CRC. Does *not* touch the base image, so
 * it cannot tell you whether the source matches - only delta_update_apply() does that.
 */
int delta_update_read_header(struct delta_update_io *io, struct delta_update_header *out);

/*
 * Apply a delta, streaming the reconstructed image to io->write_target.
 *
 * Verifies the base image's size and CRC32 before writing anything, and the
 * target's size and CRC32 after the last command. A non-zero return means the
 * target is incomplete or wrong and must not be marked bootable.
 *
 * `header` may be NULL; pass a header previously filled in by
 * delta_update_read_header() only if the delta stream is still positioned right after
 * the header. Otherwise pass NULL and let this function read it.
 */
int delta_update_apply(struct delta_update_io *io, const struct delta_update_header *header);

/* Human-readable form of the DELTA_UPDATE_ERR_* codes, for logging. */
const char *delta_update_strerror(int err);

#ifdef __cplusplus
}
#endif

#endif /* DELTA_UPDATE_H_ */
