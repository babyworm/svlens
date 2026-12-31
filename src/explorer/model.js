// The register graph and the report describe different relations. In particular,
// c.path can contain parallel receivers, control terms, or an unordered summary.
const cdc = !!document.getElementById('report-data');
const report = cdc ? window.cdcReport : window.DATA;
const findings = cdc ? report.crossings : report.issues;
const network = JSON.parse(document.getElementById('network-data').textContent);
// A result window and its detail windows share one index, including when
// the two endpoints are in different modules with the same file basename.
const rtl = (() => {
  const data = document.getElementById('rtl-data');
  if (!data) return;
  const {lines,truncated} = JSON.parse(data.textContent);
  const files = new Map();
  for (const [file,line,text] of lines) {
    if (!files.has(file)) files.set(file,new Map());
    files.get(file).set(line,text);
  }
  return {files,truncated};
})();
const nodes = network.nodes;
const names = new Map();
const clocks = new Map((report.domains || []).map(d => [d.name, d]));
const parent = name => name.slice(0, Math.max(0, name.lastIndexOf('.')));
const leaf = name => name.slice(name.lastIndexOf('.') + 1);
const shorten = (s, size) => s.length > size ? '…' + s.slice(1 - size) : s;
const number = n => n.toLocaleString('en-US');
const level = f => f.category || f.severity;
const rule = f => f.rule || f.type || 'Review';
const taskSignal = f => f?.task_limit?.signal || '';
const taskCauseLabel = f => ({loop_condition:'Loop condition', loop_step:'Loop step', loop_initial:'Loop initializer',
  loop_header:'Loop header', loop_body:'Loop body', indexed_write:'Indexed write'})[f?.task_context?.cause] || 'Function body';
const taskStopLabel = f => f?.task_context?.target_kind === 'argument' ? 'Argument value' :
  f?.task_context?.target_kind === 'local' ? 'Local assignment' :
  f?.task_limit?.kind === 'local_value' ? 'Local value' :
  f?.task_limit?.kind === 'write_value' ? 'Sampled value' :
  taskSignal(f) ? 'Shared write' : 'Expansion stopped';
const holdLabel = (hold, short=false) => hold.path_exclusion ?
  (short ? 'path excluded' : 'CDC path · excluded') :
  hold.proof_label || (short ? hold.status : 'Data-hold · '+hold.status);
const warning = f => f.category === 'INFO' && (!!f.task_limit || ['violated', 'conditional'].includes(f.hold_check?.status)
  || (f.declaration && f.hold_check?.status === 'unproven'));
const tone = f => ({VIOLATION: 'red', ERROR: 'red', CAUTION: 'amber', WARN: 'amber',
  CONVENTION: 'blue', INFO: warning(f) ? 'amber' : 'accent'})[level(f)] || 'muted';
const color = f => 'var(--' + tone(f) + ')';
const portName = port => port?.instance ? port.instance + '.' + port.port : port?.port;
const sourceName = f => cdc ? f.source : portName(f.source) || f.sgdc_from || f.port;
const destName = f => cdc ? f.dest : portName(f.dest) || f.sgdc_to;
const site = (f, role) => !cdc ? f[role + '_binding'] : {
  file: f[role + '_file'], line: f[role + '_line'], column: f[role + '_column']
};
const fmtSite = loc => loc?.file ? [loc.file, loc.line, loc.column].filter(Boolean).join(':') : '';
const bits = range => range ? '[' + range.high + ':' + range.low + ']' : '';
const isReview = e => ['finding','receiver','origin','driver'].includes(e.kind);
const approximate = e => e.raw?.kind === 'approximate';
const isSelector = e => e.raw?.selector_bits?.length > 0;
const edgeKind = e => isSelector(e) ? 'Selector dependency' : e.mixed ? 'FF data + control' : approximate(e) ? 'Approximate mapping' : ({finding:'Report relation', receiver:'First receiver', dependency:'Dependency',
  origin:'Undriven origin', driver:'Driver', data:'FF data', control:'FF control', peer:'Port connection',
  binding:'Port binding', assignment:'Assignment', copy:'Copy'})[e.kind] || e.kind;

// Carry the selected offsets through one-to-one wiring only. A dependency
// through logic can mix lanes, even when both ports have the same width.
function walkBits(edge, forward, allowed) {
  const {a,b,kind,raw} = edge;
  if (kind!=='copy' && !(kind==='peer' && raw.kind==='direct' && raw.status==='OK')) return {};
  const source = raw.source_bits || (a.width && {low:0, high:a.width-1});
  const dest = raw.dest_bits || (b.width && {low:0, high:b.width-1});
  if (!source || !dest || raw.narrowing || source.high-source.low!==dest.high-dest.low) return {};
  const [near,far] = forward ? [source,dest] : [dest,source];
  if (!allowed) return {range:far};
  const low = Math.max(allowed.low,near.low), high = Math.min(allowed.high,near.high);
  if (low>high) return {range:far, gap:bits(allowed)+' / '+bits(near)};
  const offset = far.low-near.low;
  return {range:{low:low+offset, high:high+offset}};
}

function register(n, id) {
  n.id = id;
  n.inputs = [];
  n.outputs = [];
  // The analyzer may split a register into multiple writers with the same name.
  // An ambiguous textual reference must not connect all of their neighbours.
  names.set(n.name, names.has(n.name) ? null : n);
}
nodes.forEach(register);
function resolve(name, extra = {}) {
  if (!name) return null;
  if (!cdc && !names.has(name)) {
    // The connection JSON appends a display width to a port identifier.
    const base = name.replace(/\[\d+:0\]$/, '');
    if (names.has(base)) name = base;
  }
  if (names.get(name)) return names.get(name);
  const n = {name, reported: true, ambiguous: names.has(name), ...extra};
  register(n, nodes.length);
  nodes.push(n);
  names.set(name, n);
  return n;
}
function link(a, b, kind, raw, flags, route) {
  if (!a || !b) return;
  const edge = {a, b, kind, raw, flags, route, mixed:!!(flags & 32)};
  a.outputs.push(edge);
  b.inputs.push(edge);
  return edge;
}
if (cdc) {
  for (const [i, [a, b, flags, route, prefix, replacement]] of network.edges.entries()) {
    // Bit routes can reveal control behind an ordinary-looking read of a mux output.
    const control = (flags & 17) && !(flags & 32);
    const edge = link(nodes[a], nodes[b], control ? 'control' : 'data', null, flags, route);
    if (edge && prefix && replacement) edge.fork = {prefix,replacement};
    const bits = network.edge_bits?.[i];
    if (edge && bits != null) edge.bitMap = network.bit_maps[bits];
    if (edge && network.more_paths?.[i]) edge.morePaths = network.more_paths[i];
  }
} else {
  for (const e of report.connections)
    link(resolve(e.source), resolve(e.dest), 'peer', e);
  for (const e of network.edges)
    link(resolve(e.source), resolve(e.dest), e.kind, e);
}
const endpoints = [];
function rowEndpoint(f, side, name) {
  const n = resolve(name, {domain: f[side + '_domain'], width: f[side]?.width, ...site(f, side)});
  if (!n) return n;
  if (n.reported && n.domain !== f[side + '_domain']) n.domain = '';
  return n;
}
for (let i = 0; i < findings.length; i++) {
  const f = findings[i];
  if (f.task_limit) {
    endpoints.push({a:null,b:null});
    continue;
  }
  // A coverage summary groups independent input cones. Its labels are
  // not circuit endpoints and there is no wire between the group members.
  if (f.rule==='Setup_trace' && f.path?.length) {
    const affected = f.path.map(name=>names.get(name)).filter(Boolean);
    for (const n of affected) (n.rows ||= []).push(i);
    endpoints.push({a:null,b:affected[0] || resolve(f.path[0])});
    continue;
  }
  const a = rowEndpoint(f, 'source', sourceName(f));
  const b = rowEndpoint(f, 'dest', destName(f));
  endpoints.push({a,b});
  if (a) (a.rows ||= []).push(i);
  if (b && a !== b) (b.rows ||= []).push(i);
}
// SGDC can group distinct clock names or explicitly separate matching periods.
// Rely on the analyzer's directed FF pair and relationship in either case.
function clockFinding(e) {
  if (!cdc || (e.kind !== 'data' && e.kind !== 'control')) return;
  const src = e.a.rows, dst = e.b.rows;
  if (!src || !dst) return;
  for (const i of src.length < dst.length ? src : dst) {
    if (endpoints[i].a !== e.a || endpoints[i].b !== e.b) continue;
    const f = findings[i];
    if (f.rule?.startsWith('Ac_cdc') && f.source_domain === e.a.domain && f.dest_domain === e.b.domain)
      return f;
  }
}
const palette = ['#64dabe','#a997ff','#6ebaff','#e3b267','#e091bc','#96d7f2','#c0d58a'];
const domainColors = new Map();
function domainColor(key) {
  if (!key) return '#96a8bd';
  if (!domainColors.has(key)) domainColors.set(key, palette[domainColors.size % palette.length]);
  return domainColors.get(key);
}
const groupKey = n => cdc ? n.domain : parent(n.name);
const nodeKind = n => cdc ? (n.reported ? 'Endpoint' : 'FF') : n.direction || 'Signal';
const nodeWidth = n => n.width ? n.width + (n.width === 1 ? ' bit' : ' bits') : '';
const domainsOf = (f, side) => f[side + '_domain'] || f.clock_phase?.[side + '_domain'] || '';
const edgeArrow = edge => edge==='posedge' ? '↑' : edge==='negedge' ? '↓' : '';
function clockLabel(key) {
  const period = clocks.get(key)?.period_ns;
  return key ? key + (period ? ' · ' + period + ' ns' : '') : 'Clock unknown';
}

// Synthetic edges belong only to the selected diagnostic. They never enter
// the fan-in / fan-out index used to walk the physical graph.
function findingLinks(i) {
  const f = findings[i], {a, b} = endpoints[i];
  if (f.rule === 'Port_input' && a && f.path?.length)
    return [...new Set(f.path)].filter(Boolean).map(name => ({a,b:resolve(name),kind:'receiver'}));
  if (f.driver_sites?.length && a) {
    return f.driver_sites.map((s,j) => {
      const driver = s.port ? resolve(s.port) : {name:'Driver ' + (j + 1), id:'driver' + i + '-' + j,
        direction:'assignment', inputs:[], outputs:[], ...s};
      return {a:driver, b:a, kind:'driver', raw:s};
    });
  }
  if (f.undriven_origins?.length && a)
    return f.undriven_origins.map(s => ({a:resolve(s.signal), b:a, kind:'origin', raw:s}));
  if (!a || !b) return [];
  const links = [];
  for (const pair of [{a,b}, ...(f.related_paths || []).map(p => ({a:resolve(p.source),b:resolve(p.dest)}))]) {
    if (!pair.a || !pair.b) continue;
    const match = pair.a.outputs.filter(e => e.b === pair.b && (cdc || e.kind === 'peer'));
    if (!match.length || (cdc && rule(f).startsWith('Data_')))
      links.push({...pair, kind:'finding'});
    else links.push(...match);
  }
  return links;
}

// Expand a bounded number of rings. Keep every unseen neighbour reachable in
// the inspector, including those in a high-fanout design and feedback loops.
function neighbourhood(state, rings) {
  const selected = state.edge ? [state.edge] : state.index != null ? findingLinks(state.index) : [];
  const maxRows = rings === 1 && selected.length <= 3 ? 3 : 10;
  const focus = state.node || selected[0]?.a || endpoints[state.index]?.a || endpoints[state.index]?.b;
  const layers = new Map(), placement = new Map(), links = new Set(), primary = new Set();
  let clipped = false;
  function place(node, rank) {
    if (placement.has(node)) return true;
    if (!layers.has(rank)) layers.set(rank, []);
    const column = layers.get(rank);
    if (column.length >= maxRows || placement.size >= 40) {
      clipped = true;
      return false;
    }
    placement.set(node,rank);
    column.push(node);
    return true;
  }
  if (!focus) return {layers,placement,links,primary};
  if (!selected.length) place(focus,0);
  for (const e of selected) {
    if (place(e.a,0) && place(e.b,1)) {
      links.add(e);
      primary.add(e);
    }
  }
  const roots = new Set(placement.keys());
  const onlyRelations = selected.length && selected.every(isReview) && !state.edge;
  const depth = rings - (onlyRelations ? 1 : 0);
  let frontier = [...roots];
  for (let step = 0; step < depth; step++) {
    const next = [];
    for (const n of frontier) {
      for (const side of ['inputs','outputs']) {
        const edges = n[side];
        if (edges.length > 40) clipped = true;
        // A user can follow the last of thousands of fan-out entries. Keep
        // that exact edge in the first column without expanding from both ends.
        const visible = edges.slice(0,40);
        const via = state.via;
        if (via && n===focus && (side==='inputs' ? via.b : via.a)===n) {
          const at = visible.indexOf(via);
          if (at>=0) visible.splice(at,1);
          visible.unshift(via);
          primary.add(via);
        }
        for (const e of visible) {
          if (links.has(e)) continue;
          const other = n === e.a ? e.b : e.a;
          if (isReview(selected[0] || {}) && roots.has(n) && roots.has(other)) continue;
          if (links.size >= 65) { clipped = true; break; }
          if (!placement.has(other)) {
            if (!place(other, placement.get(n) + (side === 'inputs' ? -1 : 1))) continue;
            next.push(other);
          }
          links.add(e);
        }
      }
    }
    frontier = next;
  }
  return {layers,placement,links,primary,roots,focus,clipped};
}
