// Declared pair for 108_neg_lc_direct_capture: the same design, with the designer's
// quasi-static declaration in 121_declared_lc_quasi_static.yaml passed via --declare (see the
// .flags sidecar). Without the declaration every crossing stays
// VIOLATION with conditional --declare guidance; with it they are
// INFO on the declaration, not on structural evidence.
//
// Expected: 0 violations, 0 cautions, 3 infos, 3 crossings.
`include "108_neg_lc_direct_capture.sv"
