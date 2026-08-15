# Delta update — requirements

**Status: draft.** These are being developed *from* the experiments in this repo, not
handed down to it. Where a requirement is asserted but not yet demonstrated, it says so.
The point of the playground is to move lines out of "assumed" and into "measured".

Identifiers are stable once assigned; strike them rather than renumbering.

## 1. Scope and terms

| Term | Meaning |
| --- | --- |
| **Base image** | The image currently running, and the one a delta is generated against. |
| **Target image** | The image the update is meant to produce. |
| **Delta** | A `.delta` file describing target as a sequence of copies from base plus literal bytes. |
| **Staging area** | Flash partition holding a received delta before it is applied. |
| **Apply** | Reconstructing the target image into the secondary slot from base + delta. |
| **Swap** | MCUboot exchanging the slots on reboot. Distinct from *apply*. |

The distinction between **apply** and **swap** is the one to hold onto: a delta update
is a *reconstruction* step bolted in front of an ordinary MCUboot update. Everything
after reconstruction is stock MCUboot behaviour and inherits its guarantees.

## 2. Functional

**REQ-F-1** — A delta shall reconstruct the target image byte-for-byte.
*Verified* by `tests/delta_update` (`test_round_trip_matches_python`) and by
`delta.py generate`, which applies every delta it produces before writing it out.

**REQ-F-2** — A delta shall be applicable only to the exact base image it was generated
against. *Verified* by `test_rejects_wrong_base_image`. The base is identified by size
and CRC32 of the whole slot-resident image.

**REQ-F-3** — Applying a delta shall not modify the base image. Structural: the base is
the primary slot, opened read-only; the reconstruction target is the secondary slot.

**REQ-F-4** — A failed or rejected apply shall leave a bootable image on the device.
Partly structural, partly ordering: the header, base identity, and size checks all run
*before* the secondary slot is erased. **Not yet demonstrated** under power loss — see
REQ-R-2.

**REQ-F-5** — The device shall detect a corrupt or truncated delta and refuse it rather
than producing a partial image. *Verified* by `test_rejects_truncated_delta`,
`test_rejects_corrupt_header`, `test_rejects_bad_magic`, `test_rejects_unknown_opcode`.

**REQ-F-6** — A reconstructed image shall be booted on trial, not permanently, and shall
revert unless explicitly confirmed. Provided by MCUboot (`BOOT_UPGRADE_TEST` +
`boot_write_img_confirmed()`); the application must not auto-confirm at startup.

## 3. Resource

**REQ-R-1** — The staging area shall be a third flash region, distinct from both image
slots.

Not a design preference — it falls out of the algorithm. `COPY` commands read the base
image while the target is being written, so both slots are in use for the whole apply
pass, and neither can hold the delta. **This is the dominant cost of delta update**:
a device without spare flash for a third region cannot use this technique at all,
regardless of how good the diff algorithm is.

**REQ-R-2** — An apply interrupted by power loss shall be recoverable.
**Open.** Current design restarts the apply from the beginning on next boot, since the
delta survives in staging and the base image is untouched. This is believed sufficient
but is **not yet tested**; the failure mode to probe is a partially-written secondary
slot that MCUboot nevertheless considers a candidate.

**REQ-R-3** — Delta size shall be recorded per release pair, and the staging partition
sized from measurements rather than estimates. Use `delta.py info`. A delta too large
for staging is not a bug; it means that update must fall back to a full image transfer,
and the system must support that fallback.

**REQ-R-4** — Peak RAM during apply shall be bounded and independent of image size.
Structural: the applier streams through two fixed buffers
(`CONFIG_DELTA_UPDATE_COPY_BUF_SIZE`, `CONFIG_DELTA_UPDATE_WRITE_BUF_SIZE`). No allocation, no
whole-image buffering. **Not yet measured.**

## 4. Security

**REQ-SEC-1** — Authorisation of the reconstructed image shall rest on MCUboot's
signature verification, not on any check in the delta format.

The CRC32s in a `.delta` header are *integrity and identity* checks: they catch corruption
and mis-targeting. They are trivially forgeable and must never be read as authenticity.
An attacker who can write to the staging partition can make the device reconstruct an
arbitrary image — and that image still has to carry a valid signature before MCUboot
will boot it. **That is the whole security argument**, and it is why the applier is
allowed to be as simple as it is.

**REQ-SEC-2** — The transport delivering deltas shall be authenticated.
**Deliberately unmet.** The CoAP transport (`scripts/update_server.py` +
`src/delta_fetch.c`) is plain CoAP over UDP: no DTLS, no authentication, no access
control. Anything on the network can read the delta, and anything can impersonate the
server.

This is survivable *only* because of REQ-SEC-1: a forged delta reconstructs an image that
still has to carry a valid MCUboot signature before it will boot. The attacker's reward is
a device that fails to swap. Do not carry this property into anything real — use CoAPS, or
sign the delta itself.

## 4b. Transport

**REQ-T-1** — A failed or interrupted transfer shall not leave a delta that looks staged.
Structural: the staging partition is erased before the first block is written, and
`delta_fetch()` erases it again on any error path. The DLTA magic is therefore the first
thing destroyed and the last thing written.

**REQ-T-2** — Peak RAM during transfer shall not scale with delta size. Structural: CoAP
blocks stream into flash as they arrive via `delta_update_flash_stage_write()`; nothing
buffers the whole delta. **Not yet measured on target.**

**REQ-T-3** — Blocks shall be applied in order, and out-of-order or duplicated blocks
rejected. `delta_fetch()` tracks the expected offset and fails with `-EPROTO` on a
mismatch, because the underlying `stream_flash` writer is strictly sequential and would
otherwise write a repeated block at the wrong place.

**REQ-T-4** — An interrupted transfer shall be resumable. **Open, and currently unmet.**
A failed fetch restarts from block 0. CoAP Block2 could support resumption, but the staging
partition is erased up front, so there is nothing to resume onto. Whether this matters
depends on link reliability and delta size — measure before designing for it.

## 5. Known limitations

- **CRC32 for base identity.** Cheap and adequate for catching mis-targeted deltas;
  a deliberate collision is achievable. Production should key the base image on the
  MCUboot image hash instead. Deliberate trade to avoid a crypto dependency in the core.
- **The matcher is not bsdiff.** `scripts/delta.py` finds unchanged and relocated runs
  but does not model near-matches — the shifted-address patterns that dominate a
  recompiled binary. Deltas will be several times larger than `bsdiff`/`detools` would
  produce. The compensating benefit is an applier with no suffix sort and no decompressor
  on-device.
- **Whole-slot CRC over the base.** REQ-F-2 checks the entire primary slot, including any
  trailing erased bytes MCUboot may write into the image trailer. If trailer writes turn
  out to perturb the CRC, base identity must move to hashing only the image region named
  by the MCUboot header. **Untested — this is the first thing to check on hardware.**

## 6. Open questions

1. Does the MCUboot image trailer change the primary slot's contents after boot, and
   thus its CRC? (Bears directly on REQ-F-2.)
2. Is restart-from-scratch enough for REQ-R-2, or is apply progress needed in
   non-volatile storage?
3. What is the real delta-size distribution across consecutive releases of a firmware
   that actually changes? Until that is measured, the staging partition sizes in
   `boards/` are guesses.
