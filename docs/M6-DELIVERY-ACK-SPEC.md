# M6 — Directed-Message Delivery ACK + Retry (spec)

**Status:** proposed (2026-07-22). Extends MVP #8 (directed messaging, M0–M5, hardware-validated).
**Owner flow:** wire-contract items here go through **protocol-guardian** before firmware/app implement.

## Problem

Today a directed message is *fire-once, blind*:

1. App writes `SendMsg{dest,text}` to its BEE (BLE, with response).
2. BEE seals it and hands it to gossip, which broadcasts **one** `MT_MSG` frame.
3. If the recipient BEE hears it *and* its phone is connected+subscribed, it decrypts and
   notifies `MsgStream`. Otherwise the message is dropped — the receiver's `msg_box_rx` ring
   (depth 6) is drained **only while `s_connected`** and drops on overflow.

There is **no acknowledgement and no retry**. The app's "sent" bubble only means "the BLE write
to my own BEE returned success" — it says nothing about whether the message reached the other
person. This is the exact ambiguity behind the "I sent another one and it never made it" blackout:
un-observable, un-recoverable, indistinguishable from success in the UI.

On-hardware measurement (2026-07-22, A544↔4CE0): when both units are freshly booted and connected,
mesh delivery is **10/10, zero loss** (`rxg` +10 for 10 sends, `dup/authf/rxd = 0`). So the transport
is reliable in practice — the defect is the **absence of confirmation**, not packet loss. The fix is
to make delivery *observable and self-healing*, so root-causing an unreproducible blackout stops
mattering: a message is either confirmed delivered or visibly fails.

## Goals

- Sender learns whether a message was **delivered to the recipient's phone**.
- **Automatic retry** on loss, converging without user action.
- **Visible per-message state** in the app: `sending → delivered` or `failed`.
- Survive the recipient's phone being **briefly** disconnected (within the retry window).
- Preserve every security invariant: ACKs authenticated + private, no new plaintext at rest,
  mesh relays blind, no nonce reuse.

## Non-goals (deferred, not M6)

- **SD store-and-forward** for long recipient-phone absence (late delivery after the sender has
  given up). MVP = *deliver within the retry window or fail honestly*.
- Read receipts (distinguishing "delivered to phone" from "seen by human").
- Group / multicast messaging.

---

## Design: send-then-acknowledge (not pre-send handshake)

A pre-send "is the path clear?" handshake adds a round-trip to every message and still can't cover
"phone left after the go-ahead." Instead: **send optimistically, acknowledge on delivery, retry
until acknowledged.** Standard reliable-messaging shape (cf. Meshtastic `want_ack`).

```
App(A)            BEE_A                     mesh          BEE_B                 App(B)
  │ SendMsg{dest,id,text}                                   │                     │
  ├───────────────►│ seal DATA(id)                          │                     │
  │  (bubble=sending)│ ─ pending[id]={frame,tries,next_tx} ─┤                     │
  │                │ ══ MT_MSG DATA ═════════════════════►  │ decrypt             │
  │                │                                        │ new (src,id)?       │
  │                │                                        │  ├─ notify MsgStream─►│ (received)
  │                │                                        │  └─ seal ACK(id)     │
  │                │  ◄═════════════════ MT_MSG ACK ════════│ ══►                 │
  │                │ ACK(id) → drop pending[id]             │                     │
  │ MsgStatus{id,delivered}                                 │                     │
  │◄───────────────┤  (bubble=delivered ✓)                 │                     │
```

- If the **ACK is lost**, BEE_A retries DATA; BEE_B sees a duplicate `(src,id)`, does **not**
  re-notify the phone, but **re-sends the ACK**. Converges.
- If BEE_B's phone is **away**, BEE_B cannot deliver → does **not** ACK → BEE_A keeps retrying
  until the phone returns (within the window) or the window expires → `failed`.

---

## Wire-contract changes (protocol-guardian)

### 1. DM inner frame gains a `kind` byte (folded into AAD)

Current inner frame (`proto/msg.h`): `dest:u16 src:u16 msg_id:u16 nonce[12] ct_len:u8 ct[] tag[16]`,
AAD = 6-byte cleartext `{dest,src,msg_id}`.

**New:** insert `kind:u8` after `msg_id`:

```
off  size  field
0    2     dest_id  (u16 LE)
2    2     src_id   (u16 LE)
4    2     msg_id   (u16 LE)
6    1     kind     (u8)     0x00 = DATA (has ciphertext), 0x01 = ACK (ct_len = 0)
7    12    nonce
19   1     ct_len   (u8)
20   ct_len ct
20+ct_len 16 tag
AAD = bytes 0..6 = {dest, src, msg_id, kind}  (7 bytes)
```

- `MSG_FRAME_HDR` 19 → 20; `MSG_FRAME_MAX` 195 → 196. Budget unchanged otherwise (still ≤ gossip
  `TX_PAYLOAD_MAX`).
- **`kind` in the AAD** is the security-critical part: a DATA frame cannot be replayed/altered into
  an ACK (or vice-versa) without breaking the GCM tag, so a peer can't forge "delivered."
- **ACK frame** = `kind=0x01`, `ct_len=0`; the 16-byte tag authenticates the empty-payload frame
  under the pairwise DM key. Only the true recipient (holder of the shared key) can mint a valid
  ACK for a given `msg_id`.
- **Gossip layer is unchanged** — DATA and ACK are both `MT_MSG` (0x04), dest-routed and relayed
  blind. Only `ble_bridge`, *after* the DM open, branches on `kind`.

### 2. `SendMsg` characteristic body carries the app-assigned `msg_id`

`0xBEE00503` body: `{dest:u16, text}` → **`{dest:u16, msg_id:u16, text}`**.

The **app assigns `msg_id`** (per-peer monotonic u16, seeded from a persisted counter) so it can
correlate the later ACK back to the exact bubble without a separate handshake token. The BEE uses
that id verbatim in the frame, the pending table, and the receiver's dedup key.

### 3. New notify characteristic `MsgStatus` `0xBEE00505`

Body `{msg_id:u16, state:u8}` — `0x00 delivered`, `0x01 failed`. BEE_A notifies this when it gets
the ACK (delivered) or exhausts retries (failed). `MsgStream` (0x0504, inbound) is unchanged.

### 4. Dart mirror + docs

- `protocol/msg.dart`: `kind`; `buildSendMsg(dest, msgId, text)`; `MsgStatus` parse; parity tests.
- `docs/ARCHITECTURE.md §5.4`, `docs/PROTOCOL.md §0x04` (kind + ACK semantics), GATT table (0x0505).

---

## Firmware changes (`firmware-idf/src/mod_idf/ble_bridge_idf.cpp`, `firmware/src/proto/msg.*`)

- **`proto/msg.{h,cpp}`**: add `kind` to pack/unpack + AAD; bump `MSG_FRAME_HDR`/`MAX`.
- **Sender (`A_SENDMSG`)**: parse `msg_id`; seal DATA; push to `msg_box_tx`; insert into a **pending
  table** `{msg_id, dest, sealed_frame_copy, tries, next_tx_ms}` (cap ~8).
- **Retry loop** (in `ble_task`, `millis()`-driven): for each pending entry past `next_tx_ms`,
  **re-push the identical sealed frame** (same nonce/tag — this is the *same* message, so no
  nonce-reuse hazard), `tries++`, `next_tx_ms = now + backoff`. Backoff e.g. 4s → 8s → 12s,
  `MAX_TRIES = 5` (~30–40s window, tunable). On exhaustion → notify `MsgStatus{id,failed}`, evict.
- **Receiver (`deliver_inbound`)**: after DM open, branch on `kind`:
  - **DATA**: check `(src,msg_id)` against a **delivered-set** (small ring):
    - new → notify `MsgStream` (only meaningful if phone connected+subscribed), record
      `(src,msg_id)`, then **seal + send an ACK** (`kind=1, dest=src, src=me, same msg_id`) via
      `msg_box_tx`.
    - duplicate → **do not re-notify** the phone; **re-send the ACK** (the earlier one was lost).
  - **ACK**: look up `msg_id` in the pending table → drop it → notify `MsgStatus{id,delivered}`.
- Consider bumping `MSG_BOX_DEPTH` (6 → 12) to absorb retry + ACK traffic.
- **`gossip.cpp` unchanged.**

## App changes (`mobile-app/`)

- **`protocol/msg.dart`**: `kind`; `buildSendMsg(dest,msgId,text)`; `MsgStatus` decode; tests.
- **`ble_service.dart`**: per-peer `msg_id` counter (persisted seed); `ChatMessage.state`
  (`sending | delivered | failed`; inbound = `received`); subscribe `MsgStatus` → update the bubble
  by `msg_id`; `sendMessage` appends `sending` and correlates on the notify.
- **`main.dart` `_ConversationPage`**: render per-bubble state (spinner / ✓ / ✗), optional
  tap-to-retry on `failed`.

---

## Security review checklist (security-reviewer, before commit)

- `kind` is in the GCM AAD → DATA/ACK cannot be cross-forged or replayed across kinds. ✔
- ACK authenticity: only the shared-key holder can produce a valid tag for `(dest,src,msg_id,ACK)`.
  A relaying peer cannot forge "delivered." ✔
- **No nonce reuse:** a retry re-emits the *byte-identical* sealed frame (same plaintext, same
  nonce) — permitted under GCM (reuse is only catastrophic with *different* plaintext under the same
  key+nonce). A *new* message always draws a fresh nonce. ✔
- No new plaintext at rest: ACK payload is empty; pending table stores the already-sealed frame. ✔
- Mesh still relays blind (`MT_MSG` unchanged); dedup `(src,msg_id)` prevents double-delivery. ✔
- Bounded resources: pending table cap, retry cap, delivered-set ring — no attacker-driven growth
  from replayed frames (dedup + fixed caps). ✔

## Edge cases

| Case | Behaviour |
|---|---|
| ACK lost | Sender retries DATA → receiver re-ACKs, no re-deliver → converges |
| DATA delivered but sender gave up first (slow mesh) | Late ACK ignored; app shows `failed` though phone got it (false negative). Mitigate with a generous window |
| Phone away entire window | `failed` (honest). Future SD store-and-forward covers late delivery |
| Retry duplicates at receiver | `(src,msg_id)` delivered-set dedups delivery; still re-ACKs |
| `msg_id` wrap (65535) | Dedup window is short; negligible collision risk |
| Many pending / retry storm | Pending cap (~8) + `MAX_TRIES` bound it |
| Bidirectional concurrent | Symmetric; independent `msg_id` spaces per `src` |

## Validation plan (on hardware, 2 BEEs + 2 phones)

1. **Happy path:** send → app shows ✓ delivered; receiver serial shows deliver + ACK emit; sender
   serial shows ACK rx + pending cleared. Both directions.
2. **Brief phone drop:** disconnect receiver's phone, send → sender retries (serial); reconnect
   within window → delivers + ✓. Reconnect *after* window → app on receiver still shows the message,
   sender shows ✗ (documented false-negative).
3. **Receiver BEE down:** power the receiver off briefly, send → sender exhausts retries → ✗.
4. **Retry dedup:** force a retry (short window) → confirm the receiver renders the message **once**
   but ACKs each retry.
5. Protocol parity tests green; `crypto_dm` DATA+ACK selftest green.

## Effort / sequencing

1. **protocol-guardian** — lock the frame/`kind`, `SendMsg` v2 body, `MsgStatus` 0x0505; update
   ARCHITECTURE/PROTOCOL; keep C++/Dart in sync. *(small)*
2. **firmware-engineer** — `proto/msg` kind; pending/retry/ACK/dedup; `MsgStatus` char. *(~1 day)*
3. **flutter-engineer** — msg_id + states + UI. *(~half day)*
4. **security-reviewer** — the checklist above.
5. Reflash both units; run the validation plan.

**Runway note:** competes with app-UI polish + swarm validation for the ~2-week DEFCON window.
Recommended anyway — confirmed delivery is core to MVP #8 and retires the blackout class of bug.
