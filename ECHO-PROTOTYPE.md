# Native D-Star echo — experimental

XLXD can record a local **DCS, DExtra or DPlus** transmission and play it
back only to the originating client. Playback preserves native AMBE voice
and slow data without transcoding. Other protocols and reflector interlinks
cannot use echo. A first functional test with real equipment passed for all
three protocols, see [Field test](#field-test). Echo remains experimental and
is disabled by default.

This is an experimental extension of the DCS prototype at `4580e45` on
`feature/native-echo`. The base is upstream XLXD 2.7.2, archive commit
`5428e412f15df6c4a3d6504069d94526f66ccd42`. Existing GPL notices are retained.
No external XLXEcho source was incorporated. This extension is included in
XLXD 2.7.3-beta.1.

## Configuration

Echo is disabled by default. These startup settings require a restart.

```ini
[ECHO]
ENABLE=0
MODULE=Z
MAX_RECORDING_SECONDS=60
PLAYBACK_DELAY_MS=1000
```

| Setting | Meaning |
| --- | --- |
| `ENABLE` | Use `0` for normal operation or `1` for echo testing. |
| `MODULE` | Choose one available module letter dedicated to echo. |
| `MAX_RECORDING_SECONDS` | Limit each recording to 1–120 seconds. |
| `PLAYBACK_DELAY_MS` | Wait 500–5000 ms after stream close before playback. |

Do not interlink the selected module or use it for ordinary QSOs while
echo is enabled. Only one recording or playback can occupy it at a time.

## Operation

Only a linked local DCS, DExtra or DPlus client can record. The original
protocol and exact UDP endpoint must identify one client. Existing gatekeeper
and protocol checks still apply. DPlus learns the reflector module when the
client becomes master. No external registration or codec channel is needed.

With echo enabled, native stream lookup checks the UDP port as well as the
address, including for ordinary traffic. Pending and promoted entries also
check the protocol and endpoint. Conflicting echo and ordinary destinations
on the same link and stream ID cause the ambiguous input to be discarded.
Clients that change source ports should establish a new link.

The module is reserved from stream admission through the end of playback.
Competing transmissions receive no late entry. The echo path attaches a null
codec immediately and never requests AMBEd. The module router consumes the
private queue exclusively. No copy enters the ordinary client or peer queues.

The admission header and original D-Star voice packets stay in memory.
A steady-clock deadline runs from admission. A second limit allows 50 voice
frames per configured second and one terminal frame. Both limits apply before
queue growth. Empty, incomplete, expired or over-limit recordings are discarded.
The terminal frame must arrive before the deadline. The input RX task closes
the stream on EOT, inactivity, cancellation or expiry.

After close, the originating protocol TX task takes the recording, waits the
configured delay and sends one voice frame per nominal 20 ms. Normal TX work
continues between frames. Playback has a fresh stream ID and protocol RPT2.
Native voice and slow data pass through unchanged. Each encoder supplies its
own end marker.

- DCS includes the header in each packet and generates a new sequence and
  text tail, as in the original direct echo path.
- DExtra sends five initial XRF headers.
- DPlus uses the existing REF/XRF client rules and repeats the header every
  21 voice frames.

A per-recording link token distinguishes reconnects even at the same address,
port and callsign. Unlink, repeated login, replacement, a new transmission
accepted on another module, loss of eligibility, send failure or shutdown
cancels playback. A recognized local reconnect invalidates the old token
before the reply, even for a module change or a DPlus connect before login.
The destination is never selected from the broadcast cache.
A local UDP link cannot establish who physically receives the RF retransmission.

Returned playback IDs are filtered for the original protocol and endpoint
during delay and playback and for up to 1.6 seconds afterwards. The history
holds at most one entry per compiled module in total, evicting the oldest
first. Reusing an ID on the same link within this interval can suppress a
legitimate transmission. A different endpoint can use the same playback ID.

## Known limitations and validation

The reflector cannot detect silent reuse of a UDP endpoint or recall
datagrams already sent. Playback filtering cannot stop a loop returning
through a different endpoint. DPlus echo keeps a 21-frame header cadence
across the legacy eight-bit counter rollover and omits a repeat after EOT.
Historical receivers may handle these boundaries differently.

Offline memory checks covered repeated recording and cancellation cycles.
Full daemon shutdown and concurrent peer cleanup during stream close remain
unverified.

Offline tests use synthetic packets, in-memory send capture and no live
reflector. Hardware receive turnaround, real network timing, socket platform
support for per-message IP_TOS, and receiver behavior under loss still need
independent validation. Verify that the module is not interlinked before you
enable echo.

## Field test

On 25 December 2026, echo was tested on module Z of a public reflector running
2.7.3-beta.1, with the default recording limit and playback delay. The operator
heard the returned audio with every protocol.

| Protocol | Equipment | Recordings in the log | Result |
| --- | --- | --- | --- |
| DCS | Not recorded | 2 | Audio returned |
| DExtra | Pi-Star | 1 | Audio returned |
| DPlus | BabyStar | 3 | Audio returned |

The recordings were open for 2 to 4 seconds. The log shows that none of them
requested an AMBEd channel or opened a stream on another module. XLXD does not
log the playback itself, so the returned audio is confirmed by the operator only.

With echo enabled, 36 transcoded calls on ordinary modules also completed
without a lost AMBEd packet. All were shorter than six seconds, and none ran in
parallel.

**Not recorded:** the exact playback delay, the callsign shown during playback,
and whether each recording was returned only once.

**Not tested:**

- A second station on the echo module, during recording or playback
- Calls on another module during playback
- Unlink during playback
- Recordings longer than the limit, and many recordings in a row
- Different DExtra revisions, and DPlus REF and XRF clients separately
