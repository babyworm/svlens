// Declared pair for 111_neg_otp_hwcfg_direct_capture: the same design, with the designer's
// quasi-static declaration in 122_declared_otp_hwcfg_quasi_static.yaml passed via --declare (see the
// .flags sidecar). Without the declaration every crossing stays
// VIOLATION with conditional --declare guidance; with it they are
// INFO on the declaration, not on structural evidence.
//
// Expected: 0 violations, 0 cautions, 4 infos, 4 crossings.
`include "111_neg_otp_hwcfg_direct_capture.sv"
