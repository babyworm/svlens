const svgNS = 'http://www.w3.org/2000/svg';
function draw(parent, tag, attributes, label) {
  const el = document.createElementNS(svgNS, tag);
  for (const [k,v] of Object.entries(attributes)) el.setAttribute(k, v);
  if (label != null) el.textContent = label;
  parent.append(el);
  return el;
}
function activate(el, fn) {
  el.setAttribute('tabindex','0');
  el.setAttribute('role','button');
  el.addEventListener('click', fn);
  el.addEventListener('keydown', e => {
    if (e.key === 'Enter' || e.key === ' ') { e.preventDefault(); fn(); }
  });
}

const scene = $('scene'), world = $('world');
const W = 202, H = 92, pitchX = 326, pitchY = 129;
let bounds, zoom = 1, tx = 0, ty = 0;
function transform() {
  world.setAttribute('transform', 'translate(' + tx + ' ' + ty + ') scale(' + zoom + ')');
  $('fit').textContent = Math.round(zoom * 100) + '%';
}
function fit() {
  if (!bounds || !scene.clientWidth) return;
  delete current().camera;
  const w = scene.clientWidth, h = scene.clientHeight;
  zoom = Math.min(1.26, (w-32)/bounds.w, (h-20)/bounds.h);
  tx = (w-bounds.w*zoom)/2 - bounds.x*zoom;
  ty = (h-bounds.h*zoom)/2 - bounds.y*zoom;
  transform();
}
// Keep a user-selected graph point centered when the inspector changes height.
function manualView() {
  current().camera = {x:tx-scene.clientWidth/2, y:ty-scene.clientHeight/2, zoom};
  transform();
}
function zoomAt(factor, x=scene.clientWidth/2, y=scene.clientHeight/2) {
  const next = Math.max(.08,Math.min(4,zoom*factor));
  tx = x - (x-tx)*next/zoom;
  ty = y - (y-ty)*next/zoom;
  zoom = next;
  manualView();
}
let drag;
scene.addEventListener('pointerdown', e => {
  if (e.button !== 0 || e.target.closest('[role="button"]')) return;
  scene.setPointerCapture(e.pointerId);
  drag = {x: e.clientX - tx, y: e.clientY - ty};
});
scene.addEventListener('pointermove', e => {
  if (drag) { tx = e.clientX - drag.x; ty = e.clientY - drag.y; manualView(); }
});
scene.addEventListener('lostpointercapture', () => { drag = null; });
scene.addEventListener('wheel', e => {
  e.preventDefault();
  const r = scene.getBoundingClientRect();
  zoomAt(Math.exp(Math.max(-.5,Math.min(.5,-e.deltaY*.0015))),e.clientX-r.left,e.clientY-r.top);
}, {passive:false});
scene.addEventListener('keydown', e => {
  if (e.key === '+' || e.key === '=') zoomAt(1.2);
  if (e.key === '-') zoomAt(1/1.2);
  if (e.key === '0') fit();
});
$('in').onclick = () => zoomAt(1.2);
$('out').onclick = () => zoomAt(1/1.2);
$('fit').onclick = fit;
function restoreCamera(camera) {
  if (!camera) return fit();
  tx = camera.x + scene.clientWidth/2;
  ty = camera.y + scene.clientHeight/2;
  zoom = camera.zoom;
  transform();
}
new view.ResizeObserver(()=>{
  restoreCamera(current().camera);
  $('steps').scrollLeft = $('steps').scrollWidth;
  if (rtl) $('main').querySelectorAll('.nx-lines mark').forEach(revealSource);
}).observe(scene);

// Internal consumers do not establish a binding at the parent instance.
// Use the pin's own finding, never the number of visible links.
function pinWarning(n) {
  if (cdc || !n.rows || !n.direction || n.direction === 'net') return;
  for (const i of n.rows) {
    const f = findings[i];
    if (f.port !== n.name) continue;
    if (f.type === 'DANGLING_OUTPUT')
      return {label:'OPEN ' + nodeKind(n).toUpperCase(), short:'OPEN', tint:color(f)};
    if (f.type === 'UNDRIVEN_INPUT' && n.width && f.undriven_bits?.length) {
      const [range] = f.undriven_bits;
      const full = range.low === 0 && range.high === n.width - 1;
      return {label:full?'UNDRIVEN':'BIT GAPS', short:full?'NO DRIVE':'GAPS', tint:color(f)};
    }
  }
}

function drawNode(n, point, active, focus, compact, selection, repeat) {
  const {x,y} = point;
  const tint = domainColor(groupKey(n));
  const pin = pinWarning(n);
  const badge = pin?.label || nodeKind(n).toUpperCase();
  const domain = cdc ? [edgeArrow(n.edge),n.domain || 'Clock unknown'].filter(Boolean).join(' ') :
    parent(n.name) || 'Top level';
  const timing = cdc && [n.edge,clockLabel(n.domain)].filter(Boolean).join(' ');
  const range = ffRange(n,selection,repeat);
  const signal = leaf(n.name) + (range.startsWith('[') ? range : '');
  const count = selection && rangeWidth(selection,repeat)*(repeat?.count || 1);
  const width = count && count<n.width ? count+' of '+nodeWidth(n) : nodeWidth(n);
  const g = draw(world, 'g', {transform:'translate('+x+' '+y+')','data-node':n.name,
    'aria-label': n.name + range + ', ' + (timing || domain) + ', ' + badge});
  activate(g, () => follow(n));
  draw(g, 'title', {}, [n.name+range, pin?.label, width, timing, fmtSite(n)].filter(Boolean).join(' · '));
  if (compact) {
    draw(g,'rect',{class:'nx-shell',y:22,width:W,height:42,rx:6,fill:active?'#1a293b':'#142030',
      stroke:active?tint:'#384a60','stroke-width':focus?2.6:1.3});
    draw(g,'text',{x:10,y:39,'font-family':'var(--mono)','font-weight':650,'font-size':14,fill:'#f0f5fc'},
      shorten(signal,pin ? 20-pin.short.length : 21));
    if (pin) draw(g,'text',{x:W-10,y:39,'font-size':11,'font-weight':700,'text-anchor':'end',fill:pin.tint},pin.short);
    draw(g,'text',{x:10,y:56,'font-family':'var(--mono)','font-size':13,fill:tint},shorten(domain,22));
    return;
  }
  if (focus) draw(g,'rect',{x:-5,y:-5,width:W+10,height:H+10,rx:12,stroke:tint,'stroke-opacity':.3,fill:'none'});
  draw(g,'rect',{class:'nx-shell',width:W,height:H,rx:8,fill:active?'#1a293b':'#142030',
    stroke:active?tint:'#384a60','stroke-width':active?1.8:1.1});
  const label = (text,x,y,attrs) => draw(g,'text',{x,y,fill:'#9fb3c9','font-size':12,...attrs},text);
  const icon = cdc && !n.reported ? 'M15 12h15v14H15z M15 16l5 3-5 3 M11 19h4m15 0h4'
    : 'M12 14h11l6 5-6 5H12z M29 19h5';
  draw(g,'path',{d:icon,stroke:tint,'stroke-width':1.5,'stroke-linejoin':'round',fill:'none'});
  const instance = parent(n.name);
  label(pin && width.length > 9 ? pin.short : badge,41,23,{fill:pin?.tint || tint,'font-size':10.8,
    'letter-spacing':pin ? 0 : 1,'font-weight':700});
  // The instance and bit count share one line. Keep the full width visible.
  const room = Math.min(11, 16 - width.length);
  if (badge==='FF' && instance.includes('.') && room >= 3)
    label(shorten(leaf(instance),room),64,23,{'font-family':'var(--mono)','font-size':11});
  label(width,W-13,23,{'text-anchor':'end','font-family':'var(--mono)'});
  // Leave room for the memory name beside a strided row selection.
  const name = shorten(signal,repeat ? 24 : 19);
  const size = name.length<=19 ? 15.5 : 290/name.length;
  label(name,13,49,{'font-family':'var(--mono)','font-size':size,'font-weight':650,fill:'#f0f5fc'});
  draw(g,'path',{d:'M1 60H201',stroke:'#304052'});
  if (cdc) draw(g,'path',{d:'M13 79h5v-8h8v8h5v-8h4',fill:'none',stroke:tint,'stroke-width':1.6});
  label(shorten(domain,cdc?20:23),cdc?43:13,80,{'font-family':'var(--mono)',fill:tint});
  for (const x of [0,W])
    draw(g,'circle',{cx:x,cy:43,r:3.5,fill:'#142030',stroke:active?tint:'#7087a2','stroke-width':1.6});
}

const clockLabels = new Map([
  ['asynchronous','CDC'], ['same_source','Same source'], ['divided','Divided'], ['gated','Gated'],
  ['physically_exclusive','Physical excl.'], ['logically_exclusive','Logical excl.']
]);

function drawGraph(state) {
  const pair = !!(state.routeEdge && state.pairOnly);
  $('pair').hidden = !state.routeEdge;
  $('pair').setAttribute('aria-pressed',String(pair));
  $('depth').disabled = pair;
  const graph = pair ? neighbourhood({edge:state.routeEdge},0) : neighbourhood(state,Number($('depth').value));
  const {layers,placement,links,primary,roots,focus} = graph;
  const f = state.index == null ? null : findings[state.index];
  world.replaceChildren();
  $('defs').replaceChildren();
  $('legend').replaceChildren();
  $('empty').hidden = !!focus;
  $('main').classList.toggle('nx-task-limit',!!f?.task_limit);
  if (!focus) {
    bounds = null;
    if (f?.task_limit) {
      const panel = $('empty'), loc = f.task_context?.file ? f.task_context : site(f,'dest');
      panel.replaceChildren();
      const signal = taskSignal(f);
      const title = f.task_context && f.task_context.target_kind!=='register' ? taskStopLabel(f)+' unresolved' :
        f.task_limit.kind==='local_value' ? 'Local value unknown' :
        f.task_limit.kind==='write_value' ? 'Register write unresolved' :
        signal ? 'Argument order conflict' : 'Task expansion stopped';
      badge(panel,title,'var(--amber)');
      add(panel,'h3',signal || f.source);
      const label = loc===f.task_context ? taskCauseLabel(f) : signal ? taskStopLabel(f) : '';
      add(panel,'p',[label,fmtSite(loc)].filter(Boolean).join(' · '));
      if (rtl && loc.file) renderExcerpt(add(panel,'div',null,'nx-lines'),loc);
      $('hint').textContent = 'No register path available for this call';
      return;
    }
    $('empty').textContent = nodes.length ? 'Select a signal in the Signals tab to trace its connections.' : 'No signals in this report.';
    $('hint').textContent = '';
    return;
  }
  const colors = new Set();
  for (const n of placement.keys()) {
    const key = groupKey(n);
    if (!key || colors.has(key)) continue;
    colors.add(key);
    const item = add($('legend'),'span');
    item.style.color = domainColor(key);
    add(item,'i','', 'nx-dot');
    const label = add(item,'code',key,'nx-elide');
    const d = clocks.get(key);
    label.title = key;
    if (cdc && d?.period_ns) add(item,'small',d.period_ns + ' ns');
  }
  const compact = [...layers.values()].some(column=>column.length > 4);
  const positions = new Map();
  for (const [col,column] of layers) {
    if (compact && f?.rule==='Port_input') column.sort((a,b)=>(a.domain || '').localeCompare(b.domain || ''));
    // Centre the two selected endpoints on the same track. The rest of
    // each column grows alternately above and below the highlighted path.
    const centre = column.length % 2 === 0 && !column.some(n=>roots.has(n)) ? .5 : 0;
    column.forEach((n,i) => {
      const row = i%2 ? -(i+1)/2 : i/2;
      const y = compact ? (i-(column.length-1)/2)*52 : (row+centre)*pitchY;
      positions.set(n,{x:col*pitchX,y});
    });
  }
  const points = [...positions.values()];
  const xs = points.map(p=>p.x), ys = points.map(p=>p.y);
  let minX = Math.min(...xs)-12, maxX = Math.max(...xs)+W+12;
  const minY = Math.min(...ys)+(compact?18:-8);
  let maxY = Math.max(...ys)+(compact?68:H+8);
  const markers = new Map();
  function arrow(tint) {
    if (!markers.has(tint)) {
      const id = 'nx-arrow-' + markers.size;
      markers.set(tint,id);
      const marker = draw($('defs'),'marker',{id,viewBox:'0 0 10 10',refX:9,refY:5,
        markerWidth:10,markerHeight:10,orient:'auto',markerUnits:'userSpaceOnUse'});
      draw(marker,'path',{d:'M0 0 L10 5 L0 10 Z',fill:tint});
    }
    return 'url(#' + markers.get(tint) + ')';
  }
  let index = 0;
  const parallel = new Map();
  for (const e of links) {
    const key = e.a.id + ':' + e.b.id;
    parallel.set(key,(parallel.get(key)||0)+1);
  }
  const drawn = new Map();
  const wireKind = e => e===state.routeEdge ? state.routeKind : isSelector(e) ? 'control' : e.kind;
  function wire(e) {
    const from = positions.get(e.a), to = positions.get(e.b), active = primary.has(e);
    const key = e.a.id + ':' + e.b.id, nth = drawn.get(key)||0;
    drawn.set(key,nth+1);
    const spread = Math.min(15,56/parallel.get(key))*(nth-(parallel.get(key)-1)/2);
    const dx = to.x-from.x;
    const evidence = clockFinding(e);
    const opposite = evidence?.relationship==='same_source' && e.a.edge && e.b.edge && e.a.edge!==e.b.edge;
    const cross = opposite ? 'Opposite edges' : clockLabels.get(evidence?.relationship);
    const detail = cross ? ' · '+evidence.rule+' · '+evidence.relationship : '';
    const tint = active ? (f ? color(f) : '#62dfc4') : cross === 'CDC' ? '#a695e0' : '#6b829e';
    const special = isReview(e) || e.kind === 'dependency' || (approximate(e) && !isSelector(e));
    const kind = wireKind(e);
    const dashed = special ? '3 5' : kind === 'control' ? '9 4' : '';
    const label = e.mixed && e===state.routeEdge ? 'FF '+kind+' branch' : edgeKind(e);
    const g = draw(world,'g',{'data-edge':index++,'data-kind':kind,
      'data-from':e.kind === 'peer' ? e.raw.source : e.a.name,
      'data-to':e.kind === 'peer' ? e.raw.dest : e.b.name,
      'aria-label':label + ' from ' + e.a.name + ' to ' + e.b.name + detail});
    if (e===state.via) g.setAttribute('data-followed','');
    activate(g, () => visit({edge:e, origin: active ? state.index ?? state.origin : undefined,
      pairOnly:e===state.routeEdge && state.pairOnly,
      mapping:e===state.routeEdge ? state.mapping : undefined,
      branch:e===state.routeEdge ? state.branch : undefined, hop:e===state.routeEdge ? state.hop : undefined}));
    draw(g,'title',{},label+' · '+e.a.name+' → '+e.b.name+detail);
    let path;
    const y = from.y+43, v = to.y+43;
    const x = from.x+W+4, u = to.x-5;
    if (dx === pitchX) {
      path = 'M'+x+','+y+' C'+(x+57)+','+(y+spread)+' '+(u-57)+','+(v+spread)+' '+u+','+v;
    } else if (dx === -pitchX && e.a !== e.b) {
      const left = from.x-4, right = to.x+W+5;
      path = 'M'+left+','+y+' C'+(left-55)+','+(y+45+spread)+' '+(right+55)+','+(v+45+spread)+' '+right+','+v;
    } else {
      // Feed-back and skip edges go around the bottom, never through a node.
      const lane = maxY+14;
      maxY = lane+6;
      minX = Math.min(minX,u-26);
      maxX = Math.max(maxX,x+26);
      path = 'M'+x+','+y+' h18 v'+(lane-y)+' H'+(u-18)+' V'+v+' H'+u;
    }
    draw(g,'path',{class:'nx-wire',d:path,stroke:tint,'stroke-width':active?2.8:1.8,'stroke-dasharray':dashed,
      'stroke-linejoin':'round',fill:'none','marker-end':arrow(tint)});
    const hit = draw(g,'path',{d:path,'data-hit':'',stroke:'transparent','stroke-width':14,fill:'none','pointer-events':'stroke'});
    if (!compact && (active || cross || kind === 'control') && dx === pitchX && Math.abs(y-v)<80 && !nth) {
      const mid = hit.getPointAtLength(hit.getTotalLength()/2);
      const txt = isSelector(e) ? 'Selector' : approximate(e) ? 'Approximate' : e.kind==='peer' && e.a.width && e.b.width && e.a.width !== e.b.width ?
        e.a.width+' → '+e.b.width+' bit' : cross || label;
      draw(g,'text',{x:mid.x,y:mid.y-11,fill:tint,'text-anchor':'middle','font-size':11.5,
        'font-weight':650,stroke:'#0c131d','stroke-width':5,'paint-order':'stroke'},txt);
    }
  }
  for (const e of links) if (!primary.has(e)) wire(e);
  for (const e of primary) wire(e);
  for (const [n,p] of positions) {
    const launch = n===state.routeEdge?.a;
    const lane = (launch || n===state.routeEdge?.b) && state.routeBits;
    drawNode(n,p,roots.has(n),n===state.node,compact,launch ? lane?.source : lane?.dest,
      launch ? lane?.source_repeat : lane?.repeat);
  }
  bounds = {x:minX,y:minY,w:maxX-minX,h:maxY-minY};
  const hint = [positions.size+(positions.size===1?' signal':' signals'),links.size+(links.size===1?' link':' links')];
  if (pair) hint.push('Pair only');
  if (graph.clipped) hint.push('Partial view · follow a signal for more');
  if (network.truncated) hint.push('Dependency export limited');
  if ([...links].some(e => wireKind(e) === 'control')) hint.push('Dashed control');
  if ([...links].some(isReview)) hint.push('Dotted report relation');
  if ([...links].some(e => e.kind === 'dependency')) hint.push('Dotted dependency');
  if ([...links].some(e => approximate(e))) hint.push('Approximate mapping');
  $('hint').textContent = hint.join('  ·  ');
  restoreCamera(state.camera);
}
