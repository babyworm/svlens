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
function pathSteps(id, fork) {
  const steps = [], todo = id ? [id] : [];
  while (todo.length) {
    if (steps.length + todo.length > 2048) return null;
    let ref = todo.pop();
    // Replace only the recorded prefix, retaining its downstream suffix.
    if (ref === fork?.prefix) {
      ref = fork.replacement;
      fork = null;
    }
    if (ref < 0) {
      const i = (-ref-1)*2;
      todo.push(network.joins[i+1], network.joins[i]);
    } else steps.push(network.steps[ref-1]);
  }
  return fork ? [] : steps;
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
  const primary = pathSteps(edge.route);
  strip.hidden = false;
  strip.scrollLeft = 0;
  if (!primary) {
    add(strip,'span','Path exceeds the display limit of 2,048 steps','nx-muted');
    return;
  }
  if (!primary.length || primary[primary.length-1].name!==b.name) {
    const reason = edge.flags & 64 ? 'Partial trace · no ordered path recorded for this FF pair' :
      network.path_limited ? 'Path export limited · intermediate steps unavailable' :
      'No ordered path recorded for this FF pair';
    add(strip,'span',reason,'nx-muted');
    return;
  }

  const other = edge.fork && pathSteps(edge.route,edge.fork);
  const diff = other?.length && other[other.length-1].name===b.name ?
    primary.findIndex((step,i)=>step!==other[i]) : -1;
  const choices = diff>=0 ? [primary,other] : [primary];
  const path = choices[state.branch] || primary;
  const roleOf = steps => steps.some(s=>s.control) ? 'Control' : 'Data';
  // The graph is shared by every popup. Only this view changes its
  // highlighted wire when the user changes the displayed branch.
  state.routeEdge = edge;
  state.routeKind = roleOf(path).toLowerCase();
  const index = state.index ?? state.origin;
  const f = endpoints[index]?.a===a && endpoints[index]?.b===b ? findings[index] : clockFinding(edge);
  const partial = edge.flags & 64;
  const example = choices.length>1 || edge.mixed || (edge.flags & 8);
  const launch = a.writes?.length===1 ? {...a,...a.writes[0]} : a;
  const route = [launch,...path];
  const label = add(strip,'strong',partial ? 'Partial trace' : example ? 'Example path' : 'FF path');
  add(label,'small',roleOf(path));
  label.title = 'Select a step to inspect the RTL and crossing evidence';
  if (choices.length>1) {
    const picker = add(strip,'select');
    picker.id = 'nx-route-select';
    picker.setAttribute('aria-label','Choose a recorded FF route');
    for (const [i,steps] of choices.entries()) {
      const step = steps[Math.min(diff,steps.length-1)];
      option(picker,(i+1)+' · '+roleOf(steps)+' · '+shorten(leaf(step.name),24),i);
    }
    picker.selectedIndex = choices.indexOf(path);
    picker.onchange = ()=>{
      saveView();
      state.branch = picker.selectedIndex;
      state.hop = Math.min(diff+1,choices[state.branch].length);
      state.scroll = 0;
      if (root.classList.contains('nx-expanded')) $('expand').click();
      inspect(state);
      $('path-tab').click();
      drawGraph(state);
      $('route-select').focus({preventScroll:true});
    };
  }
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
    if (example) {
      const note = edge.mixed ? 'Data and control reach this FF.' : 'Multiple branches reach this FF.';
      add(info,'p',note+(choices.length>1 ? ' Two example routes are available.' : ' One route is shown.'),'nx-muted');
    }
    if (partial) add(info,'p','Input tracing is incomplete at the capture FF.');
    if (f) {
      const summary = add(info,'p');
      badge(summary,level(f),color(f));
      summary.append(' '+[example && 'FF pair',f.id,rule(f),f.relationship].filter(Boolean).join(' · '));
      if (f.rule?.startsWith('Ac_cdc') && f.sync_type)
        add(info,'p',f.sync_type==='none' ? 'No synchronizer identified' : 'Synchronization · '+f.sync_type);
      if (f.rationale) add(info,'p',f.rationale);
      if (f.hold_check?.reason) add(info,'p','Data-hold · '+f.hold_check.status+' · '+f.hold_check.reason);
    } else {
      add(info,'p',edgeKind(edge)+' · '+clockLabel(a.domain)+' → '+clockLabel(b.domain));
    }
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
