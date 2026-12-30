// Excerpts come from the analysis snapshot. Never resolve a reported path
// against the browser's filesystem or load a newer version of the design.
function reference(parent, label, loc, side = 'source') {
  if (!loc?.file) return;
  const text = [label,fmtSite(loc)].filter(Boolean).join('  ');
  if (!rtl || !loc.line) return add(parent,'p',text,'nx-muted');
  const link = button(parent,text,()=>{
    (current().sites ||= {})[side] = fmtSite(loc);
    $('rtl-tab').click();
  });
  link.dataset.site = loc.line;
  link.title = 'Inspect RTL at ' + fmtSite(loc);
}

// Slang's source column counts UTF-8 bytes. Tabs occupy one byte even
// when the browser displays them as several spaces.
function markSource(cell, text, column) {
  if (!Number.isInteger(column) || column<1) return;
  const bytes = new TextEncoder().encode(text), offset = column-1;
  if (offset>=bytes.length || (bytes[offset]&0xc0)===0x80) return;
  const prefix = new TextDecoder('utf-8',{ignoreBOM:true}).decode(bytes.subarray(0,offset));
  const rest = text.slice(prefix.length);
  const token = /^(?:\\\S+|[.\x60]?[a-zA-Z_$][\w$]*(?:\[[\d_:+ -]+\])*|\S)/u.exec(rest)?.[0];
  if (!token) return;
  cell.replaceChildren(prefix);
  const mark = add(cell,'mark',token);
  cell.append(rest.slice(token.length));
  return mark;
}

function renderExcerpt(code, loc) {
  code.replaceChildren();
  const lines = rtl.files.get(loc.file);
  if (!lines?.has(loc.line)) {
    add(code,'p',rtl.truncated ? 'Excerpt unavailable in this partial snapshot.' :
      'No excerpt recorded at this location.','nx-muted');
    return;
  }
  let mark;
  for (let i=loc.line-3; i<=loc.line+3; i++) {
    if (!lines.has(i)) continue;
    const row = add(code,'div');
    add(row,'span',i);
    const text = lines.get(i), cell = add(row,'code',text);
    if (i===loc.line) {
      row.setAttribute('aria-current','true');
      mark = markSource(cell,text,loc.column);
    }
  }
  code.scrollLeft = 0;
  // The RTL tab can still be hidden until its layout has been applied.
  // Keep the rest of the inspector and the graph in place.
  if (mark) requestAnimationFrame(()=>revealSource(mark));
}

function revealSource(mark) {
  if (!mark.isConnected) return;
  const code = mark.closest('.nx-lines');
  if (!code?.clientWidth) return;
  const frame = code.getBoundingClientRect(), at = mark.getBoundingClientRect();
  const gutter = mark.closest('[aria-current]')?.querySelector('span')?.getBoundingClientRect();
  if (at.right>frame.right-12 || at.left<(gutter?.right ?? frame.left))
    code.scrollLeft += at.left-frame.left-Math.max(64,(frame.width-at.width)/2);
}

function openPortLabel(pin) {
  return ({explicit_open:'Explicitly open port',empty_positional:'Empty positional slot',
    omitted:'Port omitted from instance'})[pin.kind] || 'Open port';
}

function rtlTab(state, tab, box) {
  if (!rtl) return;
  const f = findings[state.index];
  const a = state.node || state.edge?.a || endpoints[state.index]?.a;
  const b = state.edge?.b || endpoints[state.index]?.b;
  const groups = [];
  const drivers = f?.driver_sites || [];
  function group(n, side, label) {
    const sites = [], seen = new Set();
    function include(kind, loc) {
      if (!loc?.file || !loc.line || seen.has(fmtSite(loc))) return;
      seen.add(fmtSite(loc));
      sites.push({kind,loc});
    }
    drivers.forEach((driver,i)=>include(driver.port || 'Driver '+(i+1),driver));
    const endpoint = f && site(f,side);
    const pin = !cdc && side==='source' && f?.open_port;
    if (pin) include(openPortLabel(pin),pin);
    if (!cdc) {
      include('Binding',endpoint);
      include('Binding',n?.binding);
      if (!pin) include('Instance',n?.instance_site);
    }
    if (cdc) include(f?.task_limit ? (side==='source'?'Task call':taskStopLabel(f)) : 'Declaration',endpoint);
    if (side==='dest' && f?.task_context) include(taskCauseLabel(f),f.task_context);
    include('Declaration',n);
    if (pin) include('Instance',n?.instance_site);
    for (const loc of f?.[side + '_writes'] || n?.writes || []) include('Possible write',loc);
    if (cdc) include('Trace stopped at',n?.trace_site);
    if (!cdc && f && side==='source') include('Reported at',f);
    if (sites.length) groups.push({n,side,label,sites});
  }
  group(a,'source',f?.task_limit ? 'Caller' : drivers.length ? 'Driver A' : b?'Source':'Signal');
  if (drivers.length>1) group(a,'dest','Driver B');
  else if (!drivers.length) group(b,'dest',taskSignal(f) ? taskStopLabel(f) : f?.task_limit ? 'Task body':'Destination');
  if (!groups.length) return;
  const rtlButton = tab('RTL',()=>{
    const panels = add(box,'div',null,'nx-rtl');
    for (const {n,side,label,sites} of groups) {
      const panel = add(panels,'div',null,'nx-code');
      const heading = add(panel,'div',null,'nx-line');
      badge(heading,label,n ? domainColor(groupKey(n)) : 'var(--muted)');
      const taskName = side==='dest' && taskSignal(f) || f?.source;
      const title = add(heading,'strong',n ? leaf(n.name) : f?.task_limit ? leaf(taskName):rule(f),'nx-elide');
      title.title = n?.name || title.textContent;
      const picker = add(heading,'select');
      picker.setAttribute('aria-label',label+' RTL location');
      const path = add(panel,'div',null,'nx-file nx-elide');
      const code = add(panel,'div',null,'nx-lines');
      for (const {kind,loc} of sites)
        option(picker,kind+' · '+[loc.line,loc.column].filter(Boolean).join(':'),fmtSite(loc));
      if (drivers.length>1 && side==='dest') picker.selectedIndex = 1;
      if (state.sites?.[side]) picker.value = state.sites[side];
      function render() {
        const {loc} = sites[picker.selectedIndex] || sites[0];
        path.title = path.textContent = fmtSite(loc);
        renderExcerpt(code,loc);
      }
      picker.onchange = ()=>{
        (state.sites ||= {})[side] = picker.value;
        render();
      };
      render();
    }
  });
  rtlButton.id = 'nx-rtl-tab';
}
