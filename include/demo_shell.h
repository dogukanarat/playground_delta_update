/*
 * Shell commands for driving a delta update by hand.
 *
 * Application-private header. The delta library knows nothing about any of
 * this - it exposes reconstruction, and the policy of when to reconstruct,
 * when to request a swap, and when to confirm lives here in the demo.
 */

#ifndef DEMO_SHELL_H_
#define DEMO_SHELL_H_

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Reconstruct the image described by the staged delta into the secondary slot,
 * logging the outcome. Safe to call when nothing is staged - it says so and
 * returns.
 *
 * Shared with main.c because the boot-time path and the `delta apply` command
 * must behave identically; a demo where the manual path and the automatic path
 * differ teaches the wrong thing.
 */
void demo_apply_staged_delta (void);

#ifdef __cplusplus
}
#endif

#endif /* DEMO_SHELL_H_ */
