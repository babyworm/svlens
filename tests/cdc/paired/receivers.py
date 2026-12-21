"""Paired SGDC checks for nested receivers and a shared input."""
import unittest

from paired import PairedCDC


EAST = ("east.cell_a.early", "east.cell_a.level")
WEST = ("west.cell_a.early", "west.cell_a.level")
CA = "X -period 6 -edge {0 3}"
CB = "Y -period 10 -edge {0 5}"
CC = "Z -period 14 -edge {0 7}"


class Receivers(PairedCDC):
    def check_receivers(self, row, receivers, outputs):
        # A port alias names an existing receiver. It must not count as a new FF.
        pins = ["top." + pin for pin in receivers]
        self.assertCountEqual(row["path"][:len(pins)], pins)
        self.assertEqual(row["path"][len(pins):], ["top." + port for port in outputs])
        self.assertEqual(row.get("receiver_count"), len(pins) if outputs else None)

    def leaf_pair(self, name, other):
        rows = self.run_case(name)
        self.assertEqual(self.ports["top.far_o"].get("driver_aliases"),
                         ["top.east.cell_a.level", "top.east.out"])
        if other == WEST:
            self.assertEqual(self.ports["top.local_o"].get("driver_aliases"),
                             ["top.west.cell_a.level", "top.west.out"])
        else:
            self.assertNotIn("driver_aliases", self.ports["top.local_o"])
        # SpyGlass names far_o and (for the west relay) local_o. Each aliases
        # its instance's level FF. The local group representative is early.
        groups = (("ca", EAST), ("cb", ("captured",)), ("cc", other))
        self.sites(rows, "Reset_release", *(("V", "kill", pins[0]) for _, pins in groups))
        for clock, pins in groups:
            reset = self.hit(rows, "Reset_release", "V", "kill", pins[0])
            self.assertEqual(reset["dest_domain"], clock)
            outputs = {EAST: ["far_o"], WEST: ["local_o"]}.get(pins, [])
            self.check_receivers(reset, pins, outputs)
        self.sites(rows, "Port_input", ("C", "kill", "captured"))
        shared = self.hit(rows, "Port_input", "C", "kill", "captured")
        outputs = ["far_o", "local_o"] if other == WEST else ["far_o"]
        self.check_receivers(shared, [pin for _, pins in groups for pin in pins], outputs)

        # With one declared receiving domain, keep the reset inventory only.
        same = self.run_case(name, sgdc_edits=((CB, CA), (CC, CA)))
        self.sites(same, "Reset_release", *(("I", "kill", pins[0]) for _, pins in groups))
        self.sites(same, "Port_input")
        self.sites(same, "Ac_cdc01")

        # Keep the east crossing while removing the second independent branch.
        one = self.run_case(name, sgdc_edits=((CC, CB),))
        self.sites(one, "Ac_cdc01", ("I", "captured", EAST[0]))
        east = self.hit(one, "Ac_cdc01", "I", "captured", EAST[0])
        self.assertNotIn("Ac_cdc11", east["recommendation"])
        return rows

    def check_branch(self, rows, first, clock):
        # Ac_cdc11 is a recommendation on the existing synchronized path.
        branch = self.hit(rows, "Ac_cdc01", "C", "captured", first)
        self.assertEqual((branch["source_domain"], branch["dest_domain"]), ("cb", clock))
        self.assertEqual(branch["sync_stages"], 2)
        self.assertIn("[Ac_cdc11]", branch["recommendation"])

    def test_leaf_duet_control(self):
        name = "leaf_duet_control"
        rows = self.leaf_pair(name, WEST)
        self.sites(rows, "Ac_cdc01", ("C", "captured", EAST[0]), ("C", "captured", WEST[0]))
        self.check_branch(rows, EAST[0], "ca")
        self.check_branch(rows, WEST[0], "cc")
        west = self.run_case(name, sgdc_edits=((CA, CB),))
        self.sites(west, "Ac_cdc01", ("I", "captured", WEST[0]))
        self.assertNotIn("Ac_cdc11", self.hit(west, "Ac_cdc01", "I", "captured", WEST[0])["recommendation"])

        for rhs in ("~tap", "tap ^ mark", "mark ? tap : 1'b0"):
            with self.subTest(rhs=rhs):
                changed = self.run_case(name, [("relay east(ca,kill,captured,far_o);",
                                      f"wire tap; relay east(ca,kill,captured,tap); assign far_o={rhs};")])
                self.assertNotIn("driver_aliases", self.ports["top.far_o"])
                self.check_receivers(self.hit(changed, "Reset_release", "V", "kill", EAST[0]), EAST, [])
                self.assertEqual(self.ports["top.local_o"]["driver_aliases"][0], "top.west.cell_a.level")

        # A constant driver can overlap the selected lane without contributing
        # a second FF to the traversal. A writer on a disjoint bit is harmless.
        for extra in ("assign bundle = 2'b00;", "assign bundle[0] = mark;", "assign bundle[1] = mark;"):
            with self.subTest(extra=extra):
                rtl = ("wire tap; relay east(ca,kill,captured,tap); wire [1:0] bundle; "
                       "assign bundle = {mark,tap}; assign far_o = bundle[0]; " + extra)
                changed = self.run_case(name, [("relay east(ca,kill,captured,far_o);", rtl)])
                aliases = ["far_o"] if "bundle[1]" in extra else []
                self.assertEqual("driver_aliases" in self.ports["top.far_o"], bool(aliases))
                self.check_receivers(self.hit(changed, "Reset_release", "V", "kill", EAST[0]), EAST, aliases)
                self.check_receivers(self.hit(changed, "Port_input", "C", "kill", "captured"),
                                     ["captured", *EAST, *WEST], [*aliases, "local_o"])

        # Clock buffer recognition alone cannot prove the bit value at a data port.
        for body in ("clk_i", "~clk_i", "1'b1 ? ~clk_i : 1'b0", "en ? clk_i : 1'b0"):
            with self.subTest(body=body):
                cell = ("module prim_clock_buf(input wire clk_i, en, output wire clk_o); "
                        f"assign clk_o={body}; endmodule\n")
                rtl = "wire tap; relay east(ca,kill,captured,tap); prim_clock_buf b(tap,mark,far_o);"
                changed = self.run_case(name, [("module top(", cell + "module top("),
                                               ("relay east(ca,kill,captured,far_o);", rtl)])
                outputs = ["far_o"] if body == "clk_i" else []
                self.assertEqual("driver_aliases" in self.ports["top.far_o"], bool(outputs))
                self.check_receivers(self.hit(changed, "Reset_release", "V", "kill", EAST[0]), EAST, outputs)
                self.check_receivers(self.hit(changed, "Port_input", "C", "kill", "captured"),
                                     ["captured", *EAST, *WEST], [*outputs, "local_o"])

        # An inout on an entire bus can drive the selected bit from a child.
        for decl, actual, outputs in (("[1:0]", "bus", []), ("", "bus[0]", []), ("", "bus[1]", ["far_o"])):
            with self.subTest(actual=actual):
                cell = f"module drive(inout wire {decl} pins); assign pins='0; endmodule\n"
                rtl = ("wire tap; relay east(ca,kill,captured,tap); wire [1:0] bus={mark,tap}; "
                       f"drive driver({actual}); assign far_o=bus[0];")
                changed = self.run_case(name, [("module top(", cell + "module top("),
                                               ("relay east(ca,kill,captured,far_o);", rtl)])
                self.assertEqual("driver_aliases" in self.ports["top.far_o"], bool(outputs))
                self.check_receivers(self.hit(changed, "Reset_release", "V", "kill", EAST[0]), EAST, outputs)

        # A second procedural writer can have the same FF path as the first.
        self.run_case(name, [("logic early;", "logic early; always @(posedge ck) level <= src;"),
                             ("always_ff @(posedge ck", "always @(posedge ck")])
        for output in ("top.far_o", "top.local_o"):
            self.assertNotIn("driver_aliases", self.ports[output])
        self.run_case(name, [("output logic far_o", "output wire far_o"),
                             ("relay east(ca,kill,captured,far_o);",
                              "relay east(ca,kill,captured,far_o); relay other(cc,kill,mark,far_o);")])
        self.assertNotIn("driver_aliases", self.ports["top.far_o"])
        self.assertIn("driver_aliases", self.ports["top.local_o"])

        # Both relay instances still have local pins called kill.
        split = self.run_case(name, edits=(("input logic mark,", "input logic mark, east_stop,"),
                                           ("relay east(ca,kill,", "relay east(ca,east_stop,")),
                              sgdc_edits=(("reset -name top.kill -value 1",
                                           "reset -name top.kill -value 1\nreset -name top.east_stop -value 1"),))
        self.sites(split, "Reset_release", ("I", "east_stop", EAST[0]),
                   ("V", "kill", "captured"), ("V", "kill", WEST[0]))
        self.sites(split, "Port_input", ("C", "kill", "captured"))
        shared = self.hit(split, "Port_input", "C", "kill", "captured")
        self.check_receivers(shared, ["captured", *WEST], ["local_o"])

    def test_leaf_duet_probe(self):
        rows = self.leaf_pair("leaf_duet_probe", ("local_o",))
        self.sites(rows, "Ac_cdc01", ("C", "captured", EAST[0]), ("V", "captured", "local_o"))
        self.check_branch(rows, EAST[0], "ca")
        # A bidirectional alias inside a child can connect an additional
        # driver without adding an assignment to the selected bit.
        for alias, owners in (("alias tie = lanes[2];", []), ("alias tie = lanes[3];", ["far_o"]),
                              ("alias tie = o;", []), ("wire [1:0] z = '0; alias z = lanes;", [])):
            with self.subTest(alias=alias):
                cell = ("module branch(input wire i, output wire o); wire [3:2] lanes={1'b1,i}; "
                        f"wire tie=1'b0; {alias} assign o=lanes[2]; endmodule\n")
                rtl = "wire tap; relay east(ca,kill,captured,tap); branch b(tap,far_o);"
                changed = self.run_case("leaf_duet_probe", [("module top(", cell + "module top("),
                                                             ("relay east(ca,kill,captured,far_o);", rtl)])
                self.assertEqual("driver_aliases" in self.ports["top.far_o"], bool(owners))
                self.check_receivers(self.hit(changed, "Reset_release", "V", "kill", EAST[0]), EAST, owners)
                self.check_receivers(self.hit(changed, "Port_input", "C", "kill", "captured"),
                                     ["captured", *EAST, "local_o"], owners)

        # The selected bit crosses both output and input port bindings.
        cell = "module link(input wire i, output wire o); assign o=i; endmodule\n"
        for target, source, expected in (("5", "5", True), ("5:5", "5 -: 1", True),
                                         ("5 +: 1", "5:5", True), ("5", "4", False),
                                         ("5", "mark + 4", False)):
            with self.subTest(target=target, source=source):
                rtl = (f"wire [4:5] lanes; relay east(ca,kill,captured,lanes[{target}]); "
                       f"assign lanes[4]=mark; link b(lanes[{source}],far_o);")
                changed = self.run_case("leaf_duet_probe", [("module top(", cell + "module top("),
                                                             ("relay east(ca,kill,captured,far_o);", rtl)])
                names = ["top.east.cell_a.level", "top.east.out", "top.lanes[5]", "top.b.i", "top.b.o"]
                self.assertEqual(self.ports["top.far_o"].get("driver_aliases"), names if expected else None)
                self.check_receivers(self.hit(changed, "Reset_release", "V", "kill", EAST[0]), EAST,
                                     ["far_o"] if expected else [])

        # In an ascending declaration the rightmost lane is the low bit.
        # All fixed one-bit selects must identify the same receiver.
        for select in ("5", "5:5", "5 +: 1", "5 -: 1", "4:4", "mark + 4 +: 1"):
            with self.subTest(select=select):
                rtl = ("wire tap; relay east(ca,kill,captured,tap); wire [4:5] lanes = {captured,tap}; "
                       f"assign far_o = lanes[{select}];")
                changed = self.run_case("leaf_duet_probe", [("relay east(ca,kill,captured,far_o);", rtl)])
                east = select.startswith("5")
                self.check_receivers(self.hit(changed, "Reset_release", "V", "kill", EAST[0]),
                                     EAST, ["far_o"] if east else [])
                if east:
                    self.assertEqual(self.ports["top.far_o"].get("driver_aliases"),
                                     ["top.east.cell_a.level", "top.east.out", "top.tap", "top.lanes[5]"])
                elif select == "4:4":
                    self.assertEqual(self.ports["top.far_o"].get("driver_aliases"),
                                     ["top.captured", "top.lanes[4]"])
                else:
                    self.assertNotIn("driver_aliases", self.ports["top.far_o"])
        direct = self.hit(rows, "Ac_cdc01", "V", "captured", "local_o")
        self.assertEqual((direct["dest_domain"], direct["sync_type"]), ("cc", "none"))

    def test_shared_pad_probe(self):
        name = "shared_pad_probe"
        rows = self.run_case(name)
        self.sites(rows, "Port_input", ("C", "flush", "a0"), ("C", "pad", "a0"))
        shared = self.hit(rows, "Port_input", "C", "pad", "a0")
        self.assertCountEqual(shared["path"], ["top.a0", "top.ready_b"])
        self.sites(rows, "Port_unsync", ("V", "pad", "ready_b"))
        self.sites(rows, "Port_sync", ("I", "pad", "a0"))
        self.assertEqual(self.hit(rows, "Port_unsync", "V", "pad", "ready_b")["dest_domain"], "cb")

        fixed = self.run_case(name, edits=(("ready_b <= '0;", "b0 <= '0; ready_b <= '0;"),
                                          ("ready_b <= pad;", "b0 <= pad; ready_b <= b0;")))
        self.sites(fixed, "Port_unsync")
        self.sites(fixed, "Port_input", ("C", "flush", "a0"), ("I", "pad", "a0"))
        self.sites(fixed, "Port_sync", ("I", "pad", "a0"), ("I", "pad", "b0"))
        for first, depth in (("a0", 3), ("b0", 2)):
            self.assertEqual(self.hit(fixed, "Port_sync", "I", "pad", first)["sync_stages"], depth)

        same = self.run_case(name, sgdc_edits=((CB, CA),))
        self.sites(same, "Port_unsync")
        self.sites(same, "Port_input")


if __name__ == "__main__":
    unittest.main()
