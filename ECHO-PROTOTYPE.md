# Native echo prototype — review only

Base: upstream XLXD 2.7.2, archive commit 5428e412f15df6c4a3d6504069d94526f66ccd42.
This is an experimental proposal, not a release. Existing GPL notices retained.
No external XLXEcho source was incorporated.

## Scope
Local DCS/D-STAR only. A dedicated module suppresses normal protocol fan-out;
other modes and peer-originated streams on that module are not replayed.
Record the routed header and frames, require a terminal frame, discard incomplete
or oversized recordings, wait for the input stream to close, reserve the module,
then replay at nominal 20 ms intervals to the original still-linked local DCS
client only. The DCS encoder is reused, without the normal peer forwarding path.
No disk recordings. Fresh nonzero playback stream ID, distinct from input ID;
not globally collision-checked. No new transcoding implementation.

## Configuration
[ECHO] ENABLE=0 by default; MODULE=Z; MAX_RECORDING_SECONDS=60 (1–120);
PLAYBACK_DELAY_MS=1000 (500–5000). Restart required. Do not interlink this module.
Do not enable on production until reviewed and tested. Existing normal modules
retain their existing routing path. Other protocols are intentionally unsupported
on the dedicated echo module in this prototype.

## Validation
Full source build using the existing C++11 makefile succeeded in the review
container. No RF, live network, sanitizer or concurrency tests were performed.
No production deployment. Version remains 2.7.2 to avoid implying a release.

## Review and test checklist
- Verify stream ownership snapshot and close/reservation/late-entry interactions,
  including concurrent new headers and pending promotion during playback.
- Verify direct DCS socket sends from router thread are safe alongside TX/RX.
- Test same-client playback, unlink/relink, peer input, other protocols, missing
  last frame, overlong stream, empty transmission, shutdown during replay.
- Verify DCS sequence, slow data, callsign/header identity and stream ID behavior
  on real hotspots/repeaters. Review whether playback should use a reflector
  identity instead of the recorded sender identity. Check timing drift and
  whether the original gateway has returned to receive mode.
- Test with ASan/UBSan and TSan separately; verify disabled-mode regression.
- Review rate limiting, client identity reuse, late-entry cleanup, and policy
  for other clients during recording/playback before enabling publicly.
- Extend to DExtra/DPlus/DMR/YSF only after protocol-specific egress and peer
  exclusion are designed and tested. No claim of multi-protocol support yet.
