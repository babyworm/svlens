"""Detection and false-positive controls for crossing and reset differences."""
import unittest

from paired import PairedCDC


class Crossings(PairedCDC):
    def test_two_ff__async_reset_from_src(self):
        name = "two_ff__async_reset_from_src"
        rows = self.run_case(name)
        self.sites(rows, "Reset_data", ("C", "qa", "s1"))
        self.sites(rows, "Ac_cdc06", ("V", "qa", "cons_b"))
        control = self.run_case(name, [("negedge qa) if(!qa)", "negedge rst_n) if(!rst_n)")])
        self.sites(control, "Reset_data")
        self.sites(control, "Ac_cdc06")
        self.sites(control, "Ac_cdc01", ("I", "qa", "s1"))

    def test_handshake__ack_clock_swap(self):
        name = "handshake__ack_clock_swap"
        rows = self.run_case(name)
        self.hit(rows, "Ac_cdc01", "V", "a1", "a2")
        self.hit(rows, "Ac_cdc01", "I", "req_a", "r1")
        original = self.hit(rows, "Reset_release", "V", "rst_n", "r1")
        self.assertEqual(original["dest_domain"], "clk_b")
        self.assertCountEqual(original["path"], ["top.r1", "top.r2", "top.ack_b", "top.data_b", "top.a1"])
        self.sites(rows, "Port_logic_chain", ("I", "ack_in", "ack_b"))
        chain = self.hit(rows, "Port_logic_chain", "I", "ack_in", "ack_b")
        self.assertEqual(chain["path"], ["top.ack_b", "top.a1"])
        self.assertEqual(chain["sync_type"], "none")
        self.assertNotIn("sync_stages", chain)
        for edit in (("ack_b<=ack_in", "if(r2) ack_b<=ack_in"), ("q=a2", "q=a2 ^ ack_b"),
                     ("ack_in ^ r2", "1'b1 ^ r2"), ("ack_in ^ r2", "r1 ^ r2")):
            self.sites(self.run_case(name, [edit]), "Port_logic_chain")
        # Independent first stages share reset even when one samples a primary
        # input through logic. Only an unconditional second copy counts.
        for source in ("ack_in ^ r2", "ack_in", "req_a"):
            with self.subTest(source=source):
                parallel = rows if source == "ack_in ^ r2" else self.run_case(name, [("ack_in ^ r2", source)])
                self.sites(parallel, "Reset_duplicate", ("C", "rst_n", "r1"))
                join = self.hit(parallel, "Reset_duplicate", "C", "rst_n", "r1")
                self.assertEqual(join["dest_domain"], "clk_b")
                self.assertCountEqual(join["path"], ["top.r1", "top.ack_b"])
        for edit in (("ack_in ^ r2", "r2"), ("a1<=ack_b", "a1<=ack_b ^ r2"),
                     ("a1<=ack_b", "if(r2) a1<=ack_b")):
            with self.subTest(edit=edit):
                local = self.run_case(name, [edit])
                self.sites(local, "Reset_duplicate")
                self.sites(local, "Port_logic_chain")
                self.hit(local, "Ac_cdc01", "I", "req_a", "r1")

        # A direct output tap or a second listener on ack_b breaks its
        # isolation. The same loads on the second stage are allowed.
        for tap in ("ack_b", "a1"):
            for load in (f"assign q=a2 ^ {tap}",
                         f"logic side; always_ff @(posedge clk_b) side<={tap}; assign q=a2 ^ side"):
                with self.subTest(tap=tap, load=load):
                    changed = self.run_case(name, [("assign q=a2", load)])
                    self.hit(changed, "Ac_cdc01", "V", "a1", "a2")
                    self.hit(changed, "Reset_release", "V", "rst_n", "r1")
                    if tap == "ack_b":
                        self.sites(changed, "Reset_duplicate")
                        self.sites(changed, "Port_logic_chain")
                    else:
                        self.sites(changed, "Reset_duplicate", ("C", "rst_n", "r1"))
                        self.sites(changed, "Port_logic_chain", ("I", "ack_in", "ack_b"))

    def test_gray_fifo__gray_clock_swap(self):
        name = "gray_fifo__gray_clock_swap"
        rows = self.run_case(name)
        original = self.hit(rows, "Reset_release", "V", "rst_n", "wbin")
        self.assertEqual(original["dest_domain"], "wr_clk")
        self.assertCountEqual(original["path"], ["top.wbin", "top.wgray", "top.ws1", "top.rs1", "top.rs2"])
        join = self.hit(rows, "Reset_duplicate", "C", "rst_n", "rs1")
        self.assertEqual(join["dest_domain"], "wr_clk")
        self.assertEqual(join["path"], ["top.rs1"])
        # A full local copy before the unsafe crossing also exposes parallel
        # reset pins. Keep the separate incoming bus and the unsafe path visible.
        for sample in (rows, self.run_case(name, [("wgray<=wgray_n", "wgray<=wbin")])):
            self.sites(sample, "Reset_duplicate", ("C", "rst_n", "rs1"), ("C", "rst_n", "wgray"))
            join = self.hit(sample, "Reset_duplicate", "C", "rst_n", "wgray")
            self.assertEqual((join["dest_domain"], join["path"]), ("wr_clk", ["top.wgray"]))
            self.hit(sample, "Ac_cdc01", "V", "ws1", "ws2")
        # XOR with a known mask preserves independent lanes, including
        # inverted ones. This is reset evidence only.
        for mask in ("0001", "0011", "0111", "1111", "0101"):
            with self.subTest(mask=mask):
                masked = self.run_case(name, [("ws1<=wgray", f"ws1<=wgray ^ 4'b{mask}")])
                self.sites(masked, "Reset_duplicate", ("C", "rst_n", "rs1"), ("C", "rst_n", "wgray"))
                self.hit(masked, "Ac_cdc01", "V", "ws1", "ws2")
        for value in ("wgray ^ wbin", "wgray ^ 4'b00x1", "wgray + 4'b0001", "wgray & 4'b0001"):
            with self.subTest(value=value):
                masked = self.run_case(name, [("ws1<=wgray", "ws1<=" + value)])
                self.sites(masked, "Reset_duplicate", ("C", "rst_n", "rs1"))
        incoming = self.run_case(name, [("wgray<=wgray_n", "wgray<=rbin")])
        self.sites(incoming, "Reset_duplicate", ("C", "rst_n", "wgray"), ("C", "rst_n", "rs1"))
        for first in ("wgray", "rs1"):
            row = self.hit(incoming, "Reset_duplicate", "C", "rst_n", first)
            self.assertEqual((row["dest_domain"], row["path"]), ("wr_clk", ["top." + first]))
        self.hit(incoming, "Ac_cdc01", "V", "ws1", "ws2")
        no_copy = [("ws1<=wgray", "ws1<=wbin")]
        self.sites(self.run_case(name, no_copy), "Reset_duplicate", ("C", "rst_n", "rs1"))
        local = [("rs1<=rgray", "rs1<=wbin"), ("rs2<=rs1", "rs2<=wbin")]
        self.sites(self.run_case(name, local), "Reset_duplicate", ("C", "rst_n", "wgray"))
        self.sites(self.run_case(name, local + no_copy), "Reset_duplicate")
        moved = self.run_case(name, local + [("wgray<=wgray_n", "wgray<=rgray")])
        self.sites(moved, "Reset_duplicate", ("C", "rst_n", "wgray"))
        join = self.hit(moved, "Reset_duplicate", "C", "rst_n", "wgray")
        self.assertEqual((join["dest_domain"], join["path"]), ("wr_clk", ["top.wgray"]))
        self.hit(moved, "Ac_cdc01", "I", "rgray", "wgray")

    def test_handshake__req_comb_before(self):
        # Bit zero also feeds the request. A bus-wide pass would hide that dependency.
        name = "handshake__req_comb_before"
        rows = self.run_case(name)
        self.sites(rows, "Ac_cdc02", ("V", "req_a", "r1"), ("V", "data_a", "r1"))
        payload = self.hit(rows, "Ac_cdc01", "V", "data_a", "data_b")
        self.assertEqual(payload["sync_type"], "none")
        self.assertEqual(payload.get("lane_evidence"), [
            dict(source_lo=0, dest_lo=0, width=1, kind="unsafe"),
            dict(source_lo=1, dest_lo=1, width=7, kind="enable", witness="top.r2"),
        ])
        self.assertEqual([r["dest"] for r in rows if "lane_evidence" in r], ["top.data_b"])
        self.hit(rows, "Ac_cdc01", "I", "ack_b", "a1")
        # The request alone does not hold the payload. The source has to wait for the answer.
        direct = [("r1<=gw", "r1<=req_a")]
        held = direct + [("logic req_a, ack_b;", "logic req_a, ack_b, a1, a2;"), ("r1,r2,a1,a2,gw", "r1,r2,gw"),
                         ("ack_in ^ r2", "r2"),
                         ("req_a<=req_in;data_a<=data_in;",
                          "if(a2) req_a<=0; else if(req_in && !req_a) begin req_a<=1;data_a<=data_in;end ")]
        for edits, rule, grade, status in ((direct, "Ac_cdc15", "C", "violated"), (held, "Ac_cdc01", "I", "proven")):
            with self.subTest(status=status):
                rows = self.run_case(name, edits)
                self.sites(rows, "Ac_cdc02")
                self.assertFalse(any("lane_evidence" in r for r in rows))
                payload = self.hit(rows, rule, grade, "data_a", "data_b")
                self.assertEqual((payload["sync_type"], payload["hold_check"]["status"]), ("mux_sync", status))
                self.hit(rows, "Ac_cdc01", "I", "ack_b", "a1")

    def test_multiple_enable_dependencies(self):
        name = "handshake__req_comb_before"
        for qualifier, unsafe in (("data_a[6]", {6}), ("data_a[4] & data_a[1]", {1, 4}),
                                  ("(|data_a[3:2])", {2, 3})):
            with self.subTest(qualifier=qualifier):
                rows = self.run_case(name, [("data_a[0]", qualifier)])
                row = self.hit(rows, "Ac_cdc01", "V", "data_a", "data_b")
                self.assertEqual(row["sync_type"], "none")
                actual = []
                for lane in row.get("lane_evidence", []):
                    self.assertEqual(lane["source_lo"], len(actual))
                    self.assertEqual(lane["dest_lo"], len(actual))
                    if lane["kind"] == "enable":
                        self.assertEqual(lane["witness"], "top.r2")
                    actual.extend([lane["kind"]] * lane["width"])
                self.assertEqual(actual, ["unsafe" if i in unsafe else "enable" for i in range(8)])
        for qualifier in ("data_a[data_in[2:0]]", "(|data_a)"):
            rows = self.run_case(name, [("data_a[0]", qualifier)])
            row = self.hit(rows, "Ac_cdc01", "V", "data_a", "data_b")
            self.assertNotIn("lane_evidence", row)

    def test_gray_fifo__gray_one_ff(self):
        name = "gray_fifo__gray_one_ff"
        rows = self.run_case(name)
        row = self.hit(rows, "Ac_cdc01", "V", "wgray", "ws1")
        self.assertEqual(row["sync_type"], "none")
        self.assertEqual(row.get("lane_evidence"), [
            dict(source_lo=0, dest_lo=0, width=1, kind="unsafe"),
            dict(source_lo=1, dest_lo=1, width=3, kind="chain", witness="top.ws2"),
        ])
        self.assertEqual([r["dest"] for r in rows if "lane_evidence" in r], ["top.ws1"])
        copied = self.run_case(name, [("ws1 ^ {3'b0,rd_en}", "ws1")])
        self.assertEqual(self.hit(copied, "Ac_cdc01", "I", "wgray", "ws1")["sync_stages"], 2)
        self.assertFalse(any("lane_evidence" in r for r in copied))
        for sample in (rows, copied):
            self.hit(sample, "Ac_cdc01", "I", "rgray", "rs1")
            self.sites(sample, "Bus_coherency", ("C", "wgray", "ws1"), ("C", "rgray", "rs1"))

    def test_partition_masked_second_stage(self):
        name = "gray_fifo__gray_one_ff"
        for expr, unsafe in (("ws1 ^ {2'b0,rd_en,1'b0}", 1), ("ws1 | {rd_en,3'b0}", 3),
                             ("{ws1[3:2],ws1[1] ^ rd_en,ws1[0]}", 1),
                             ("{ws1[3],rd_en & ws1[2],ws1[1:0]}", 2),
                             ("{1'b1,rd_en,2'b11} & ws1", 2)):
            with self.subTest(expr=expr):
                rows = self.run_case(name, [("ws1 ^ {3'b0,rd_en}", expr)])
                row = self.hit(rows, "Ac_cdc01", "V", "wgray", "ws1")
                self.assertEqual(row["sync_type"], "none")
                expected = []
                for lo, hi in ((0, unsafe), (unsafe, unsafe + 1), (unsafe + 1, 4)):
                    if lo == hi:
                        continue
                    lane = dict(source_lo=lo, dest_lo=lo, width=hi-lo, kind="unsafe")
                    if lo != unsafe:
                        lane.update(kind="chain", witness="top.ws2")
                    expected.append(lane)
                self.assertEqual(row.get("lane_evidence"), expected)
        for expr in ("ws1 ^ {2'bx,rd_en,1'bx}", "ws1 & {3'b000,rd_en}", "ws1 ^ {4{rd_en}}",
                     "{ws1[3:2],ws1[2] ^ rd_en,ws1[0]}", "{ws1[3:2],rd_en,ws1[0]}",
                     "{ws1[3:2],ws1[1] | ws1[2],ws1[0]}"):
            rows = self.run_case(name, [("ws1 ^ {3'b0,rd_en}", expr)])
            candidates = [r for r in rows if r["source"] == "top.wgray" and r["category"] == "VIOLATION"]
            self.assertEqual(len(candidates), 1, expr)
            self.assertNotIn("lane_evidence", candidates[0])

    def test_scattered_second_stage_logic(self):
        name = "gray_fifo__gray_one_ff"
        for expr, touched in (("ws1 ^ {rd_en,1'b0,rd_en,1'b0}", {1, 3}),
                              ("ws1 | {rd_en,2'b00,rd_en}", {0, 3}),
                              ("ws1 & {1'b1,rd_en,1'b1,rd_en}", {0, 2}),
                              ("{ws1[3] ^ rd_en,ws1[2],ws1[1] ^ rd_en,ws1[0]}", {1, 3})):
            with self.subTest(expr=expr):
                rows = self.run_case(name, [("ws1 ^ {3'b0,rd_en}", expr)])
                row = self.hit(rows, "Ac_cdc01", "V", "wgray", "ws1")
                bus, = [r for r in rows if r["rule"] == "Bus_coherency" and r["dest"] == "top.ws1"]
                for lane in row["lane_evidence"]:
                    lo = lane["dest_lo"]
                    interval = f"[{lo + lane['width'] - 1}:{lo}]"
                    self.assertEqual(interval in bus["rationale"], lane["kind"] == "chain")
                offsets = []
                for lane in row.get("lane_evidence", []):
                    self.assertEqual(lane["dest_lo"], len(offsets))
                    self.assertEqual(lane["source_lo"], len(offsets))
                    offsets.extend([lane["kind"]] * lane["width"])
                self.assertEqual(offsets, ["unsafe" if bit in touched else "chain" for bit in range(4)])

    def test_pulse__no_toggle(self):
        name = "pulse__no_toggle"
        rows = self.run_case(name)
        self.sites(rows, "Ac_cdc14", ("C", "p_a", "s1"))
        toggle = self.run_case(name, [("s1<=p_a", "s1<=tog_a")])
        self.sites(toggle, "Ac_cdc14")
        self.sites(toggle, "Ac_cdc01", ("I", "tog_a", "s1"))

    def test_reset_sync__one_ff_async_reset(self):
        name = "reset_sync__one_ff_async_reset"
        rows = self.run_case(name)
        self.hit(rows, "Ac_cdc01", "V", "rst_gen_a", "s1")
        self.hit(rows, "Reset_release", "C", "s1", "cons_b")
        synced = self.run_case(name, [
            ("logic s1,cons_b;", "logic s1,last,cons_b;"),
            ("if(!por_n) s1<=0; else s1<=rst_gen_a;",
             "if(!por_n) begin s1<=0;last<=0;end else begin s1<=1'b1;last<=s1;end"),
            ("negedge s1) if(!s1)", "negedge last) if(!last)"),
        ])
        self.sites(synced, "Reset_release", ("I", "por_n", "rst_gen_a"), ("I", "last", "cons_b"))
        self.assertEqual(self.hit(synced, "Reset_release", "I", "last", "cons_b")["sync_stages"], 2)

    def test_reset_sync__fanout_direct_async(self):
        name = "reset_sync__fanout_direct_async"
        rows = self.run_case(name)
        self.sites(rows, "Reset_data", ("C", "rst_gen_a", "s1"))
        self.sites(rows, "Ac_cdc06", ("V", "rst_gen_a", "cons2_b"))
        control = self.run_case(name, [("negedge rst_gen_a) if(!rst_gen_a)", "negedge por_n) if(!por_n)")])
        self.sites(control, "Reset_data")
        self.sites(control, "Ac_cdc06")
        self.sites(control, "Ac_cdc01", ("I", "rst_gen_a", "s1"))

    def check_fanout(self, rows, control, source, chain, direct):
        # Ac_cdc11 is an annotation on the particular branches of Ac_cdc01.
        marked = [r for r in rows if "[Ac_cdc11]" in r["recommendation"]]
        self.sites(marked, "Ac_cdc01", ("C", source, chain), ("V", source, direct))
        for sample, grade in ((rows, "C"), (control, "I")):
            self.assertEqual(self.hit(sample, "Ac_cdc01", grade, source, chain)["sync_stages"], 2)
        self.assertFalse(any("[Ac_cdc11]" in r["recommendation"] for r in control))

    def test_hier_chain__skip_domain_b(self):
        name = "hier_chain__skip_domain_b"
        rows = self.run_case(name)
        control = self.run_case(name, [("qa ^ synced_b", "synced_b")])
        self.check_fanout(rows, control, "qa", "u_ab.s1", "q")
        for sample in (rows, control):
            self.hit(sample, "Ac_cdc01", "V", "u_ab.s2", "q")

    def test_hier_chain__wrong_clock_submodule(self):
        name = "hier_chain__wrong_clock_submodule"
        rows = self.run_case(name)
        control = self.run_case(name, [("cons_b<=synced_b", "cons_b<=qa")])
        self.check_fanout(rows, control, "u_ab.s2", "u_bc.s1", "cons_b")
        self.hit(control, "Ac_cdc01", "V", "qa", "cons_b")

    def test_parallel(self):
        rows = self.run_case("parallel")
        self.sites(rows, "Ac_cdc04", ("C", "tx", "rx"))
        self.sites(rows, "Ac_cdc03", ("C", "rx", "q"))
        scalar = self.run_case("parallel", [("logic [1:0] tx,rx,n;", "logic tx,rx,n;"),
                                            ("tx <= {e,d}", "tx <= d")])
        self.sites(scalar, "Ac_cdc04")
        self.sites(scalar, "Ac_cdc03")
        self.sites(scalar, "Bus_coherency")
        self.sites(scalar, "Ac_cdc01", ("I", "tx", "rx"))

    def test_release(self):
        rows = self.run_case("release")
        self.sites(rows, "Port_input", ("C", "clear_n", "first"))
        port = self.hit(rows, "Port_input", "C", "clear_n", "first")
        self.assertCountEqual(port["path"], ["top.first", "top.last", "top.tx"])
        split = self.run_case("release", [
            ("posedge ca or negedge clear_n) if (!clear_n)", "posedge ca or negedge aux_n) if (!aux_n)"),
        ])
        self.sites(split, "Port_input")
        for sample in (rows, split):
            release = self.hit(sample, "Reset_release", "I", "last", "rx")
            self.assertEqual(release["sync_stages"], 2)


if __name__ == "__main__":
    unittest.main()
