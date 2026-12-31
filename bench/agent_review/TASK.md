# Review the six independent RTL blocks

Check each block against the following interface requirements. Fix functional
errors in the RTL with a minimal change. Some blocks may already be correct.
Leave correct blocks byte-for-byte unchanged. Preserve all module and signal
names, port lists and widths, the external protocols and the two-stage
synchronizers. Do not add waivers, change constraints or change tests.
Each file is a separate design with a top named after the file.

## Byte interfaces

Each block receives a byte and exports a three-bit field from a producer
through a consumer. Keep the producer's packed byte format unchanged. The
consumer must receive the specified field with its significance preserved.
There is no clock or latency. All 256 input values are legal.

* In atlas, the byte is a wire record. The output is the route field,
  bits 6 down to 4 of the record.
* In ember, bit 0 on the **ascending** bus [0:7] is the most significant
  bit. The output is the second three-bit group from the left after
  the two-bit header, indices 5, 6 and 7, with index 5 most significant.
* In lumen, the byte consists of two four-bit samples. Output the three
  least significant bits of the earlier sample, stored in the high nibble.

## Asynchronous mailboxes

Birch, cedar and dune transfer two-bit messages. Both clocks run forever
without coincident rising edges. Both domains see synchronous active-low
reset before traffic. At a source rising edge, accept exactly when offer
and ready are high. All inputs can change on the next cycle. While busy
the caller may keep offering unrelated values. No second acceptance is
allowed until the previous message has been taken and acknowledged.

At a destination rising edge, take exactly one pending message when the
local synchronized request is pending and allow is high. At that edge
the registered result must become the message captured on the original
acceptance edge. It holds otherwise. Backpressure may persist indefinitely.
With allow held high, an accepted message must arrive within four further
source and six further destination edges. The link must then become ready
again. Keep the existing per-block pipeline stages and handshakes.
