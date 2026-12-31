#pragma once

namespace sv_cdccheck {

inline constexpr const char* CDC_HTML_TEMPLATE = R"SVLENSHTML(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1.0">
<title>svlens CDC: {{TOP_MODULE}}</title>
<style>
  :root { color-scheme: dark; --bg: #1a1c2b; --surface: #1e2b43; --border: #2b4265;
          --text: #e7ecf5; --muted: #a5afc2; --pink: #ff667f; --blue: #55aaf1;
          --green: #38d47e; --orange: #ff9a28; }
  * { box-sizing: border-box; }
  body { margin: 0; background: var(--bg); color: var(--text);
         font: 13px/1.45 -apple-system, BlinkMacSystemFont, "Segoe UI", sans-serif; }
  header { background: #1b2740; border-bottom: 1px solid var(--border);
           padding: 10px 24px; display: flex; align-items: center; gap: 18px; }
  .brand { color: var(--pink); font-size: 16px; font-weight: 750; }
  .top { color: #b9d0f5; font-weight: 650; }
  .tag { background: #28405e; border-radius: 12px; padding: 2px 10px; font-size: 11px; }
  nav { background: #1b2740; border-bottom: 1px solid var(--border); padding: 0 24px; }
  nav span { display: inline-block; padding: 11px 22px; color: var(--pink);
             border-bottom: 2px solid var(--pink); font-weight: 650; }
  main { max-width: 1600px; margin: 0 auto; padding: 24px; }
  .stats { display: grid; grid-template-columns: repeat(5, minmax(120px, 1fr)); gap: 12px; }
  .stat { background: var(--surface); border: 1px solid var(--border); border-radius: 9px;
          padding: 17px 20px; min-height: 78px; }
  .stat strong { display: block; font-size: 27px; line-height: 1.15; }
  .stat span { color: var(--muted); font-size: 11px; text-transform: uppercase; letter-spacing: .07em; }
  .stat[data-kind="violations"] strong { color: #ff755f; }
  .stat[data-kind="cautions"] strong { color: var(--orange); }
  .stat[data-kind="info"] strong { color: var(--green); }
  .stat[data-kind="domains"] strong { color: var(--blue); }
  .workspace { display: grid; grid-template-columns: 270px minmax(0, 1fr); gap: 16px; margin-top: 24px; }
  .panel { background: #1b2740; border: 1px solid var(--border); border-radius: 9px; }
  .panel h2 { margin: 0; padding: 17px 18px; font-size: 13px; letter-spacing: .08em;
              text-transform: uppercase; color: #b9c5d6; border-bottom: 1px solid var(--border); }
  .filters { padding: 16px; }
  label { display: block; color: var(--muted); font-size: 11px; font-weight: 700;
          text-transform: uppercase; letter-spacing: .06em; margin-bottom: 7px; }
  input, select { width: 100%; background: #152137; border: 1px solid #385071;
                  border-radius: 6px; color: var(--text); padding: 9px 10px;
                  margin-bottom: 16px; font: inherit; }
  input:focus, select:focus { outline: 2px solid var(--blue); outline-offset: 1px; }
  .hint { color: var(--muted); font-size: 12px; margin: 0; }
  .content { min-width: 0; display: grid; gap: 16px; }
  .table-wrap { overflow: auto; max-height: 360px; }
  table { border-collapse: collapse; width: 100%; text-align: left; }
  th, td { padding: 10px 12px; border-bottom: 1px solid #2b3853; white-space: nowrap; }
  th { position: sticky; top: 0; background: #22314d; color: #b7c4d7;
       font-size: 11px; text-transform: uppercase; letter-spacing: .05em; }
  tbody tr { cursor: pointer; }
  tbody tr:hover, tbody tr.selected { background: #2a3c59; }
  td.signal { max-width: 240px; overflow: hidden; text-overflow: ellipsis; }
  .badge { border-radius: 12px; padding: 3px 9px; font-size: 10px; font-weight: 750; }
  .badge.violation { color: #ffc0b8; background: #5b2a35; }
  .badge.caution { color: #ffd6a3; background: #594027; }
  .badge.info { color: #b5f3cf; background: #25513e; }
  .badge.waived { color: #cad0da; background: #434b5c; }
  .detail { padding: 18px; min-height: 210px; }
  .detail h3 { margin: 0 0 12px; color: #bed6fa; font-size: 15px; }
  .meta { display: flex; gap: 9px; flex-wrap: wrap; margin-bottom: 15px; }
  .meta span { background: #263958; padding: 4px 8px; border-radius: 5px; color: #c5d1e0; overflow-wrap: anywhere; }
  .trace { display: flex; flex-wrap: wrap; align-items: center; gap: 8px; margin-bottom: 15px; }
  .trace .node { background: #263d5f; border: 1px solid #3d6389; color: #d4e9ff;
                 border-radius: 6px; padding: 7px 10px; overflow-wrap: anywhere; }
  .trace .arrow { color: var(--pink); font-weight: 800; }
  .detail p { color: #c5cfdd; margin: 7px 0; }
  .timing { overflow-wrap: anywhere; }
  #timing-review { color: #ffd6a3; }
  #unused-phases li { padding: 5px 18px 5px 0; }
  .empty { color: var(--muted); padding: 18px; }
  @media (max-width: 900px) { .stats { grid-template-columns: repeat(2, 1fr); }
    .workspace { grid-template-columns: 1fr; } }
</style>
</head>
<body>
<header><span class="brand">svlens CDC</span><span class="top">{{TOP_MODULE}}</span>
  <span class="tag" id="crossing-count"></span></header>
<nav><span>Crossings</span></nav>
<main>
  <section class="stats" aria-label="CDC summary">
    <div class="stat" data-kind="violations"><strong id="stat-violations">0</strong><span>Violations</span></div>
    <div class="stat" data-kind="cautions"><strong id="stat-cautions">0</strong><span>Cautions</span></div>
    <div class="stat" data-kind="info"><strong id="stat-info">0</strong><span>Info</span></div>
    <div class="stat" data-kind="domains"><strong id="stat-domains">0</strong><span>Domains</span></div>
    <div class="stat"><strong id="stat-visible">0</strong><span>Visible crossings</span></div>
  </section>
  <div class="workspace">
    <aside class="panel"><h2>Explore hierarchy</h2><div class="filters">
      <label for="module-filter">Module path</label>
      <select id="module-filter"><option value="">All modules</option></select>
      <label for="category-filter">Category</label>
      <select id="category-filter"><option value="">All categories</option></select>
      <label for="search-input">Signal, rule or timing</label>
      <input id="search-input" type="search" placeholder="Filter crossings...">
      <p class="hint">Select a crossing to inspect its signal trace, clock relationship, and recommendation.</p>
    </div></aside>
    <div class="content">
      <section class="panel"><h2>Crossing list</h2><div class="table-wrap">
        <table><thead><tr><th>Category</th><th>Rule</th><th>Source</th><th>Destination</th><th>Sync</th></tr></thead>
        <tbody id="crossing-list"></tbody></table>
      </div></section>
      <section class="panel detail" aria-live="polite" id="trace-panel">
        <h3 id="detail-title">Select a crossing</h3>
        <div class="meta" id="detail-meta"></div>
        <div class="trace" id="trace-path"></div>
        <p class="timing" id="detail-phase"></p>
        <p class="timing" id="timing-review"></p>
        <p id="detail-hold"></p><ol id="detail-hold-trace"></ol>
        <p id="detail-periodic"></p><ol id="detail-periodic-trace"></ol>
        <p id="detail-rationale"></p><p id="detail-recommendation"></p>
      </section>
      <section class="panel timing" id="unused-phases" hidden>
        <h2>Unused divided-clock declarations</h2>
        <ul id="unused-phase-list"></ul>
      </section>
    </div>
  </div>
</main>
<script id="report-data" type="application/json">{{JSON_DATA}}</script>
<script>
(() => {
  const raw = document.getElementById('report-data').textContent;
  // An int64 offset may exceed JavaScript's exact integer range.
  function exactOffset(key, value, context) {
    if (key === 'offset_ps' && typeof value === 'number' && !Number.isSafeInteger(value))
      return context?.source ?? null;
    return value;
  }
  const report = JSON.parse(raw, /"offset_ps"\s*:\s*-?\d{16}/.test(raw) ? exactOffset : undefined);
  window.cdcReport = report;
  window.replayClocks = stop => {
    const rows = [];
    const add = (name,pin,event,edge) => {
      const text = [name,pin && event + ' ' + pin,'Effective edge ' + edge].filter(Boolean).join(' · ');
      rows.push({name,text});
    };
    add(stop.register,stop.clock,stop.event,stop.edge);
    if (stop.related_register) add(stop.related_register,stop.related_clock,stop.related_event,stop.related_edge);
    if (stop.driver_register) {
      const name = stop.driver_register;
      const pin = stop.driver_clock && stop.driver_event + ' ' + stop.driver_clock;
      rows.push({name,text:['Clock driver',name,pin].filter(Boolean).join(' · ')});
    }
    return rows;
  };
  window.driverInputs = stop => {
    const labels = {parent_clock:'Parent',other_clock:'Additional clock',gate:'Gate',
      async_control:'Async control',next_state:'Next state'};
    const groups = new Map();
    for (const pin of stop.driver_inputs ?? []) {
      const key = JSON.stringify([pin.role,pin.register || pin.signal,pin.clock,pin.event]);
      if (!groups.has(key)) groups.set(key,{pin,signals:[]});
      groups.get(key).signals.push(pin.signal);
    }
    return Array.from(groups.values(),({pin,signals})=>{
      const isClock = pin.role.endsWith('_clock');
      const edge = [pin.event,pin.clock].filter(Boolean).join(' ');
      const signal = signals.length>1 ? pin.register+' · '+signals.length+' bits' : pin.signal;
      const text = isClock ? [edge,signal].filter(Boolean).join(' ') :
        [signal,edge].filter(Boolean).join(' · ');
      return {name:pin.register,label:labels[pin.role] || pin.role,text,isClock,signals};
    });
  };
  window.arrivalSummary = a => {
    if (!a) return [];
    const result = ['Boolean arrival probe. Raise ' + a.trigger + ' in order ' +
      a.order.map(i=>'@'+i).join(', ') + '. ' + a.dest_bit + ' D=' + a.d + '.'];
    if (a.flipped_d) result.push('Flipping only ' + a.source_bit + ' gives D=' + a.flipped_d + '.');
    if (a.fixed_inputs.length) result.push('Hold ' + a.fixed_inputs.map(p=>p.signal+'='+p.value).join(', ') + '.');
    result.push('Expression ' + a.expression + '. Check the synthesized fanout, delays and sampling time.');
    return result;
  };
  window.dividerTiming = d => {
    if (!d) return;
    const parent = d.parent_event + ' ' + d.parent_clock;
    const gates = d.folded_gates ? ' · ' + d.folded_gates + ' folded gate' + (d.folded_gates===1?'':'s') : '';
    return {
      driver: d.generated_event + ' ' + d.generated_clock,
      release: d.release && ('Local reset ' + d.release.register + '=' + d.release.active +
        ' releases after parent edge ' + d.release.parent_edge),
      summary: 'Parent ' + parent + gates + '. Start with ' + d.reset + '=' + d.reset_active +
        ', then release reset. The parent may pause between steps.',
      steps: new Map(d.ticks.map(t=>[t.step,t.parent_edges+' × '+parent]))
    };
  };
  window.holdLimits = (hold,includePins=true) => {
    const result = [];
    const retry = hold?.focused_retry;
    if (retry)
      result.push('Focused data-hold retry with ' + retry.budget + ' steps per check (previously ' +
        retry.previous_budget + '). Checks at this destination sharing extra steps: ' + retry.rows + '.');
    const step = hold?.step_limit, resource = hold?.resource_limit;
    const progress = stop => {
      const bits = ' Tracked register bits: ' + stop.tracked_bits + '.';
      if (stop.peak_rings == null) return bits;
      if (['initial_state_reachability','fanout_sensitivity'].includes(stop.phase))
        return bits + ' Startup replay depth: ' + stop.peak_rings + '.';
      return bits + ' Peak rounds: ' + stop.peak_rings + '.' +
        (stop.peak_rings === 0 ? ' No target set built.' : '');
    };
    if (step)
      result.push('Stopped during ' + step.phase + ' after ' + step.spent + ' of ' + step.budget +
        ' steps. The next operation requested ' + step.requested + ' steps with ' +
        (step.budget - step.spent) + ' remaining.' +
        (step.max_steps ? ' Step cap: ' + step.max_steps + '.' : '') + progress(step));
    if (resource)
      result.push((step ? 'A retry' : 'Search') + ' stopped during ' + resource.phase + ' at the ' +
        resource.kind + ' limit of ' + resource.limit + ' after ' + resource.spent + ' of ' +
        resource.budget + ' steps.' + progress(resource));
    if (hold?.clock_replay) {
      const stop = hold.clock_replay;
      result.push('Clock replay blocked after ' + stop.candidate_rounds + ' candidate rounds.' + progress(stop));
      if (stop.blocker === 'cycle_without_edge' && stop.cycle) {
        const {start,period,state_bits,reset,reset_active} = stop.cycle;
        result.push('Stopped at candidate step ' + stop.failed_step + ' after ' + stop.parent_edges + ' parent edges.',
          'After releasing ' + reset + '=' + reset_active + ', all ' + state_bits +
          ' divider bits repeat from parent edge ' + start + ' every ' + period +
          ' parent edges without the required edge. Check the reset history and mode assumptions.');
      } else if (['parent_depth','stationary_driver','control_reasserted'].includes(stop.blocker)) {
        result.push('Stopped at candidate step ' + stop.failed_step + ' after ' + stop.parent_edges + ' parent edges.',
          stop.blocker === 'parent_depth' ? 'Increase --data-hold-depth to allow more parent edges.' :
          stop.blocker === 'control_reasserted' ? 'The internal control asserted again. Check for an asynchronous reset.' :
          'The divider stopped changing. Check its enable and reset.');
      } else if (stop.blocker === 'related_parent') {
        result.push('The parent cannot advance independently of another participating clock. Check the SGDC relationship.');
      } else if (stop.blocker === 'additional_clocks') {
        result.push('Replay all participating clocks together, including reset release.');
      } else if (stop.blocker === 'internal_control') {
        result.push('Establish the internal asynchronous control before replaying the divider.');
      } else if (stop.blocker === 'driver_input') {
        result.push('Establish the divider input value at each parent edge.');
      } else result.push(stop.kind === 'related_clocks' ? 'These edges cannot be scheduled independently.' :
        'The timing of this internal clock is unknown.');
      if (stop.folded_gates) result.push('Folded clock gates: ' + stop.folded_gates + '.');
      if (stop.driver_inputs_incomplete) result.push('Partial input list. Inspect the driver RTL for other dependencies.');
      if (includePins) {
        result.push(...window.replayClocks(stop).map(row => row.text + '.'));
        result.push(...window.driverInputs(stop).map(row=>row.label + ' · ' + row.text + '.'));
      }
    }
    if (hold?.limit_advice) result.push(hold.limit_advice);
    return result;
  };
  window.openFullReport = function() {
  const crossings = report.crossings || [];
  const $ = id => document.getElementById(id);
  const moduleOf = value => {
    const dot = String(value || '').lastIndexOf('.');
    return dot < 0 ? '' : value.slice(0, dot);
  };
  const modules = [...new Set(crossings.flatMap(c => [moduleOf(c.source), moduleOf(c.dest)]))]
    .filter(Boolean).sort();
  for (const module of modules) {
    const option = document.createElement('option');
    option.value = module;
    option.textContent = module;
    $('module-filter').append(option);
  }
  for (const category of [...new Set(crossings.map(c => c.category))].sort()) {
    const option = document.createElement('option');
    option.value = category;
    option.textContent = category;
    $('category-filter').append(option);
  }
  for (const key of ['violations', 'cautions', 'info'])
    $('stat-' + key).textContent = report.summary?.[key] ?? 0;
  $('stat-domains').textContent = (report.domains || []).length;
  $('crossing-count').textContent = crossings.length + ' crossings';

  function clockPair(item) {
    const phase = item.clock_phase;
    const clock = (domain, edge) => (domain || '?') + (edge ? ' (' + edge + ')' : '');
    const source = clock(item.source_domain || phase?.source_domain, item.source_edge || phase?.source_edge);
    const dest = clock(item.dest_domain || phase?.dest_domain, item.dest_edge || phase?.dest_edge);
    return source + ' → ' + dest;
  }
  function phaseText(phase) {
    const offset = phase.offset_ps == null ? 'See JSON for exact offset' : phase.offset_ps + ' ps';
    return [phase.id, offset, phase.reason, phase.owner, phase.date].filter(Boolean).join(' · ');
  }
  for (const phase of report.unused_clock_phases || []) {
    const item = document.createElement('li');
    item.textContent = clockPair(phase) + ' · ' + phaseText(phase);
    $('unused-phase-list').append(item);
    $('unused-phases').hidden = false;
  }

  let selected = null;
  function showDetail(crossing, row) {
    selected = crossing;
    $('detail-title').textContent = crossing.id + ' · ' + crossing.category;
    const meta = $('detail-meta');
    meta.replaceChildren();
    const items = [crossing.rule, crossing.sync_type, clockPair(crossing), crossing.relationship];
    for (const [check, cycles, reference] of [
      ['setup', crossing.sdc_multicycle_setup_cycles, crossing.sdc_multicycle_setup_reference],
      ['hold', crossing.sdc_multicycle_hold_cycles, crossing.sdc_multicycle_hold_reference]
    ]) {
      if (cycles != null)
        items.push('Multicycle ' + check + ' ' + cycles + (reference ? ' (' + reference + ')' : ''));
    }
    for (const item of items.filter(Boolean)) {
      const span = document.createElement('span');
      span.textContent = item;
      meta.append(span);
    }
    $('detail-phase').textContent = crossing.clock_phase ? 'Declared phase · ' + phaseText(crossing.clock_phase) : '';
    $('timing-review').textContent = crossing.timing_review?.length
      ? 'Timing review · ' + crossing.timing_review.join(' · ') : '';
    const trace = $('trace-path');
    trace.replaceChildren();
    // Path entries can be parallel receivers or control terms, not successive wires.
    const receivers = crossing.rule === 'Port_input' && crossing.path?.length;
    const points = receivers ? [crossing.source, ...new Set(crossing.path)] : [crossing.source, crossing.dest];
    points.filter(Boolean).forEach((point, index) => {
      if (index && (!receivers || index === 1)) {
        const arrow = document.createElement('span');
        arrow.className = 'arrow';
        arrow.textContent = receivers ? '→ First receivers' : '→';
        trace.append(arrow);
      }
      const node = document.createElement('span');
      node.className = 'node';
      node.textContent = point;
      trace.append(node);
    });
    if (!receivers && crossing.path?.length) {
      const context = document.createElement('p');
      context.textContent = 'Reported context · ' + crossing.path.join(' · ');
      trace.append(context);
    }
    const inspect = document.createElement('button');
    inspect.textContent = 'Trace in network';
    inspect.onclick = () => window.openNetwork(crossing);
    trace.append(inspect);
    const hold = crossing.hold_check;
    const fan = hold?.fanout_check;
    const reach = fan?.startup ?? hold?.initial_state_reachability;
    const divider = !fan && window.dividerTiming(hold?.divider_replay);
    $('detail-hold').textContent = hold
      ? [hold.proof_label ? hold.proof_label + '.' :
           hold.path_exclusion ? 'CDC path excluded.' : 'Data-hold ' + hold.status + '.', hold.reason,
         ...(hold.vcd ? ['VCD ' + hold.vcd + ' · ' +
           (hold.vcd_change_step ? 'source change at step ' + hold.vcd_change_step + ', ' : '') +
           'capture at step ' + hold.vcd_capture_step + ' (10 ticks per step).'] : []),
         ...window.holdLimits(hold),
         ...window.arrivalSummary(hold.arrival_probe),
         ...(divider ? ['Clock driver ' + divider.driver + '.',divider.summary] : []),
         ...(divider?.release ? [divider.release + '.'] : []),
         ...(fan ? ['Fanout Sensitivity · For the transition from ' + fan.source + ' through ' + fan.stage +
           ', assume ' + fan.delayed_sampler + '=' + Number(fan.delayed_value ?? fan.old_value) + ' and ' +
           fan.other_sampler + '=' + Number(fan.other_value ?? !fan.old_value) + ' at edge ' + fan.split_edge + '.',
           'This data-hold failure disappears when both samplers take the old value or both take the new value.'] : []),
         ...(reach ? [(fan ? '' : 'Initial State Reachability · ') + 'Power-up: ' + (reach.power_up.join(', ') || 'none'),
           '· Reset inputs: ' + (reach.reset_inputs.join(', ') || 'none'),
           '· Reset edges: ' + (reach.reset_edges.join(', ') || 'none'),
           '· Release state: ' + (reach.release_state.join(', ') || 'none') + '.'] : []),
         ...(fan?.assumptions ?? hold.assumptions).map(condition => 'Assumed: ' + condition)].join(' ') : '';
    const periodic = hold?.periodic;
    $('detail-periodic').textContent = periodic
      ? ['Periodic data-hold (diagnostic only)', periodic.status + '.', periodic.reason,
         ...window.holdLimits(periodic),
         ...(periodic.cycle_edges ? [periodic.source_period_ns + ' ns / ' + periodic.dest_period_ns + ' ns.',
           'Original order ' + periodic.original_edges + (periodic.original_order_possible ? ' fits.' : ' is impossible.')] : []),
         ...(periodic.assumptions ?? []), ...(periodic.vcd ? ['VCD ' + periodic.vcd] : []), periodic.edges ?? ''].join(' ') : '';
    const renderTrace = (id, steps, parent) => $(id).replaceChildren(...(steps ?? []).map((step,index) => {
      const item = document.createElement('li');
      const tick = parent?.get(index + 1);
      item.textContent = tick ? step + ' · ' + tick : step;
      return item;
    }));
    renderTrace('detail-hold-trace', fan?.trace ?? hold?.trace, divider?.steps);
    renderTrace('detail-periodic-trace', periodic?.trace);
    $('detail-rationale').textContent = crossing.rationale || '';
    $('detail-recommendation').textContent = crossing.recommendation || '';
    document.querySelectorAll('#crossing-list tr').forEach(item => item.classList.toggle('selected', item === row));
  }
  function render(preferred) {
    // Keep every filter that still admits the chosen graph finding.
    let module = $('module-filter').value;
    let category = $('category-filter').value;
    let query = $('search-input').value.trim().toLowerCase();
    const inModule = c => !module || [c.source, c.dest].some(path => String(path || '').startsWith(module + '.'));
    const inCategory = c => !category || c.category === category;
    const inSearch = c => !query || [c.source, c.dest, c.rule, c.id, c.source_domain, c.dest_domain,
                                      c.clock_phase?.id, ...(c.timing_review || [])]
      .some(value => String(value || '').toLowerCase().includes(query));
    if (preferred) {
      if (!inModule(preferred)) module = $('module-filter').value = '';
      if (!inCategory(preferred)) category = $('category-filter').value = '';
      if (!inSearch(preferred)) query = $('search-input').value = '';
    }
    const visible = crossings.filter(c => inModule(c) && inCategory(c) && inSearch(c));
    $('stat-visible').textContent = visible.length;
    $('trace-panel').hidden = !visible.length;
    const list = $('crossing-list');
    list.replaceChildren();
    // Avoid constructing hundreds of thousands of off-screen table rows.
    const page = visible.slice(0, 500);
    const active = preferred || (selected && visible.includes(selected) ? selected : visible[0]);
    const pinned = active && !page.includes(active);
    if (pinned) {
      page.pop();
      page.unshift(active);
    }
    for (const c of page) {
      const row = document.createElement('tr');
      row.dataset.id = c.id;
      const badge = document.createElement('span');
      badge.className = 'badge ' + c.category.toLowerCase();
      badge.textContent = c.category;
      const categoryCell = document.createElement('td');
      categoryCell.append(badge);
      row.append(categoryCell);
      for (const value of [c.rule, c.source, c.dest, c.sync_type]) {
        const cell = document.createElement('td');
        cell.className = 'signal';
        cell.title = value || '';
        cell.textContent = value || '—';
        row.append(cell);
      }
      row.addEventListener('click', () => showDetail(c, row));
      if (c === active) row.classList.add('selected');
      list.append(row);
    }
    if (visible.length > 500) {
      const cell = list.insertRow().insertCell();
      cell.colSpan = 5;
      cell.textContent = (pinned ? 'Showing the selected crossing and the first 499.' : 'Showing the first 500 crossings.') +
        ' Refine the filters or page through the network list.';
    }
    if (!visible.length) {
      const row = document.createElement('tr');
      const cell = document.createElement('td');
      cell.colSpan = 5;
      cell.className = 'empty';
      cell.textContent = 'No crossings match these filters.';
      row.append(cell);
      list.append(row);
    }
    const row = list.querySelector('.selected');
    if (row && active !== selected) showDetail(active,row);
    if (row && preferred) row.scrollIntoView({block:'nearest'});
  }
  for (const id of ['module-filter', 'category-filter', 'search-input'])
    $(id).addEventListener(id === 'search-input' ? 'input' : 'change', () => render());
  return render;
  };
})();
</script>
<script id="network-data" type="application/json">{{NETWORK_DATA}}</script>
)SVLENSHTML"
#include "network_explorer.inc"
                                                 R"SVLENSHTML(
</body>
</html>)SVLENSHTML";

} // namespace sv_cdccheck
