/*
 * ZPAT - a deliberately small copy/insert delta format.
 *
 * This is a teaching implementation, not a competitor to bsdiff or detools.
 * It exists so that both halves of a delta update - the generator (scripts/
 * zpatch.py) and the applier (this file) - stay small enough to read end to
 * end in one sitting.
 *
 * Format (all integers little-endian):
 *
 *   Header, 32 bytes:
 *     0x00  u8[4]  magic "ZPAT"
 *     0x04  u8     format version (ZPATCH_FORMAT_VERSION)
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
 * "is this patch being applied to the image it was built against?". Authorising
 * the reconstructed image is MCUboot's job, via its signature check on swap.
 */

#ifndef ZPATCH_H_
#define ZPATCH_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ZPATCH_MAGIC_0 'Z'
#define ZPATCH_MAGIC_1 'P'
#define ZPATCH_MAGIC_2 'A'
#define ZPATCH_MAGIC_3 'T'

#define ZPATCH_FORMAT_VERSION 1
#define ZPATCH_HEADER_SIZE    32

enum zpatch_op
{
    ZPATCH_OP_END = 0,
    ZPATCH_OP_COPY = 1,
    ZPATCH_OP_INSERT = 2,
};

/* Negative errno-style returns, chosen to not collide with Zephyr's -E* set. */
#define ZPATCH_OK                0
#define ZPATCH_ERR_IO            -1001 /* an io callback failed */
#define ZPATCH_ERR_MAGIC         -1002 /* not a ZPAT stream */
#define ZPATCH_ERR_VERSION       -1003 /* format version not understood */
#define ZPATCH_ERR_HEADER_CRC    -1004 /* header is corrupt */
#define ZPATCH_ERR_SOURCE_SIZE   -1005 /* base image is not the expected size */
#define ZPATCH_ERR_SOURCE_CRC    -1006 /* base image is not the expected image */
#define ZPATCH_ERR_TARGET_CRC    -1007 /* reconstruction did not match */
#define ZPATCH_ERR_TARGET_SIZE   -1008 /* commands produced the wrong length */
#define ZPATCH_ERR_OPCODE        -1009 /* unknown opcode */
#define ZPATCH_ERR_RANGE         -1010 /* COPY reads outside the base image */
#define ZPATCH_ERR_TRUNCATED     -1011 /* stream ended mid-command */

struct zpatch_header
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
 * it); the patch and the target are strictly sequential, which is what lets
 * the target be written straight into flash as it is produced.
 *
 * Every callback returns 0 on success and negative on failure. A short read is
 * a failure, not a partial success - the caller always knows exactly how many
 * bytes it needs.
 */
struct zpatch_io
{
    int (*read_source)(void *ctx, uint32_t offset, void *buf, size_t len);
    int (*read_patch)(void *ctx, void *buf, size_t len);
    int (*write_target)(void *ctx, const void *buf, size_t len);
    void *ctx;
};

/*
 * Read and validate just the header, leaving the patch stream positioned at the
 * first command. Useful for deciding whether a staged patch is applicable
 * before committing to erasing the target slot.
 *
 * Validates magic, version, and header CRC. Does *not* touch the base image, so
 * it cannot tell you whether the source matches - only zpatch_apply() does that.
 */
int zpatch_read_header(struct zpatch_io *io, struct zpatch_header *out);

/*
 * Apply a patch, streaming the reconstructed image to io->write_target.
 *
 * Verifies the base image's size and CRC32 before writing anything, and the
 * target's size and CRC32 after the last command. A non-zero return means the
 * target is incomplete or wrong and must not be marked bootable.
 *
 * `header` may be NULL; pass a header previously filled in by
 * zpatch_read_header() only if the patch stream is still positioned right after
 * the header. Otherwise pass NULL and let this function read it.
 */
int zpatch_apply(struct zpatch_io *io, const struct zpatch_header *header);

/* Human-readable form of the ZPATCH_ERR_* codes, for logging. */
const char *zpatch_strerror(int err);

#ifdef __cplusplus
}
#endif

#endif /* ZPATCH_H_ */
