; Positive periods of continuous MAIN, IO and USB. Exclude coincident IO and USB rises.
(set-logic QF_LRA)
(declare-const M Real)
(declare-const I Real)
(declare-const U Real)
(assert (and (< 0 M) (< 0 I) (< 0 U) (< M I) (<= (* 2 I) U) (<= U (* 3 I))))

; First MAIN rise after an IP request update. Two MAIN samples must fit
; strictly before the next possible request update.
(declare-const firstM Real)
(assert (and (< 0 firstM) (<= firstM M)))

; IO POR and USB POR each settle on their second raw rise. Allow four
; further IO rises for a clean fast rise. Allow three more branch rises
; to sample both enables twice and pass a rise through both latches.
(declare-const firstIO Real)
(declare-const firstUSB Real)
(assert (and (< 0 firstIO) (<= firstIO I) (< 0 firstUSB) (<= firstUSB U)))
(define-fun start () Real (ite (> (+ firstIO (* 5 I)) (+ firstUSB U))
                              (+ firstIO (* 5 I)) (+ firstUSB U)))

; At USB rise 15 (time zero), P and C are adjacent passed system rises.
(declare-const P Real)
(declare-const C Real)
(assert (and (< P 0) (< 0 C) (<= (* 2 I) (- C P)) (<= (- C P) (* 4 I))))
(check-sat)
(push)
(assert (>= (+ firstM M) (* 2 I)))
(check-sat)
(pop)
(push)
(assert (or (> (+ start (* 12 I)) (* 18 I)) (> (+ start (* 3 U)) (* 18 I))))
(check-sat)
(pop)
(push)
(assert (or (<= P (* (- 2) U)) (>= C (* 2 U))))
(check-sat)
(pop)

; The preceding query establishes this window. U14 is at -U and U16
; at +U. No IO rise coincides with a USB rise.
(assert (and (< (* (- 2) U) P) (< C (* 2 U))))
(push)
(assert (and (< P (- U)) (< C U)))
(check-sat)
(pop)
(push)
(assert (and (> P (- U)) (< C U)))
(check-sat)
(pop)
(push)
(assert (and (> P (- U)) (> C U)))
(check-sat)
(pop)
(push)
(assert (and (< P (- U)) (> C U)))
(check-sat)
(pop)
