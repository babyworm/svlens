"""Mixed input branches. Check the protected sibling as well as the suspect receiver."""
import unittest

from paired import PairedCDC


class Ports(PairedCDC):
    def scalar(self, name, fix, first="s", glitch=False):
        rows = self.run_case(name)
        self.sites(rows, "Port_unsync", ("V", "p", first))
        self.sites(rows, "Port_sync", ("I", "p", "x"))
        self.sites(rows, "Port_input", ("C", "p", first))
        shared = self.hit(rows, "Port_input", "C", "p", first)
        self.assertCountEqual(shared["path"], ["top." + first, "top.x"])
        if glitch:
            self.sites(rows, "Ac_cdc02", ("V", "p", first))
            hazard = self.hit(rows, "Ac_cdc02", "V", "p", first)
            self.assertCountEqual(hazard["path"], ["top.p", "top.en"])
        else:
            self.sites(rows, "Ac_cdc02")

        fixed = self.run_case(name, [fix])
        self.sites(fixed, "Port_unsync")
        self.sites(fixed, "Ac_cdc02")
        self.sites(fixed, "Port_input", ("I", "p", first))
        self.sites(fixed, "Port_sync", ("I", "p", "x"), ("I", "p", first))
        for branch in (first, "x"):
            self.assertEqual(self.hit(fixed, "Port_sync", "I", "p", branch)["sync_stages"], 2)

    def test_logic_alias(self):
        self.scalar("logic_alias", ("pad=p ^ en", "pad=p"), glitch=True)

        # The primary input in a two-port diagnostic follows declaration
        # order even when operand order or alphabetical order differs.
        for declaration, first in (("p,en", "p"), ("en,p", "en")):
            edits = [("p ^ en", "en ^ p")]
            if first != "p":
                edits.append(("cb,p,en", "cb," + declaration))
            alias = self.run_case("logic_alias", edits)
            self.sites(alias, "Ac_cdc02", ("V", first, "s"))
            self.assertCountEqual(self.hit(alias, "Ac_cdc02", "V", first, "s")["path"], ["top.p", "top.en"])

        rows = self.run_case("logic_alias")
        self.sites(rows, "Port_logic_chain", ("I", "p", "s"), ("I", "en", "s"))
        for source in ("p", "en"):
            chain = self.hit(rows, "Port_logic_chain", "I", source, "s")
            self.assertEqual(chain["path"], ["top.s", "top.r"])
            self.assertEqual(chain["sync_type"], "none")
            self.assertNotIn("sync_stages", chain)
        for edit in (("right=r", "right=s ^ r"), ("r<=s", "if(en) r<=s"), ("r<=s", "r<=~s"),
                     ("s<=pad", "if(p) s<=pad"), ("s<=pad", "s=pad"), ("pad=p ^ en", "pad=p ^ 1'b1"),
                     ("pad=p ^ en", "pad=p ^ r")):
            self.sites(self.run_case("logic_alias", [edit]), "Port_logic_chain")

    def test_conditional(self):
        self.scalar("conditional", ("if(en) s<=p", "s<=p"))

    def test_early_tap(self):
        self.scalar("early_tap", ("right=s ^ r", "right=r"))

    def test_leaf_tap(self):
        self.scalar("leaf_tap", ("q=early", "q=late"), first="u.early")

    def vector(self, name, bounds, second="b"):
        source = "p" + bounds
        # Even when both chains are complete, skew remains a separate review.
        copied = "right<=b;"
        changed = "right<=" + (second if second != "b" else "b ^ m") + ";"
        original = self.run_case(name)
        if second == "b":
            good, suspect = original, self.run_case(name, [(copied, changed)])
        else:
            good, suspect = self.run_case(name, [(changed, copied)]), original

        self.sites(good, "Bus_coherency")
        if second in ("b", "b ^ m"):
            self.sites(suspect, "Bus_coherency", ("C", source, "a"))
            bus = self.hit(suspect, "Bus_coherency", "C", source, "a")
            self.assertEqual((bus["dest_domain"], bus["relationship"]), ("ca", "port_boundary"))
        else:
            self.sites(suspect, "Bus_coherency")
        self.sites(good, "Port_unsync")
        self.sites(good, "Port_sync", ("I", source, "a"), ("I", source, "b"))
        self.sites(suspect, "Port_unsync", ("V", source, "b"))
        self.sites(suspect, "Port_sync", ("I", source, "a"))
        for rows in (good, suspect):
            self.sites(rows, "Port_input", ("C", source, "a"))
            shared = self.hit(rows, "Port_input", "C", source, "a")
            self.assertCountEqual(shared["path"], ["top.a", "top.b"])
            self.assertIn("Per-bit chains at top.a", shared["rationale"])
            self.assertEqual(self.hit(rows, "Port_sync", "I", source, "a")["sync_stages"], 2)

        # Only change the clock contract, keeping the two fanout paths intact.
        same = self.run_case(name, sgdc_edits=[("12 -domain DST -edge {0 6}", "8 -domain SRC -edge {0 4}")])
        self.sites(same, "Bus_coherency")
        self.sites(same, "Port_input")
        self.sites(same, "Port_unsync")
        branches = ("a", "b") if second == "b" else ("a",)
        self.sites(same, "Port_sync", *(("I", source, branch) for branch in branches))

    def test_bus4(self):
        self.vector("bus4", "[3:0]")
        for name, bounds, bit in (("bus4", "[3:0]", "1"), ("bus_asc", "[2:5]", "4")):
            def tapped(expr):
                return self.run_case(name, [("left,right", "left,right,output wire tap"),
                                            ("endmodule", "assign tap=" + expr + "; endmodule")])

            with self.subTest(name=name):
                source = "p" + bounds
                early = tapped("b[" + bit + "]")
                self.sites(early, "Port_sync", ("I", source, "a"))
                row = self.hit(early, "Port_unsync", "V", source, "b")
                self.assertEqual(row.get("lane_evidence"), [
                    dict(source_lo=0, dest_lo=0, width=1, kind="chain", witness="top.right"),
                    dict(source_lo=1, dest_lo=1, width=1, kind="unsafe", witness="top.tap"),
                    dict(source_lo=2, dest_lo=2, width=2, kind="chain", witness="top.right"),
                ])
                late = tapped("right[" + bit + "]")
                self.sites(late, "Port_unsync")
                self.sites(late, "Port_sync", ("I", source, "a"), ("I", source, "b"))
                uncertain = self.hit(tapped("^b"), "Port_unsync", "V", source, "b")
                self.assertNotIn("lane_evidence", uncertain)

        for change in (("right<=b;", "if(m[0]) right<=b;"), ("right<=b;", "right<=b ^ m;"),
                       ("logic [3:0] a,b;", "logic [3:0] a,b; logic listener; always_ff @(posedge cb) listener<=b[0];")):
            edits = [("left,right", "left,right,output wire tap"), change, ("endmodule", "assign tap=b[1]; endmodule")]
            unsafe = self.hit(self.run_case("bus4", edits), "Port_unsync", "V", "p[3:0]", "b")
            self.assertNotIn("lane_evidence", unsafe)

    def test_bus_asc(self):
        self.vector("bus_asc", "[2:5]")

    def test_bus_shift(self):
        rows = self.run_case("bus_shift")
        self.sites(rows, "Port_input", ("C", "p[4:1]", "a"))
        self.sites(rows, "Port_sync", ("I", "p[4:1]", "a"), ("I", "p[4:1]", "b"))
        self.assertEqual(self.hit(rows, "Port_sync", "I", "p[4:1]", "b")["sync_stages"], 2)
        self.sites(rows, "Port_unsync")
        self.sites(rows, "Bus_coherency")
        duplicate = self.run_case("bus_shift", [("{b[3:1],b[4]}", "{b[3:1],b[3]}")])
        self.sites(duplicate, "Port_unsync", ("V", "p[4:1]", "b"))
        self.sites(duplicate, "Port_sync", ("I", "p[4:1]", "a"))

    def test_bus_drop(self):
        self.vector("bus_drop", "[3:0]", "{b[3:2],b[1],b[1]}")
        rows = self.run_case("bus_drop")
        row = self.hit(rows, "Port_unsync", "V", "p[3:0]", "b")
        self.assertEqual(row["sync_type"], "none")
        self.assertEqual(row.get("lane_evidence"), [
            dict(source_lo=0, dest_lo=0, width=1, kind="unsafe", copies=0),
            dict(source_lo=1, dest_lo=1, width=1, kind="unsafe", copies=2),
            dict(source_lo=2, dest_lo=2, width=2, kind="chain", copies=1, witness="top.right"),
        ])
        self.assertEqual([r["dest"] for r in rows if "lane_evidence" in r], ["top.b"])

        # A scalar receiving FF can witness one fixed lane, including
        # when the source counts upward or starts at a nonzero index.
        for name, bounds, copy, select in (("bus_drop", "[3:0]", "{b[3:2],b[1],b[1]}", "b[2]"),
                                            ("bus_asc", "[2:5]", "b", "b[3]"),
                                            ("bus_shift", "[4:1]", "{b[3:1],b[4]}", "b[3]")):
            edits = [("left,right", "left,output logic right"), ("right<=" + copy, "right<=" + select)]
            with self.subTest(name=name):
                variant = self.run_case(name, edits)
                self.sites(variant, "Port_sync", ("I", "p" + bounds, "a"))
                bad = self.hit(variant, "Port_unsync", "V", "p" + bounds, "b")
                self.assertEqual(bad.get("lane_evidence"), [
                    dict(source_lo=0, dest_lo=0, width=2, kind="unsafe", copies=0),
                    dict(source_lo=2, dest_lo=2, width=1, kind="chain", copies=1, witness="top.right"),
                    dict(source_lo=3, dest_lo=3, width=1, kind="unsafe", copies=0),
                ])
        for rhs in ("b[m[2:1]]", "~b[2]", "b[2] ^ m[0]"):
            edited = [("left,right", "left,output logic right"), ("{b[3:2],b[1],b[1]}", rhs)]
            unsafe = self.hit(self.run_case("bus_drop", edited), "Port_unsync", "V", "p[3:0]", "b")
            self.assertNotIn("lane_evidence", unsafe)

    def test_bus_logic(self):
        self.vector("bus_logic", "[3:0]", "b ^ m")
        # A whole-bus operation can explain the rejected hop without
        # implying that every lane has a known value or is synchronized.
        for name, bounds, op in (("bus_logic", "[3:0]", "^"), ("bus_asc", "[2:5]", "|")):
            edits = [] if name == "bus_logic" else [("right<=b", "right<=b | m")]
            with self.subTest(name=name):
                rows = self.run_case(name, edits)
                branch = self.hit(rows, "Port_unsync", "V", "p" + bounds, "b")
                self.assertEqual(branch["path"], ["top.b", "top.right"])
                self.assertIn(op, branch["rationale"])
                self.assertEqual(branch["sync_type"], "none")
                self.assertNotIn("sync_stages", branch)
        for expr in ("{b[3:2],b[1:0] ^ m[1:0]}", "b + m"):
            rows = self.run_case("bus_logic", [("b ^ m", expr)])
            self.assertFalse(self.hit(rows, "Port_unsync", "V", "p[3:0]", "b")["path"])


if __name__ == "__main__":
    unittest.main()
