function operation(step) {
  if (step.indexed_read && !step.control && !step.op) return 'Indexed read ('+step.indexed_read.direction+')';
  if (step.possible && !step.control && !step.op) return 'Variable selection';
  if (step.op==='?:' && step.write_guard) return 'MUX true input';
  if (step.op==='?:') return step.control ? 'MUX select' : 'MUX data';
  if (step.op==='if') return 'Condition';
  if (step.op==='index') return 'Index';
  const label = ({'&':'AND', '|':'OR', '^':'XOR', '~':'Invert', '!':'NOT',
    '&&':'Logical AND', '||':'Logical OR'})[step.op];
  if (label) return label+' ('+step.op+')';
  return step.op || (step.control ? 'Control' : 'Signal');
}

// Only a direct, complete set of matching FF lanes can drive navigation.
// Window offsets on an intermediate operand are local to that operand.
function directWindows(edge, read) {
  const {a, b, route, bitMap:map} = edge;
  const width = read.elements * read.element_bits;
  const [left,right] = read.declared;
  if (!(route>0) || edge.fork || edge.flags & 64 || edge.mixed || map?.count!==read.offsets.length ||
      a.width!==(Math.abs(left-right)+1)*read.element_bits || b.width!==width ||
      network.steps[route-1].indexed_read!==read || network.steps[route-1].control) return;
  const lanes = [map.primary].concat(map.alternate || [], map.more || []);
  const byOffset = new Map();
  for (const [i,lane] of lanes.entries()) {
    if (lane.kind!=='aligned' || lane.dest[0]!==0 || lane.dest[1]!==width ||
        lane.source[1]-lane.source[0]!==width || (i>=2 && extraPath(edge,i-2)!==route)) return;
    byOffset.set(lane.source[0],lane);
  }
  if (byOffset.size===map.count && read.offsets.every(o=>byOffset.has(o))) return byOffset;
}

function indexedWindows(parent, read, edge, state) {
  const lanes = directWindows(edge,read);
  const panel = add(parent,'div',null,'nx-windows');
  const row = add(panel,'div',null,'nx-window-choices');
  add(row,'code','[index '+read.direction+' '+read.elements+']');
  const [left,right] = read.declared;
  const sign = left>=right ? 1 : -1;
  const windowAt = offset=>{
    const lo = right + sign * (offset / read.element_bits);
    const hi = lo + sign * (read.elements-1);
    const index = read.direction==='+:' ? Math.min(lo,hi) : Math.max(lo,hi);
    return {index, range:'['+hi+':'+lo+']', lane:lanes?.get(offset)};
  };
  const options = read.offsets.map(windowAt);
  function followWindow(w) {
    if (w.lane===state.routeBits) return;
    selectMapping(state,edge.bitMap,w.lane,true);
    $('details').querySelector('.nx-windows :is(select,[aria-pressed=true])')?.focus({preventScroll:true});
  }
  if (!lanes) add(row,'span','Operand preview','nx-muted');
  if (options.length<=4) {
    for (const w of options) {
      const text = w.index+' → '+w.range;
      if (!lanes) add(row,'code',text);
      else {
        const pick = button(row,text,()=>followWindow(w));
        pick.setAttribute('aria-pressed',String(state.routeBits===w.lane));
      }
    }
  } else {
    add(row,'span',number(options.length)+' candidate indices','nx-muted');
    const picker = add(row,'select');
    picker.setAttribute('aria-label','Candidate read index');
    for (const w of options) option(picker,String(w.index),String(w.index));
    const value = add(row,'code');
    value.setAttribute('role','status');
    if (lanes) picker.selectedIndex = options.findIndex(w=>w.lane===state.routeBits);
    const preview = ()=>{ value.textContent = '→ '+options[picker.selectedIndex].range; };
    picker.onchange = lanes ? ()=>followWindow(options[picker.selectedIndex]) : preview;
    preview();
  }
  if (read.review_arithmetic)
    add(panel,'div','Index arithmetic can add mux inputs. Check the mapped D pins.','nx-window-review');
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

// Look for a recorded control path into this receiver. The same mux
// name can occur on another receiver or on the data arm of a mixed edge.
function enablePath(receiver, signal) {
  // Bound inspection on high-fan-in memories. Leave the condition
  // visible when no complete path is found in the sample.
  let budget = 256;
  for (const edge of receiver.inputs) {
    if (isReview(edge) || edge.flags & 64 || !edge.route || !edge.bitMap) continue;
    const {primary, alternate, more} = edge.bitMap;
    for (let i=0; i<2+(more?.length || 0); i++) {
      const lane = i===0 ? primary : i===1 ? alternate || (edge.fork && primary) : more[i-2];
      if (lane?.kind!=='control') continue;
      if (!budget--) return;
      const steps = i<2 ? pathSteps(edge.route,i===1 && edge.fork) : pathSteps(extraPath(edge,i-2));
      const last = steps?.[steps.length-1];
      if (last?.name!==receiver.name || !last.control || last.op!=='if') continue;
      const hop = [edge.a,...steps].findIndex(s=>s.name===signal);
      if (hop>=0) return {edge,hop,branch:i===1 ? 1 : 0,mapping:i>=2 ? lane : null};
    }
  }
}

// The right bound of every declared dimension starts at offset zero.
// Keep FF offsets for split writers and selections spanning multiple words.
function rangeWidth(range,repeat) {
  return range[1]-range[0] - (repeat ? (repeat.count-1)*repeat.stride : 0);
}
function alignedLane(lane) {
  return lane?.kind==='aligned' || lane?.aligned || lane?.source_repeat?.aligned || lane?.repeat?.aligned;
}
function ffRange(node, range, repeat) {
  if (!range) return '';
  if (repeat) {
    // The stride can skip words. Decode the column with the declared
    // word width and show the selected rows in declaration order.
    const dim = node.dimensions?.[0];
    const depth = dim && Math.abs(dim[0]-dim[1])+1;
    const width = depth ? node.width/depth : repeat.stride;
    const lo = range[0]%width;
    let rows = '*';
    if (depth && repeat.count<depth) {
      const step = repeat.stride/width * (dim[0]>dim[1] ? -1 : 1);
      const last = dim[1] - Math.floor(range[0]/width)*Math.sign(step);
      const first = last-(repeat.count-1)*step;
      rows = Math.abs(step)===1 ? first+':'+last : repeat.count===2 ? first+','+last :
        [first,first+step,...(repeat.count>3 ? ['…'] : []),last].join(',');
    }
    const word = {...node,dimensions:[],width};
    return '['+rows+']'+ffRange(word,[lo,lo+rangeWidth(range,repeat)]);
  }
  const offsets = () => range[1]===range[0]+1 ? ' · FF offset '+range[0] :
    ' · FF offsets '+range[0]+'–'+(range[1]-1);
  const packed = node.element_packed || node.packed;
  if (!packed) return offsets();
  const index = ([left,right],n) => right + (left>=right ? n : -n);
  let [lo,hi] = range;
  let prefix = '', width = node.width;
  for (const dim of node.dimensions || []) {
    width /= Math.abs(dim[0]-dim[1])+1;
    const row = Math.floor(lo/width);
    if (Math.floor((hi-1)/width)!==row) return offsets();
    prefix += '['+index(dim,row)+']';
    lo -= row*width;
    hi -= row*width;
  }
  if (!packed.length) return prefix;
  return prefix+'['+(hi===lo+1 ? '' : index(packed,hi-1)+':')+index(packed,lo)+']';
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
  const {a,b,bitMap:map} = edge;
  const primary = pathSteps(edge.route);
  strip.hidden = false;
  strip.scrollLeft = 0;
  const reaches = steps => steps?.length && steps[steps.length-1]?.name===b.name;
  const ordered = reaches(primary);
  const extra = state.mapping && pathSteps(extraPath(edge,map?.more?.indexOf(state.mapping)));
  if (map && (map.count>1 || map.primary.source_repeat || map.primary.repeat || !ordered)) bitsTab(state,tab,box,edge,ordered);
  // The endpoint ranges survive even when a particular lane has no
  // saved RTL steps. Never pair it with another lane's example path.
  if (state.mapping && !reaches(extra)) {
    state.routeEdge = edge;
    state.routeKind = state.mapping.kind==='control' ? 'control' : 'data';
    state.routeBits = state.mapping;
    const label = add(strip,'strong',edge.flags & 64 ? 'Partial trace' : 'Bit mapping');
    add(label,'small',state.routeKind==='control' ? 'Control' : 'Data');
    add(strip,'code',leaf(a.name)+ffRange(a,state.mapping.source,state.mapping.source_repeat));
    add(strip,'span','→');
    add(strip,'code',leaf(b.name)+ffRange(b,state.mapping.dest,state.mapping.repeat));
    add(strip,'span',extra===null ? 'Path exceeds the display limit of 2,048 steps' :
      'No ordered RTL steps for this mapping');
    return;
  }
  if (!primary && !extra) {
    add(strip,'span','Path exceeds the display limit of 2,048 steps','nx-muted');
    return;
  }
  if (!ordered && !extra) {
    const reason = edge.flags & 64 ? 'Partial trace · no ordered path recorded for this FF pair' :
      network.path_limited ? 'Path export limited · intermediate steps unavailable' :
      'No ordered path recorded for this FF pair';
    add(strip,'span',[reason,traceReason(b)].filter(Boolean).join(' · '),'nx-muted');
    return;
  }

  const other = edge.fork ? pathSteps(edge.route,edge.fork) : map?.alternate && primary;
  const valid = ordered && reaches(other);
  const diff = valid ? primary.findIndex((step,i)=>step!==other[i]) : -1;
  function describe(steps, mapping) {
    const control = mapping ? mapping.kind==='control' : steps.some(s=>s.control);
    const ranges = [ffRange(a,mapping?.source,mapping?.source_repeat),ffRange(b,mapping?.dest,mapping?.repeat)];
    const possible = steps.some(s=>s.possible);
    const label = control ? 'Control dependency' : possible ? 'Possible dependency' :
      alignedLane(mapping) ? 'Lane mapping' : mapping?.kind==='broadcast' ? 'Bit replication' : 'Range dependency';
    return {steps, ranges, mapping, label, role:control ? 'Control' : 'Data'};
  }
  const choices = ordered ? [describe(primary,map?.primary)] : [];
  if (valid && (diff>=0 || map?.alternate)) choices.push(describe(other,map?.alternate || map?.primary));
  if (extra) choices.push(describe(extra,state.mapping));
  const selected = extra ? choices.length-1 : state.branch===1 && choices.length===2 ? 1 : 0;
  const {steps:path, ranges, role:branchRole, label:dependency} = choices[selected];
  // The graph is shared by every popup. Only this view changes its
  // highlighted wire when the user changes the displayed branch.
  state.routeEdge = edge;
  state.routeKind = branchRole.toLowerCase();
  state.routeBits = choices[selected].mapping;
  const index = state.index ?? state.origin;
  const f = endpoints[index]?.a===a && endpoints[index]?.b===b ? findings[index] : clockFinding(edge);
  const partial = edge.flags & 64;
  const multiple = choices.length>1 || edge.mixed || (edge.flags & 8) || map?.count>1;
  const retained = retainedMapping(edge);
  const example = multiple || retained;
  const launch = a.writes?.length===1 ? {...a,...a.writes[0]} : a;
  const route = [launch,...path];
  const label = add(strip,'strong',partial ? 'Partial trace' : example ? 'Example path' : 'FF path');
  add(label,'small',branchRole);
  label.title = retained ? 'Representative RTL path. This FF pair retains its bit mappings.' :
    traceReason(b) || 'Select a step to inspect the RTL and crossing evidence';
  if (choices.length>1) {
    const picker = add(strip,'select');
    picker.id = 'nx-route-select';
    if (!partial) label.className = 'nx-example';
    picker.title = label.title;
    picker.setAttribute('aria-label','Choose a recorded FF route');
    const names = choices.map(c=>diff<0 ? '' : leaf(c.steps[Math.min(diff,c.steps.length-1)].name));
    const lane = (range,node) => range ? range.replace(/^ · /,'') : leaf(node.name);
    for (const [i,choice] of choices.entries()) {
      const [src,dst] = choice.ranges;
      const hint = extra || (names[0]===names[1] && map?.alternate) ?
        lane(src,a)+' → '+lane(dst,b) : shorten(names[i],24);
      option(picker,(i+1)+' · '+choice.role+' · '+hint,i);
    }
    picker.selectedIndex = selected;
    picker.onchange = ()=>{
      saveView();
      state.mapping = null;
      state.branch = picker.selectedIndex;
      const length = choices[state.branch].steps.length;
      state.hop = diff<0 ? length : Math.min(diff+1,length);
      state.scroll = 0;
      if (root.classList.contains('nx-expanded')) $('expand').click();
      inspect(state);
      $('path-tab').click();
      drawGraph(state);
      $('route-select')?.focus({preventScroll:true});
    };
  }
  const capture = path[path.length-1];
  const input = capture.op || capture.control || capture.possible ? operation(capture) : 'D input';
  const steps = route.map((step,i)=>{
    const endpoint = i===0 ? a : i===path.length ? b : null;
    if (i) add(strip,'span','→').setAttribute('aria-hidden','true');
    const btn = button(strip,null,()=>{
      if (root.classList.contains('nx-expanded')) $('expand').click();
      state.hop = i;
      pathButton.click();
    });
    btn.dataset.hopName = step.name;
    const role = endpoint ? (i ? 'Capture · '+input : 'Launch')+' · ' : operation(step);
    const caption = add(btn,'small',role);
    if (endpoint) {
      caption.style.color = domainColor(endpoint.domain);
      const arrow = edgeArrow(endpoint.edge);
      if (arrow) {
        add(caption,'span',endpoint.edge+' ','nx-polarity');
        add(caption,'span',arrow+' ','nx-arrow').setAttribute('aria-hidden','true');
      }
      caption.append(endpoint.domain || '?');
    }
    const suffix = endpoint ? ranges[i ? 1 : 0] : '';
    const signal = endpoint ? leaf(step.name)+suffix : step.name.split('.').slice(1).slice(-2).join('.');
    add(btn,'code',shorten(signal || step.name,26));
    const timing = endpoint ? [endpoint.edge,endpoint.domain || '?'].filter(Boolean).join(' ') : '';
    btn.title = [step.name+suffix,role+timing,fmtSite(step)].filter(Boolean).join(' · ');
    if (endpoint?.edge) btn.setAttribute('aria-label',role+timing+' · '+step.name+suffix);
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
    if (ranges.some(Boolean)) {
      const evidence = add(info,'div',null,'nx-bit-map');
      add(evidence,'span',dependency);
      add(evidence,'code',leaf(a.name)+ranges[0]+' → '+leaf(b.name)+ranges[1]);
      if (step.possible && !step.indexed_read) add(evidence,'small','Selection may vary at this step.');
    }
    if (step.write_guard) {
      const {signal,value} = step.write_guard;
      const why = add(info,'div',null,'nx-bit-map nx-write-guard');
      add(why,'span','Write condition');
      add(why,'code',signal+' = '+value);
      add(why,'span',step.op==='?:' ? 'Selects the true input.' : 'Forces the OR output high.');
      const next = enablePath(b,signal);
      if (next) {
        const jump = button(why,'Follow enable',()=>{
          visit({...next,origin:index,pairOnly:state.pairOnly});
          $('path-tab')?.click();
          $('path').querySelector('[aria-current="true"]')?.focus();
        });
        jump.title = 'Inspect the control path from '+next.edge.a.name+' to '+b.name;
      }
    }
    if (i===path.length) add(info,'p',input+' · '+clockLabel(b.domain));
    if (i===0) add(info,'p',clockLabel(a.domain));
    if (multiple) {
      const note = edge.mixed ? 'Data and control reach this FF.' : map?.count>1 ?
        number(map.count)+' bit mappings recorded.' : 'Multiple branches reach this FF.';
      add(info,'p',note+(extra ? ' Showing the selected mapping.' :
        choices.length>1 ? ' Two examples available.' : ' One example shown.'),'nx-muted');
      if (map?.more) button(info,'Inspect all '+number(map.count)+' mappings',()=>$('bits-tab').click());
    }
    if (partial || retained) traceNote(info,b,'dest',edge);
    if (f) {
      const summary = add(info,'p');
      badge(summary,level(f),color(f));
      summary.append(' '+[example && 'FF pair',f.id,rule(f),f.relationship].filter(Boolean).join(' · '));
      if (f.rule?.startsWith('Ac_cdc') && f.sync_type && !f.hold_check?.path_exclusion)
        add(info,'p',f.sync_type==='none' ? 'No synchronizer identified' : 'Synchronization · '+f.sync_type);
      if (f.rationale) add(info,'p',f.rationale);
      if (f.hold_check?.reason) add(info,'p',holdLabel(f.hold_check)+' · '+f.hold_check.reason);
    } else {
      add(info,'p',edgeKind(edge)+' · '+clockLabel(a.domain)+' → '+clockLabel(b.domain));
    }
    if (f) crossingReview(info,f);
    const source = add(grid,'div',null,'nx-code');
    const location = fmtSite(step);
    const declaration = !i && launch===a && a.writes?.length>1;
    add(source,'div',(declaration ? 'Declaration · multiple writes · ' : '')+
      (location || 'No RTL location recorded'),'nx-file');
    if (step.indexed_read) indexedWindows(source,step.indexed_read,edge,state);
    if (rtl && step.file) renderExcerpt(add(source,'div',null,'nx-lines'),step);
    else if (step.file) add(source,'p','Run with --rtl-context to include source excerpts.','nx-muted');
  });
  pathButton.id = 'nx-path-tab';
}
