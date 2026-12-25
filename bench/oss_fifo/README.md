# Async FIFO recognition outside OpenTitan

The checker recognizes ZipCPU's default `afifo` even after renaming the module,
pointers and memory. It also recognizes three-stage synchronization. The
default `axis_async_fifo` remains unrecognized. These two designs and controlled
edits give no population-wide accuracy estimate.

## Reproduce

From the repository root with a built binary and a new output directory, run

```bash
python3 bench/oss_fifo/run.py --svlens build/svlens --output build/oss-fifo
```

The runner uses the Python standard library. It fetches two pinned files,
verifies their SHA-256 digests and runs `svlens cdc` with default settings.
For offline use, pass `--source-dir DIR` containing the same two files.

* [ZipCPU/wb2axip afifo.v at 2e8d3bc](https://github.com/ZipCPU/wb2axip/blob/2e8d3bc2d26ddc33d1881022a2a2b9d3f0c16b9b/rtl/afifo.v)
* [alexforencich/verilog-axis axis_async_fifo.v at 48ff7a7](https://github.com/alexforencich/verilog-axis/blob/48ff7a7e2ef782cf778d47910cf85835c64b1bce/rtl/axis_async_fifo.v)

Upstream RTL and mutations live in temporary directories. Each case leaves a
`cdc_report.json`. The aggregate `evaluation.json` records counts, FIFO roles,
upstream revisions and hashes of the binary and analyzed inputs. The runner
fails if a storage crossing disappears, the tool fails, or any of the eight
ZipCPU or nine verilog-axis checks below fails.

## Measured results

Counts are VIOLATION / CAUTION / INFO with structural Gray proof required for
both pointers.

| ZipCPU check | Counts | Evidence |
| --- | --- | --- |
| `default` | 0 / 0 / 3 | Both pointer chains are `two_ff`. Storage has `async_fifo`. All three report `proven`. |
| `neutral_names` | 0 / 0 / 3 | The same roles survive renaming the module to `queue`, pointers to `sent` and `seen`, and memory to `bank`. |
| `binary` | 1 / 1 / 1 | Loading the binary next address directly triggers `Ac_cdc04` on the write pointer and `Ac_cdc01` on storage. |
| `binary_renamed` | 1 / 1 / 1 | Renaming only the binary source from `wgray` to `wptr_gray` preserves both findings. |
| `bypass` | 3 / 0 / 1 | Both write-pointer receivers sample the source directly. Both paths and storage are violations. |
| `opposite_edge` | 1 / 2 / 2 | Falling-edge data capture loses the storage exemption. Both rising-edge pointer annotations remain. |
| `three_stages` | 0 / 0 / 3 | Both pointers have `three_ff` and `sync_stages=3`. Storage keeps `async_fifo`. |
| `write_when_full` | 0 / 1 / 2 | The memory write omits `!o_wr_full` from the pointer guard. Storage raises `Ac_cdc13`. |

On `9ec3834` the rename alone changed the binary variant to **0 / 1 / 2**.
The pointer still raised a caution, but `gray_evidence: named` lowered storage
to INFO and changed the default CDC exit code from 1 to 0.

## Where generalization stops

The guard check requires the binary counter to index memory and a single
guarded write at each endpoint. It compares conjunctions of one-bit tests
with polarity preserved. A proper nonempty subset on storage raises a caution.
The mutant exits 0 by default and 1 under `--strict`.
A second check raises the same caution for any other RTL, up to a memory of
8,192 bits, when the memory can be written while the write pointer waits for the
read side. It also flags a correct FIFO that always leaves the entry at the write
address free. A guard that reads the full flag in the wrong way remains INFO, with
a recommendation to check the write. Unknown addresses and external traffic
assumptions remain outside both checks.
Gray proof covers encoding only.

The [directed simulation](protocol/README.md) exercises an actual write while
full, empty reads and reset. It confirms an overwrite for this mutation and
stimulus. It cannot establish general FIFO safety.

## Verilog-axis safety checks

All nine cases require an `Ac_cdc01` violation from `mem` to
`m_axis_pipe_reg` without FIFO credit. Extra findings are allowed. Counts
below describe the measured run. The checks use specific paths.

| Case | Counts | Additional check or change |
| --- | --- | --- |
| `axis` | 1 / 4 / 8 | Both pointer chains must be `two_ff` with two stages. |
| `axis_binary`, `axis_step_two` | 1 / 4 / 8 each | Return binary from `bin2gray` or advance the read pointer by two. The changed pointer must retain at least a caution without FIFO credit. |
| `axis_ignore_empty`, `axis_ignore_full`, `axis_ignore_reset` | 1 / 4 / 8 each | Remove one check from read acceptance or input readiness. |
| `axis_address_zero`, `axis_force_valid` | 1 / 4 / 8 each | Read only row zero or set the first pipeline valid bit even on a bubble. |
| `axis_bypass` | 3 / 2 / 9 | Both read-pointer receivers sample the source directly. Each must raise an `Ac_cdc01` violation. |

All seven edits preserve the original crossing counts. Each must add its
own [fifo_review code](../../docs/schema/cdc_report.md) to the storage
violation. The benchmark checks for the exact code and its absence on the
original and bypass control. It also writes the codes to evaluation.json.

| Edit | Required storage review |
| --- | --- |
| Binary write pointer | `binary_write_pointer` |
| Advance the read pointer by two | `read_pointer_stride` |
| Remove empty, full or synchronized reset control | `empty_guard`, `full_guard` or `clear_guard`, respectively |
| Read row zero or force valid | `fixed_read_address` or `unconditional_valid`, respectively |

These results measure diagnostic specificity on the selected edits. They
do not count as new CI gate failures. The original already fails the gate.

In the default RTL, `mem` can feed the output pipeline even when empty.
The valid bit and pointer advance have additional guards. Reset can also
drop or terminate an interrupted frame. A storage exemption would need
evidence that only valid data reaches consumers, including under stalls
and reset. Both 13-bit pointers are proven to hold a Gray code, but they keep
an `Ac_cdc03` caution, since each meets a reset synchronizer in the same logic.
A binary write pointer and a read pointer that advances by two raise
`Ac_cdc04` instead. The unpacked output pipeline makes the single-storage
check ambiguous.
Frame FIFO mode uses a separate commit handshake and can roll back the
write pointer. These nine runs keep that mode disabled.

A [separate Verilator run](protocol/README.md#axi-stream) distinguishes
all seven edits using protocol and internal checks. The reset case uses
LAST_ENABLE=0 with a matching control. The static check flags the missing condition even when a later frame flush can mask it.
