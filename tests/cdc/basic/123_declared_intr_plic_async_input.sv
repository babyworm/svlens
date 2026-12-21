// Declared pair for 112_neg_intr_plic_gateway_capture: the same design, with the designer's
// async-input declaration in 123_declared_intr_plic_async_input.yaml passed via --declare (see the
// .flags sidecar). Without the declaration every crossing stays
// VIOLATION with conditional --declare guidance; with it they are
// INFO on the declaration, not on structural evidence.
//
// Expected: 0 violations, 0 cautions, 3 infos, 3 crossings.
`include "112_neg_intr_plic_gateway_capture.sv"
