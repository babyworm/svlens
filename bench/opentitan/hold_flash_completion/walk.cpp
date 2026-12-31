// Drive the extracted D pins over a complete transaction. The arithmetic proof
// and its latency bound are absent from this simulation.
#include "cut.cc"
#include <cstdint>
#include <fstream>
#include <stdexcept>

enum Order { Before, After, Together };
enum Mode { Normal, DelayIO, EarlyError, LastError, Stall, ExtraRead, NoRequest, ShortRequest };

static std::ofstream walks("walk.csv"), events("events.csv");

static void run(const char* profile, Order order, unsigned phase, Mode mode = Normal) {
    cxxrtl_design::p_cut m;
    auto read = [](const auto& port) { return port.template get<unsigned>(); };
    auto drive = [](auto& port, unsigned v) { port.template set<unsigned>(v); };
    constexpr unsigned Off = 5, On = 10;
    drive(m.p_s, 0);
    drive(m.p_t, 0);
    drive(m.p_idx, 0);
    drive(m.p_page, 0);
    drive(m.p_word, 0);
    drive(m.p_beat, 0);
    drive(m.p_good, On);
    drive(m.p_ack, Off);
    drive(m.p_one, Off);
    drive(m.p_two, Off);
    m.p_expected.set<std::uint64_t>(0);
    m.p_dc = {};

    unsigned entry = 0, elapsed = 0, finish = 0, pauses = 0;
    unsigned pages = 0, words = 0, entries = 0, samples = 0, rises = 0;
    unsigned rise_at = 0, first_at = 0, second_at = 0, pending = 0, late = 0, changed = 0;
    bool dirty = false, wrapped = false;

    for (unsigned tick = 1; tick <= 1000000; ++tick) {
        auto s = read(m.p_s), t = read(m.p_t);
        bool beat = read(m.p_beat);
        if (s == 6 && !entry)
            entry = tick;
        if (entry)
            ++elapsed;

        // These are local status inputs, independent of lifecycle and array timing.
        bool pause = mode == Stall && t == 2 && pauses < 37;
        bool extra = mode == ExtraRead && t == 6 && beat && !wrapped;
        bool last = read(m.p_idx) == 2 && read(m.p_page) == 255 && read(m.p_word) == 510;
        bool done = (t == 2 || t == 5 || (t == 6 && beat)) && !pause && !extra;
        pauses += pause;
        wrapped |= extra;
        pages += t == 2 && done;
        words += t == 6 && done;
        drive(m.p_init, tick >= 3);
        drive(m.p_ready__a, s == 1);
        drive(m.p_ready__b, s == 2);
        drive(m.p_provision, 0);
        drive(m.p_cnt, 0);
        drive(m.p_req, s >= 4 && mode != NoRequest && (mode != ShortRequest || s == 4) ? On : Off);
        drive(m.p_reseeded, s == 5);
        drive(m.p_done, done);
        drive(m.p_err, mode == EarlyError && t == 2 && pages == 1);
        drive(m.p_wready, 1);
        drive(m.p_rvalid, t == 6);
        drive(m.p_observed, mode == LastError && t == 6 && last && beat);

        // The same four-MAIN interval is sampled before, after, or at the MAIN edge.
        bool io = (tick + 1) % 4 == phase && (mode != DelayIO || rises);
        auto advance = [&](bool tx, bool rx) {
            m.step();
            unsigned a = read(m.p_ack), b = read(m.p_one), c = read(m.p_two);
            if (read(m.p_one__d) != a || read(m.p_two__d) != b || read(m.p_copies) != 17 * c)
                throw std::runtime_error("ACK copy mismatch");
            bool fired = tx && a != read(m.p_ack__d);
            bool seen = rx && samples;
            bool moved = seen && a != b;
            bool overlap = seen && (dirty || fired);
            if (fired || overlap || (rx && (a != b || b != c)) ||
                (tx && (read(m.p_wipe__done) || read(m.p_err__set)))) {
                events << profile << ',' << elapsed << ',' << tx << ',' << rx << ',' << read(m.p_req) << ','
                       << read(m.p_s) << ',' << read(m.p_t) << ',' << read(m.p_idx) << ',' << read(m.p_err__set) << ','
                       << a << ',' << b << ',' << c << ',' << fired << ',' << dirty << ',' << overlap << ',' << moved
                       << '\n';
            }
            if (tx) {
                if (fired) {
                    if (a != Off || read(m.p_ack__d) != On || rises)
                        throw std::runtime_error("Unexpected ACK transition");
                    ++rises;
                    rise_at = elapsed;
                }
                entries += read(m.p_wipe__done);
                m.p_s = m.p_s__d;
                m.p_t = m.p_t__d;
                m.p_idx = m.p_idx__d;
                m.p_page = m.p_page__d;
                m.p_word = m.p_word__d;
                m.p_beat = m.p_beat__d;
                m.p_good = m.p_good__d;
                m.p_ack = m.p_ack__d;
            }
            if (rx) {
                ++samples;
                if (a != b)
                    first_at = elapsed;
                if (b != c)
                    second_at = elapsed;
                m.p_one = m.p_one__d;
                m.p_two = m.p_two__d;
            }
            pending += rx && dirty;
            late += overlap;
            changed += moved;
            dirty = (!rx && dirty) || fired;
        };
        if (io && order == Before)
            advance(false, true);
        advance(true, io && order == Together);
        if (io && order == After)
            advance(false, true);

        if (!finish && (rises || read(m.p_s) == 8))
            finish = tick;
        if ((mode == NoRequest && tick == 40) || (finish && tick == finish + 12)) {
            walks << profile << ',' << rise_at << ',' << first_at << ',' << second_at << ',' << pending << ',' << late
                  << ',' << changed << ',' << read(m.p_s) << ',' << entry << ',' << pages << ',' << words << ','
                  << entries << ',' << samples << ',' << rises << ',' << read(m.p_ack) << ',' << read(m.p_one) << ','
                  << read(m.p_two) << '\n';
            return;
        }
    }
    throw std::runtime_error("Flash control run timed out");
}

int main() {
    walks << "profile,ack_edge,ff1_edge,ff2_edge,pending_capture,late,changed,final_state,"
             "entry_tick,pages,words,entries,io_edges,rises,ack,ff1,ff2\n";
    events << "profile,edge,main,io,request,state,inner,entry,err_set,ack,ff1,ff2,fire,dirty,late,changed\n";
    run("before", Before, 2);
    run("after", After, 2);
    run("phase0", Together, 0);
    run("phase1", Together, 1);
    run("phase2", Together, 2);
    run("phase3", Together, 3);
    run("first_io_late", Together, 2, DelayIO);
    run("early_error", Together, 2, EarlyError);
    run("last_error", Together, 2, LastError);
    run("stall37", Together, 2, Stall);
    run("extra_read", Together, 2, ExtraRead);
    run("no_request", Together, 2, NoRequest);
    run("request_ends", Together, 2, ShortRequest);
    walks.close();
    events.close();
    return walks.good() && events.good() ? 0 : 1;
}
