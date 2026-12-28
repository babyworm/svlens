function operation(step) {
  if (step.op==='?:') return step.control ? 'MUX select' : 'MUX data';
  if (step.op==='if') return 'Condition';
  if (step.op==='index') return 'Index';
  const label = ({'&':'AND', '|':'OR', '^':'XOR', '~':'Invert', '!':'NOT',
    '&&':'Logical AND', '||':'Logical OR'})[step.op];
  if (label) return label+' ('+step.op+')';
  return step.op || (step.control ? 'Control' : 'Signal');
}

// Only expand the selected route. Positive IDs name steps, negative IDs
// concatenate two fragments in launch-to-capture order.
function pathSteps(id) {
  const steps = [], todo = id ? [id] : [];
  while (todo.length) {
    if (steps.length + todo.length > 2048) return null;
    const ref = todo.pop();
    if (ref < 0) {
      const i = (-ref-1)*2;
      todo.push(network.joins[i+1], network.joins[i]);
    } else steps.push(network.steps[ref-1]);
  }
  return steps;
}

// Only a directed register edge can supply an ordered route. A finding's
// context may name several parallel receivers, guards or unrelated signals.
function pathTab(state,tab,box) {
  const strip = $('path');
  strip.replaceChildren();
  strip.hidden = true;
  if (!cdc || state.node) return;
  let edge = state.edge;
  if (!edge && state.index != null) {
    const {a,b} = endpoints[state.index];
    if (!a || !b || a.ambiguous || b.ambiguous) return;
    const matches = findingLinks(state.index).filter(e=>e.a===a && e.b===b && !isReview(e));
    if (matches.length===1) edge = matches[0];
  }
  if (!edge || isReview(edge)) return;
  const {a,b} = edge;
  const path = pathSteps(edge.route);
  strip.hidden = false;
  strip.scrollLeft = 0;
  if (!path) {
    add(strip,'span','Path exceeds the display limit of 2,048 steps','nx-muted');
    return;
  }
  if (!path.length || path[path.length-1].name!==b.name) {
    const reason = edge.flags & 64 ? 'Partial trace · no ordered path recorded for this FF pair' :
      network.path_limited ? 'Path export limited · intermediate steps unavailable' :
      'No ordered path recorded for this FF pair';
    add(strip,'span',reason,'nx-muted');
    return;
  }

  const index = state.index ?? state.origin;
  const f = endpoints[index]?.a===a && endpoints[index]?.b===b ? findings[index] : clockFinding(edge);
  const partial = edge.flags & 64;
  const example = edge.mixed || (edge.flags & 8);
  const launch = a.writes?.length===1 ? {...a,...a.writes[0]} : a;
  const route = [launch,...path];
  const label = add(strip,'strong',partial ? 'Partial trace' : example ? 'Example path' : 'FF path');
  add(label,'small',edge.mixed ? 'Data + control' : edge.kind==='control' ? 'Control' : 'Data');
  label.title = 'Select a step to inspect the RTL and crossing evidence';
  const capture = path[path.length-1];
  const input = capture.op || capture.control ? operation(capture) : 'D input';
  const steps = route.map((step,i)=>{
    const endpoint = i===0 ? a : i===path.length ? b : null;
    if (i) add(strip,'span','→').setAttribute('aria-hidden','true');
    const btn = button(strip,null,()=>{
      if (root.classList.contains('nx-expanded')) $('expand').click();
      state.hop = i;
      pathButton.click();
    });
    btn.dataset.hopName = step.name;
    const role = endpoint ? (i ? 'Capture · '+input : 'Launch')+' · '+(endpoint.domain || '?') : operation(step);
    const caption = add(btn,'small',role);
    if (endpoint) caption.style.color = domainColor(endpoint.domain);
    const signal = endpoint ? leaf(step.name) : step.name.split('.').slice(1).slice(-2).join('.');
    add(btn,'code',shorten(signal || step.name,26));
    btn.title = [step.name,role,fmtSite(step)].filter(Boolean).join(' · ');
    return btn;
  });
  const pathButton = tab('Path',()=>{
    const i = state.hop ?? 1;
    const step = route[i];
    for (const [j,btn] of steps.entries()) btn.setAttribute('aria-current',String(i===j));
    steps[i].scrollIntoView({block:'nearest',inline:'nearest'});
    const grid = add(box,'div',null,'nx-hop-info');
    const info = add(grid,'div');
    const title = add(info,'div',null,'nx-line');
    const role = i===0 ? 'Launch FF' : i===path.length ? 'Capture FF' : operation(step);
    badge(title,role,'var(--accent)');
    add(title,'strong',step.name);
    if (i===path.length) add(info,'p',input+' · '+clockLabel(b.domain));
    if (i===0) add(info,'p',clockLabel(a.domain));
    if (f) {
      const summary = add(info,'p');
      badge(summary,level(f),color(f));
      summary.append(' '+[f.id,rule(f),f.relationship].filter(Boolean).join(' · '));
      if (f.rule?.startsWith('Ac_cdc') && f.sync_type)
        add(info,'p',f.sync_type==='none' ? 'No synchronizer identified' : 'Synchronization · '+f.sync_type);
      if (f.rationale) add(info,'p',f.rationale);
      if (f.hold_check?.reason) add(info,'p','Data-hold · '+f.hold_check.status+' · '+f.hold_check.reason);
    } else {
      add(info,'p',edgeKind(edge)+' · '+clockLabel(a.domain)+' → '+clockLabel(b.domain));
    }
    if (partial) add(info,'p','Input tracing is incomplete at the capture FF. Only a recorded branch is shown.');
    if (example) add(info,'p',edge.mixed ? 'This pair has both data and control dependencies. One route is shown.' :
      'Multiple branches reconverge. One route is shown.','nx-muted');
    if (f) crossingReview(info,f);
    const source = add(grid,'div',null,'nx-code');
    const location = fmtSite(step);
    const declaration = !i && launch===a && a.writes?.length>1;
    add(source,'div',(declaration ? 'Declaration · multiple writes · ' : '')+
      (location || 'No RTL location recorded'),'nx-file');
    if (rtl && step.file) renderExcerpt(add(source,'div',null,'nx-lines'),step);
    else if (step.file) add(source,'p','Run with --rtl-context to include source excerpts.','nx-muted');
  });
  pathButton.id = 'nx-path-tab';
}
