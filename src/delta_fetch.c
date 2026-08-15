/*
 * CoAP client that pulls a delta from the host update server (see
 * scripts/update_server.py) straight into the staging partition.
 *
 * Why CoAP: block-wise transfer (RFC 7959) is the part that matters. A delta is
 * far larger than a UDP datagram, and CoAP's Block2 gives ordered, acknowledged,
 * resumable-in-principle chunking without dragging in TCP or TLS. Zephyr's
 * coap_client drives the block negotiation, so what is left here is small:
 * receive an offset and some bytes, write them to flash, notice the last block.
 *
 * Nothing is buffered whole. Blocks stream into flash as they arrive, so peak
 * RAM does not scale with the delta's size (REQ-R-4).
 */

#include "delta_fetch.h"

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/coap.h>
#include <zephyr/net/coap_client.h>
#include <zephyr/net/socket.h>

#include <delta_update/delta_update.h>
#include <delta_update/delta_update_flash.h>

LOG_MODULE_REGISTER(delta_fetch, LOG_LEVEL_INF);

struct fetch_state
{
    struct delta_update_stage stage;

    /* Next byte offset we expect. Guards against a transport that reorders or
     * repeats blocks - stream_flash is strictly sequential and would silently
     * write a duplicate block at the wrong place. */
    size_t expected_offset;

    int status;
    bool finished;
    struct k_sem done;
};

static struct fetch_state state;
static struct coap_client client;

/*
 * Zephyr passes response data as a struct rather than a parameter list. This
 * changed during the 4.x series (it used to be six positional arguments), so if
 * you retarget this at an older Zephyr, this signature is the first thing to
 * check - the compiler catches it, but only as an incompatible-pointer warning
 * at the assignment below, not here.
 */
static void on_block (const struct coap_client_response_data *data, void *user_data)
{
    struct fetch_state *st = user_data;

    const int16_t result_code = data->result_code;
    const size_t offset = data->offset;
    const uint8_t *payload = data->payload;
    const size_t len = data->payload_len;
    const bool last_block = data->last_block;

    if (st->finished)
    {
        return;
    }

    /* Negative means transport failure (timeout, socket error); positive is a
     * CoAP response code, where anything but 2.05 Content is a refusal. */
    if (result_code < 0)
    {
        LOG_ERR ("coap transport error: %d", result_code);
        st->status = result_code;
        goto finish;
    }

    if (result_code != COAP_RESPONSE_CODE_CONTENT)
    {
        LOG_ERR (
            "server answered %u.%02u",
            (result_code >> 5) & 0x07,
            result_code & 0x1f);
        st->status = -EIO;
        goto finish;
    }

    if (offset != st->expected_offset)
    {
        LOG_ERR ("block out of order: got offset %zu, expected %zu", offset, st->expected_offset);
        st->status = -EPROTO;
        goto finish;
    }

    if (len > 0)
    {
        const int ret = delta_update_flash_stage_write (&st->stage, payload, len);

        if (ret != 0)
        {
            LOG_ERR ("staging write failed at offset %zu: %d", offset, ret);
            st->status = ret;
            goto finish;
        }

        st->expected_offset += len;
    }

    if (!last_block)
    {
        return;
    }

    LOG_INF ("transfer complete: %zu bytes", st->expected_offset);
    st->status = 0;

finish:
    st->finished = true;
    k_sem_give (&st->done);
}

/*
 * Sanity-check what landed before telling the user it is staged. This only
 * looks at the magic and the header's own CRC - whether the delta applies to
 * *this* image is a question for apply time, when the base image is available
 * to check against.
 */
static int verify_staged (void)
{
    const int present = delta_update_flash_stage_is_present ();

    if (present < 0)
    {
        return present;
    }

    if (present == 0)
    {
        LOG_ERR ("fetched data is not a DLTA delta");
        return -EILSEQ;
    }

    return 0;
}

int delta_fetch (const char *server)
{
    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port = htons (CONFIG_APP_DELTA_COAP_PORT),
    };
    struct coap_client_request request = {
        .method = COAP_METHOD_GET,
        .confirmable = true,
        .path = CONFIG_APP_DELTA_COAP_PATH,
        .fmt = COAP_CONTENT_FORMAT_APP_OCTET_STREAM,
        .cb = on_block,
        .payload = NULL,
        .len = 0,
        .user_data = &state,
    };
    int sock = -1;
    int ret;

    if (server == NULL)
    {
        server = CONFIG_APP_DELTA_COAP_SERVER;
    }

    if (zsock_inet_pton (AF_INET, server, &addr.sin_addr) != 1)
    {
        LOG_ERR ("'%s' is not a dotted-quad IPv4 address", server);
        return -EINVAL;
    }

    memset (&state, 0, sizeof (state));
    k_sem_init (&state.done, 0, 1);

    /* Erase first. Doing this before the socket exists means a delta that never
     * arrives leaves the partition empty rather than holding the previous one,
     * which would otherwise be re-applied on the next boot. */
    ret = delta_update_flash_stage_begin (&state.stage);
    if (ret != 0)
    {
        return ret;
    }

    sock = zsock_socket (AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0)
    {
        LOG_ERR ("socket() failed: %d", -errno);
        ret = -errno;
        goto close_stage;
    }

    ret = coap_client_init (&client, NULL);
    if (ret != 0)
    {
        LOG_ERR ("coap_client_init failed: %d", ret);
        goto close_sock;
    }

    LOG_INF ("fetching coap://%s:%d/%s",
             server,
             CONFIG_APP_DELTA_COAP_PORT,
             CONFIG_APP_DELTA_COAP_PATH);

    ret = coap_client_req (&client, sock, (struct sockaddr *)&addr, &request, NULL);
    if (ret < 0)
    {
        LOG_ERR ("coap_client_req failed: %d", ret);
        goto close_sock;
    }

    if (k_sem_take (&state.done, K_MSEC (CONFIG_APP_DELTA_FETCH_TIMEOUT_MS)) != 0)
    {
        LOG_ERR ("timed out after %d ms", CONFIG_APP_DELTA_FETCH_TIMEOUT_MS);
        coap_client_cancel_requests (&client);
        ret = -ETIMEDOUT;
        goto close_sock;
    }

    ret = state.status;

close_sock:
    zsock_close (sock);

close_stage:
    {
        /* Always finish the stage, even on the error path: it is what releases
         * the flash area. Its own failure must not mask an earlier one. */
        const int finish_ret = delta_update_flash_stage_finish (&state.stage);

        if (ret == 0)
        {
            ret = finish_ret;
        }
    }

    if (ret != 0)
    {
        /* Leave nothing plausible-looking behind for the boot-time hook to
         * pick up. */
        (void)delta_update_flash_stage_erase ();
        return ret;
    }

    ret = verify_staged ();
    if (ret != 0)
    {
        (void)delta_update_flash_stage_erase ();
        return ret;
    }

    LOG_INF ("delta staged; run `delta apply` to reconstruct");

    return 0;
}
