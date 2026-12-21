// Declared pair for 115_neg_async_sw_reg_direct_capture: the same design, with the designer's
// quasi-static declaration in 125_declared_async_sw_reg_quasi_static.yaml passed via --declare (see the
// .flags sidecar). Without the declaration every crossing stays
// VIOLATION with conditional --declare guidance; with it they are
// INFO on the declaration, not on structural evidence.
//
// Expected: 0 violations, 0 cautions, 2 infos, 2 crossings.
`include "115_neg_async_sw_reg_direct_capture.sv"
