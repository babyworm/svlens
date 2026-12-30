# Earlgrey USB divider feedback through the receiving FFs

A 350-unit bypass ACK pulse during boot advances system reset release by
200 units, yet FF1 sees the link change one USB edge later. In the
[gate profile](expected.csv), FF1 samples after USB edge 16 instead of
15. The same delay occurs when a pulse reaches the divider during VBUS
reconnection. Moving that pulse 50 units later makes the divider miss it.

These traces follow `u_usbdev.usbdev_impl.u_usbdev_linkstate.link_state_q[2:0]`
through `u_usbdev.cdc_usb_to_sys.u_sync_{1,2}.q_o[13:11]` in `top_earlgrey`.
Only bit 0 of the link changes in simulation. The ACK pulses exercise the
digital top input. The pinned ASIC wrapper ties ACK Off. Only `before`
and `after` use that tie. These conditional results leave CAUTION-987
unproven at chip level. Neither metastability nor a consumer failure
is modeled here.

## Reproduce

Use Python 3.10+, Icarus Verilog and the [OpenTitan setup](../../README.md)
at `ed044fc9760bdf9fc075d0015ba1db07fa075355`. Reuse trusted output
from [hold_usb_clocks](../../hold_usb_clocks/README.md) and, for the
optional SAT run, [hold_usb_review](../../hold_usb_review/README.md).
The SAT run uses Yosys with Slang. From the repository root, choose a
new output directory.

```sh
b=bench/opentitan/hold_usb_roots/receiver
python3 -B -m unittest discover -s "$b" -v
python3 -B "$b/receiver.py" --dut build/usb-clocks/dut.v \
  --link build/usb-reconnect/dut.json --output build/usb-root-receiver
diff -u "$b/expected.csv" build/usb-root-receiver/observed.csv
python3 -B "$b/receiver.py" --check build/usb-root-receiver
```

Omit `--link` to run just the clock and receiver replay. The runner
checks the AST source hashes and ordered Earlgrey filelist digest.
It records the supplied netlist digests. Verify their provenance separately.
The read-only `--check` uses the eleven simulation VCDs and Python alone.
The optional `proof/` directory contains the SAT script, log and witnesses.

## Clock and reset boundary

The [AST validity harness](../../hold_usb_ast/README.md) drives ideal
oscillators from real AST requests and uses the original clock-valid
synchronizers. AON, main, IO and USB periods are 48,000, 96, 100 and 200
scaled units. The bench supplies main power good, slow validity and
peripheral responses. Scan is Off, bus requests and writes are absent,
USB is in J and DIO[13] supplies VBUS. These are specific boundary
conditions. The released constraints alone do not fix this timing or boot.

External reset asserts at 5 and releases at 144,020. No register state is
deposited. The checker uses two ACK stages on the ungated divider to
predict both polarities of raw, divided and passed clocks. It compares
those edges with the VCD and checks AON POR after 38 rises, the real IP
request, software and root enables, clock status and both leaf resets. The slow handshake
latencies are regression expectations for these responses. A gate passes
the first rise after its enable. Each leaf releases on its second raw
rise after `rst_sys_src_n[1]`. The release rise still samples reset.

* `por` ends before divided POR releases. `gate` crosses one divider
  rise while the gate is closed. The next rise enables the gate and
  shortens the next period. The first passed system rise moves from
  2,570,750 to 2,570,550, well before either receiver can sample data.
* `hit` and `miss` differ only in ACK timing. `flip` uses the other USB
  phase. In `tight` only one USB update separates the two system samples.
* `wait_rom` transfers data with CPU fetch Off. In `wait_otp` both
  clocks pass under reset and low power remains asserted. That control
  has no active sample or SAT result.

## Reading the data-hold labels

`ack_at`, `first_sys`, `status`, `source` and both release times are
absolute. The 4,800-unit observation starts at 3,120,221. `previous` and
`capture` bound the first system interval spanning USB edge 15. They,
`change` and the first FF2 update (`ff2`) are offsets. `after_u` counts
completed USB updates at capture. The checker follows both FFs through
the final edge. In `after`, FF1 returns to zero there while FF2 stays high.

[The SAT check](proof.py) uses the ordered passed edges and VBUS levels
from each active VCD. It checks the separate D-pin equations, then proves
both flags at that one capture with arbitrary binary initial pipeline,
filter, link and receiver values. Local resets stay released, override
and writes stay off, and other inputs to this cut are free. Each proof
also requires a concrete model with every FF update replayed.

Nine six-high profiles have `late=1` (source changed since the previous
sample) and `changed=1` (FF1 sampled a different word). Five highs in
`short` give two zero flags. These ten profiles yield seven distinct
ordered input sequences. The SAT result covers these flags under the
supplied schedules. It provides no proof that the chip can generate them.
