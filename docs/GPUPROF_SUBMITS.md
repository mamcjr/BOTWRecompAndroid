# Android GPU profile submission reasons

Set `LARECOMP_GPUPROF_SUBMITS=1` with `LARECOMP_GPUPROF_AT` for selected warmup frames. Leave per-draw markers off to correlate pass boundaries. In a profile that already has timestamp queries, the renderer saves the reason for selected submissions and prints the tags after retrieving the results.

Each `[gp-submit] after=N reason=...` line refers to a zero-based marker index in the current `[gpuprof]` report. The tag names the policy that requested a submission after that marker. The next mark can be the beginning of a new submission. These tags do not measure GPU idle time or the duration of a tile store.

| Reason | Request |
|---|---|
| `first-part` | Early submission based on the frame's draw count |
| `pass-chunk` | Time budget checked between passes |
| `long-pass` | Time budget checked inside an active pass |

A tag is recorded only if the submission sequence advances by exactly one and the marker cursor stays fixed. Unmarked boundaries are unclassified. An empty submission, a full marker buffer, presentation or an unrelated flush must not be counted as a timed split. The diagnostic adds no GPU timestamp, queue wait or render-pass transition.

For two consecutive G-buffer passes, compare the last mark of the first pass, the submission marker and the label of the second pass. Match attachment metadata separately when available. A time-driven boundary is a reason to investigate scheduling. It does not prove that merging the two passes would preserve dependencies or improve throughput.
