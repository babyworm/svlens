function add(parent, type, value, style) {
  const el = document.createElement(type);
  if (style) el.className = style;
  if (value != null) el.textContent = value;
  parent.append(el);
  return el;
}
function button(parent, text, fn) {
  const b = add(parent,'button',text);
  b.onclick = fn;
  return b;
}
function badge(parent, text, tint) {
  const tag = add(parent,'span',text,'nx-tag');
  tag.style.color = tint;
  return tag;
}
function jump(parent, n, text, via) {
  const b = button(parent,text || n.name,()=>follow(n,via));
  b.dataset.follow = n.name;
  b.title = 'Trace ' + n.name;
  return b;
}
function traceReason(n) {
  return (n.trace_issues || []).map(issue=>{
    if (issue.kind==='feedback') return 'possible combinational feedback';
    if (issue.kind==='origin_limit') return 'bit-route limit of '+number(issue.limit);
    if (issue.kind==='traversal_limit') return 'signal expansion limit of '+number(issue.limit);
    if (issue.kind==='storage_row_limit') return 'memory row limit of '+number(issue.limit);
    if (issue.kind==='storage_iteration_limit') return 'memory write iteration limit of '+number(issue.limit);
    if (issue.kind==='storage_binding_limit') return 'memory index binding limit of '+number(issue.limit);
    if (issue.kind==='storage_projection_limit') return 'memory write projection limit of '+number(issue.limit);
    return issue.kind;
  }).join(' · ');
}
function retainedMapping(edge) {
  return edge?.bitMap && !(edge.flags & 64) && edge.b.trace_issues?.length;
}
function traceNote(parent,n,side,edge) {
  const reason = traceReason(n);
  const prefix = retainedMapping(edge) ? 'Bit mappings retained for this FF pair. Receiver input tracing' : 'Input tracing';
  add(parent,'p',prefix+' is incomplete'+(reason ? ' ('+reason+')' : '')+'.');
  reference(parent,'Trace stopped at',n.trace_site,side);
}
function describe(parent, n, title, loc, writes, edge) {
  if (!n) return;
  const heading = add(parent,'div','', 'nx-line');
  badge(heading,title,domainColor(groupKey(n)));
  const words = n.dimensions?.reduce((total,[l,r])=>total*(Math.abs(l-r)+1),1);
  const layout = words && words+' word'+(words===1 ? '' : 's')+' × '+nodeWidth({width:n.width/words});
  add(heading,'span',[nodeKind(n),nodeWidth(n),layout].filter(Boolean).join(' · '),'nx-muted');
  jump(parent,n);
  if (cdc) {
    const clock = add(parent,'p',[clockLabel(n.domain),n.edge].filter(Boolean).join(' · '));
    clock.style.color = domainColor(n.domain);
    if (n.clock && n.clock !== n.domain) add(parent,'code','Clock  ' + n.clock);
    if (n.reset) add(parent,'p','Reset  ' + [n.reset,n.reset_async?'async':'sync',n.reset_polarity].join(' · '),'nx-muted');
  }
  if (n.ambiguous) add(parent,'p','Multiple FFs share this name. Select a specific FF in Signals.');
  if (n.dependency_unknown)
    add(parent,'p','Input dependencies unknown. Check the module RTL and the --depth setting used for analysis.');
  const side = title==='Destination' ? 'dest' : 'source';
  if (cdc && n.trace_issues && title!=='Source') traceNote(parent,n,side,edge);
  const where = loc?.file ? loc : n.binding;
  reference(parent,cdc?'RTL':'Binding',where,side);
  reference(parent,'Instance',n.instance_site,side);
  if (fmtSite(n) !== fmtSite(where)) reference(parent,'Declaration',n,side);
  writes ||= n.writes;
  if (writes?.length) {
    add(parent,'div','Possible writes, including reset','nx-muted');
    for (const s of writes) reference(parent,'',s,side);
  }
}
function pages(container, values, render, first = 40, remember) {
  let shown = 0;
  const more = button(container,'',() => append());
  function append() {
    more.remove();
    const end = shown ? shown+40 : first;
    for (const item of values.slice(shown,end)) render(item);
    shown = end;
    remember?.(shown);
    if (shown < values.length) {
      more.textContent = 'More (' + number(values.length - shown) + ')';
      container.append(more);
    }
  }
  append();
}
function arrivalView(box, a, state) {
  const panel = add(box,'div',null,'nx-arrival');
  const main = add(panel,'div'), inputs = add(panel,'div');
  const link = (parent,name,text) => {
    const n = names.get(name);
    if (n && !n.ambiguous) jump(parent,n,text);
    else add(parent,'p',text);
  };
  add(main,'h3','Boolean pulse · data-hold unproven');
  link(inputs,a.trigger,'Trigger ↑ · '+a.trigger);
  const fixed = a.fixed_inputs.find(pin=>pin.signal===a.source_bit);
  if (fixed) link(inputs,fixed.signal,'Condition · '+fixed.signal+'='+fixed.value);
  link(inputs,a.dest_bit,'Receiver · '+a.dest_bit);
  const others = a.fixed_inputs.filter(pin=>pin!==fixed);
  if (others.length) {
    add(inputs,'strong','Other fixed inputs');
    for (const pin of others) link(inputs,pin.signal,pin.signal+'='+pin.value);
  }
  const grid = add(main,'div',null,'nx-pulse-grid');
  grid.style.setProperty('--steps',a.d.length);
  const labels = add(grid,'div',null,'nx-pulse-order');
  add(labels,'span','Rise order');
  const buttons = ['Start',...a.order.map(pin=>'@'+pin+' ↑')].map((title,i)=>{
    const b = button(labels,title,()=>show(i));
    b.dataset.arrival = i;
    return b;
  });
  const rows = [];
  function row(label,values) {
    const line = add(grid,'div',null,'nx-pulse-row');
    add(line,'span',label);
    rows.push([...values].map(value=>add(line,'span',value,'nx-level')));
  }
  row('Receiver D',a.d);
  if (fixed) row('Flip '+fixed.signal,a.flipped_d);
  const status = add(main,'output');
  status.setAttribute('aria-live','polite');
  add(main,'code',a.expression);
  add(main,'p','Each @ marks a load of the trigger. Check the synthesized fanout, delays and sampling time.');
  function show(step) {
    state.arrivalStep = step;
    buttons.forEach((b,i)=>{
      b.setAttribute('aria-pressed',String(step===i));
      for (const cells of rows) cells[i].classList.toggle('nx-sample',step===i);
    });
    const values = a.order.map((_,i)=>'@'+(i+1)+'='+Number(a.order.indexOf(i+1)<step));
    status.textContent = values.join('   ')+'   ·   D='+a.d[step];
  }
  show(state.arrivalStep ?? [...a.d].findIndex(value=>value!==a.d[0]));
}

// One-based indices refer to this replay only. A periodic recheck can
// reach a different bit or a different capture from the free-clock trace.
function captureWindow(box, data, parent) {
  const w = data.capture_window, steps = data.trace;
  const bar = add(box,'div',null,'nx-window');
  const controls = new Map();
  function marker(step, label, kind) {
    if (!step) { add(bar,'span',label,'nx-muted'); return; }
    const b = button(bar,'',()=>show(step,true));
    b.dataset.step = step;
    b.className = kind;
    add(b,'strong',step);
    add(b,'span',label);
    controls.set(b,step);
  }
  marker(w.previous_clock_step,(w.previous_clock_step?'Previous ':'No earlier ')+w.dest_clock+' edge','nx-prior');
  marker(w.change_step,w.source_bit+(w.change_step?' changes':' · change unresolved'),'nx-change');
  const action = w.control_only ? ' uses '+w.source_bit+' as control' :
    w.role==='copy' ? ' samples data' : ' depends on input';
  marker(w.capture_step,(w.receiver_bit || 'Receiver')+action,'nx-capture');
  const pageSize = 40;
  const paging = steps.length>pageSize && add(box,'div',null,'nx-window-pages');
  const list = add(box,'ol',null,'nx-trace nx-replay');
  if (data.vcd) add(box,'code','VCD · '+data.vcd,'nx-wave');
  function show(step, focus) {
    // Anchor pages at the capture so adjacent steps stay together there.
    const end = steps.length - Math.floor((steps.length-step)/pageSize)*pageSize;
    const start = Math.max(1,end-pageSize+1);
    if (paging) {
      paging.replaceChildren();
      button(paging,'Earlier',()=>show(Math.max(1,start-1),true)).disabled = start===1;
      add(paging,'span',start+'–'+end+' of '+steps.length);
      button(paging,'Later',()=>show(Math.min(steps.length,end+1),true)).disabled = end===steps.length;
    }
    list.start = start;
    list.replaceChildren();
    for (let n=start;n<=end;n++) {
      const li = add(list,'li',steps[n-1]);
      const tick = parent?.get(n);
      if (tick) add(li,'div',tick,'nx-parent-tick');
      if (n===step) {
        li.setAttribute('aria-current','step');
        li.tabIndex = -1;
      }
    }
    for (const [b,n] of controls) b.setAttribute('aria-pressed',String(n===step));
    const item = list.children[step-start];
    if (focus) item.focus({preventScroll:true});
    // Start on a full line, even with wrapped signal names.
    list.style.paddingBottom = '0';
    const max = list.scrollHeight-list.clientHeight;
    const top = Math.min(max,item.offsetTop - (list.clientHeight-item.offsetHeight)/2);
    const first = Array.from(list.children).find(li=>li.offsetTop>=top) || item;
    list.style.paddingBottom = Math.max(0,first.offsetTop-max)+'px';
    list.scrollTop = first.offsetTop;
  }
  show(w.change_step || w.capture_step,false);
}
function findingButton(container, i) {
  const f = findings[i];
  const text = [f.id || level(f), rule(f), destName(f) || f.port].filter(Boolean).join(' · ');
  button(container,text,()=>visit({index:i})).style.color = color(f);
}
// For a crossing with a synchronizer, the clock relationship alone
// does not explain a warning such as a glitch before the first stage.
function crossingReview(info, f) {
  const read = f.stage_read;
  if (read) {
    const first = names.get(f.dest), reader = names.get(read.reader);
    if (first && reader && !first.ambiguous && !reader.ambiguous) {
      const pin = (ff,bit) => leaf(ff.name) + (ffRange(ff,[bit,bit+1]) || ' · offset '+bit);
      const links = first.outputs.filter(e=>e.b===reader && !isReview(e));
      const source = pin(first,read.first_offset);
      const target = pin(reader,read.reader_offset);
      const label = read.kind==='shared' ?
        'Shared D input · '+source+' / '+pin(first,read.other_first_offset)+' → '+target :
        'Second-stage copy · '+source+' → '+target;
      jump(info,reader,label);
      if (read.other_reader_offset!=null)
        jump(info,reader,'Additional use · '+source+' → '+pin(reader,read.other_reader_offset));
      if (links.length===1)
        button(info,'Inspect link · '+leaf(first.name)+' → '+leaf(reader.name),
          ()=>visit({edge:links[0]}));
    }
  }
  if (f.rule?.startsWith('Ac_cdc') && ['VIOLATION','CAUTION'].includes(f.category) &&
      f.recommendation && f.recommendation!==f.rationale && f.recommendation!==f.hold_check?.reason)
    add(info,'p',f.recommendation);
}
function edgeList(state,panel,edges,side,other,render) {
  const rows = document.createElement('div');
  const saved = (state[side] ||= {query:'', limit:40});
  function neighbours(edges) {
    rows.replaceChildren();
    pages(rows,edges,e=>render(rows,e),saved.limit,count=>saved.limit=count);
  }
  if (edges.length > 10) {
    const filter = add(panel,'input');
    filter.type = 'search';
    filter.value = saved.query;
    filter.placeholder = 'Filter ' + side.toLowerCase();
    filter.setAttribute('aria-label',filter.placeholder);
    function apply() {
      const q = filter.value.trim().toLowerCase();
      neighbours(edges.filter(e => other(e).name.toLowerCase().includes(q)));
      if (!rows.children.length) add(rows,'p','No matches','nx-muted');
    }
    filter.oninput = () => {
      saved.query = filter.value;
      saved.limit = 40;
      apply();
    };
    apply();
  } else {
    neighbours(edges);
  }
  panel.append(rows);
}
function inspect(state) {
  const box = $('details'), tabs = $('evidence-tabs');
  tabs.replaceChildren();
  function tab(name,fn) {
    const ordinal = tabs.childElementCount;
    const b = button(tabs,name,() => {
      state.tab = ordinal;
      for (const t of tabs.children) t.setAttribute('aria-pressed',String(b===t));
      box.replaceChildren();
      fn();
      box.scrollTop = 0;
    });
    return b;
  }
  function columns() {
    const grid = add(box,'div',null,'nx-columns');
    return [add(grid,'div'),add(grid,'div'),add(grid,'div')];
  }
  if (state.node) {
    const n = state.node;
    tab('Signal', () => {
      const [info,ins,outs] = columns();
      describe(info,n,'Selected');
      for (const [panel,edges,side] of [[ins,n.inputs,'Fan-in'],[outs,n.outputs,'Fan-out']]) {
        const unknown = panel===ins && n.dependency_unknown;
        add(panel,'h3',side + ' · ' + (unknown && !edges.length ? 'Unknown' : number(edges.length)));
        if (!edges.length) {
          add(panel,'p',unknown ? 'Changing the view depth cannot recover missing routes.' : 'No recorded links','nx-muted');
          continue;
        }
        const other = e => panel === ins ? e.a : e.b;
        edgeList(state,panel,edges,side,other,(rows,e)=>{
          const target = other(e);
          const item = jump(rows,target,null,e);
          const offsets = [bits(e.raw?.source_bits),bits(e.raw?.dest_bits)].filter(Boolean).join(' → ');
          add(item,'div',[edgeKind(e), offsets, target.domain].filter(Boolean).join(' · '),'nx-muted');
        });
      }
    });
    if (n.rows?.length) tab('Findings · '+n.rows.length,()=>pages(box,n.rows,i=>findingButton(box,i)));
  } else if (state.edge) {
    const e = state.edge;
    tab('Link', () => {
      const [info,a,b] = columns();
      add(info,'h3',edgeKind(e));
      if (isReview(e)) add(info,'p','Reported relationship. This connector does not establish a direct wire.');
      if (e.kind==='dependency') add(info,'p','This output may depend on the input through logic, control or state.');
      if (e.flags & 2) add(info,'p','Combinational logic between registers');
      if (e.flags & 4) add(info,'p','Multiplexer select');
      if (e.flags & 8) add(info,'p','Reconvergent path');
      if (e.raw?.status) add(info,'p',[e.raw.status,e.raw.kind].join(' · '));
      if (e.raw?.route_count) add(info,'p',number(e.raw.route_count)+' bit mappings');
      if (isSelector(e)) {
        pages(info,e.raw.selector_bits,group=>{
          const source = group.source_bit == null ? 'Input' : 'Bit ' + group.source_bit;
          add(info,'p',source+' can affect '+group.dest_bits.map(bits).join(', '));
        });
        add(info,'div','Check the guard or mux in RTL.','nx-muted');
      } else if (approximate(e)) add(info,'p','Possible dependency only. Verify the index and selected bits in RTL.');
      if (e.raw?.source_bits || e.raw?.dest_bits)
        add(info,'p','Bit offsets  ' + (bits(e.raw.source_bits)||'?')+' → '+(bits(e.raw.dest_bits)||'?'));
      if (e.raw?.narrowing) add(info,'p','Narrowing at '+e.raw.narrowing.net+' · '+e.raw.narrowing.width+' bits');
      if (state.origin != null) findingButton(info,state.origin);
      else for (const i of (e.a.rows || []).filter(i=>endpoints[i].b===e.b).slice(0,10)) findingButton(info,i);
      describe(a,e.a,'Source');
      describe(b,e.b,'Destination',null,null,e);
    });
  } else if (state.index != null) {
    const i = state.index, f = findings[i], {a,b} = endpoints[i];
    const hold = f.hold_check;
    const transfer = cdc && f.blocking_read;
    const write = transfer && site(transfer,'write'), read = transfer && site(transfer,'read');
    let compare;
    const check = hold || f.delivery_check || f.progress_check || f.return_check || f.ready_check || f.accept_check;
    tab('Finding', () => {
      const [info,source,dest] = columns();
      const title = add(info,'div',null,'nx-line');
      badge(title,level(f),color(f));
      add(title,'strong',rule(f));
      if (check) {
        const verdict = hold ? holdLabel(hold) : (check.name || rule(f)) + ' · ' + check.status;
        add(info,'p',verdict + (hold?.periodic ? '  /  periodic ' + hold.periodic.status : ''));
      }
      if (cdc && f.capture_selector && b && !b.ambiguous) {
        const selector = names.get(f.capture_selector.signal);
        if (selector && !selector.ambiguous) {
          const controls = selector.outputs.filter(e=>e.b===b && !isReview(e));
          if (controls.length===1) {
            const link = button(info,'Inspect selector · '+leaf(selector.name)+' → '+leaf(b.name),
              ()=>visit({edge:controls[0]}));
            link.className = 'nx-inspect';
            link.title = selector.name+' → '+b.name;
          } else {
            jump(info,selector,'Trace selector · '+leaf(selector.name));
          }
        }
      }
      if (compare)
        button(info,'Compare write and read · '+leaf(transfer.signal),()=>compare.click()).className = 'nx-inspect';
      else if (transfer)
        for (const [label,loc] of [['Blocking write',write],['Same-edge read',read]])
          if (fmtSite(loc)) add(info,'p',label+' · '+fmtSite(loc),'nx-muted');
      if (f.rationale) add(info,'p',f.rationale);
      if (f.task_limit) {
        add(source,'h3','Task');
        add(source,'code',f.source);
        reference(source,'Task call',site(f,'source'));
        reference(source,taskStopLabel(f),site(f,'dest'),'dest');
        if (f.task_context) reference(source,taskCauseLabel(f),f.task_context,'dest');
        add(dest,'h3','Review');
        add(dest,'p',f.recommendation);
        return;
      }
      if (warning(f)) add(info,'p',hold.status==='unproven'?'Review required · data-hold is unresolved':
        'Review required · counterexample retained');
      const detail = (hold?.path_exclusion && f.recommendation) || check?.reason || f.detail || (!f.rationale && f.recommendation);
      if (detail && detail!==f.rationale) add(info,'p',detail);
      if (f.declaration) add(info,'p','Declared by '+f.declaration.id+' · '+f.declaration.reason);
      if (f.rule==='Setup_trace' && f.recommendation) add(info,'p',f.recommendation);
      else if (f.sync_type && !hold?.path_exclusion) add(info,'p','Synchronization · '+ f.sync_type + (f.sync_stages ? ' ('+f.sync_stages+' stages)' : ''),'nx-muted');
      if (f.stage_read || detail!==f.recommendation) crossingReview(info,f);
      if (!cdc && f.file) reference(info,'Reported at',f);
      describe(source,a,b?'Source':'Signal',site(f,'source'),f.source_writes);
      if (f.undriven_bits?.length)
        add(source,'p','Undriven offsets ' + f.undriven_bits.map(bits).join(', '));
      if (f.type==='DANGLING_OUTPUT' && a) {
        add(dest,'h3','Parent connection');
        if (f.open_port) reference(dest,openPortLabel(f.open_port),f.open_port);
        else add(dest,'p','The parent has no recorded binding for this port.');
        add(dest,'p','Check the instance port list. Internal consumers can still read the signal.','nx-muted');
      } else if (f.rule==='Setup_trace' && f.path?.length) {
        describe(source,b,'Destination');
        add(dest,'h3','Incomplete inputs and outputs · '+number(f.path.length));
        pages(dest,f.path,name=>names.get(name) ? jump(dest,names.get(name)) : add(dest,'p',name));
      } else if (f.rule==='Port_input' && f.path?.length) {
        add(dest,'h3','First receivers · ' + f.path.length);
        pages(dest,f.path,name=>jump(dest,resolve(name)));
      } else if (f.driver_sites?.length) {
        add(dest,'h3','Overlapping drivers');
        pages(dest,f.driver_sites,s=>reference(dest,[s.port,bits(s)].filter(Boolean).join(' · '),s,
          s===f.driver_sites[0] ? 'source' : 'dest'));
      } else if (f.undriven_origins?.length) {
        add(dest,'h3','Undriven origins');
        pages(dest,f.undriven_origins,s=>jump(dest,resolve(s.signal),s.signal+' '+s.bits.map(bits).join(', ')));
      } else {
        describe(dest,b,'Destination',site(f,'dest'),f.dest_writes,state.routeEdge);
        if (f.related_paths?.length) pages(dest,f.related_paths,s=>jump(dest,resolve(s.dest)));
      }
    });
    if (rtl && write?.file && write.line && read?.file && read.line) {
      compare = tab('Same edge',()=>{
        const panels = add(box,'div',null,'nx-rtl');
        for (const [label,name,loc] of [['Blocking write',transfer.signal,write],['Same-edge read',f.dest,read]]) {
          const panel = add(panels,'div',null,'nx-code');
          const heading = add(panel,'div',null,'nx-line');
          badge(heading,label,domainColor(f.dest_domain));
          add(heading,'strong',leaf(name),'nx-elide').title = name;
          add(panel,'div',fmtSite(loc),'nx-file nx-elide').title = fmtSite(loc);
          renderExcerpt(add(panel,'div',null,'nx-lines'),loc);
        }
      });
      compare.id = 'nx-same-edge-tab';
    }
    const clockLink = (name,text) => {
      const ff = names.get(name);
      if (ff && !ff.ambiguous) jump(box,ff,'Inspect FF · '+text);
      else add(box,'p',text);
    };
    const divider = hold?.divider_replay && window.dividerTiming(hold.divider_replay);
    const dividerLinks = () => {
      clockLink(hold.divider_replay.generated_clock,divider.driver);
      if (divider.release) clockLink(hold.divider_replay.release.register,divider.release);
    };
    tab('Evidence',()=>{
      if (divider) {
        add(box,'strong','Divider replay');
        dividerLinks();
        add(box,'p',divider.summary);
      }
      const search = (attempt,limits,replay) => {
        if (!cdc || !attempt) return;
        const info = window.holdLimits(attempt,false);
        if (!info.length) return;
        const stop = attempt.clock_replay;
        add(box,'strong',stop ? replay : limits); add(box,'p',info.join(' '));
        if (stop) for (const {name,text} of window.replayClocks(stop)) clockLink(name,text);
      };
      search(hold,'Search limits','Clock replay');
      search(hold?.periodic,'Periodic search limits','Periodic clock replay');
      const fields = [['Reason',f.rationale || f.detail],['Review',f.recommendation],['Relationship',f.relationship],
        ['Capture conditions',f.capture_conditions?.join(', ')],['Reported context',f.path?.join(' · ')],
        ['Timing review',f.timing_review?.join(' · ')],['Assumptions',check?.assumptions?.join(' ')],
        ['Waiver',f.waiver?.reason],['VCD',hold?.vcd]];
      for (const [label,value] of fields) if (value) {
        add(box,'strong',label); add(box,'p',value);
      }
      for (const [key,mode] of Object.entries(check?.failure_modes || {})) {
        const order = mode.status !== 'violated' ? '' : mode.can_be_first === true ? 'can occur first' :
          mode.can_be_first === false ? 'requires prior acceptance failure' : 'dependency unresolved';
        add(box,'p',[key,mode.status,order,mode.reason].filter(Boolean).join(' · '));
      }
    });
    function clockTab(title,stop) {
      if (!stop?.driver_inputs?.length) return;
      tab(title,()=>{
        if (stop.driver_inputs_incomplete)
          add(box,'p','Partial input list. Inspect the driver RTL for other dependencies.','nx-muted');
        const grid = add(box,'div',null,'nx-columns nx-clock-inputs');
        const clocks = add(grid,'div'), pins = add(grid,'div');
        add(clocks,'h3','Clock path');
        add(pins,'h3','Driver inputs');
        if (stop.driver_register) {
          const ff = names.get(stop.driver_register);
          if (ff && !ff.ambiguous) jump(clocks,ff,'Driver · '+stop.driver_register);
          else add(clocks,'p','Driver · '+stop.driver_register);
        }
        for (const row of window.driverInputs(stop)) {
          const panel = row.isClock ? clocks : pins;
          const label = row.label+' · '+row.text;
          const ff = names.get(row.name);
          if (ff && !ff.ambiguous) jump(panel,ff,label);
          else add(panel,'p',label);
          if (row.signals.length>1) {
            const bits = add(panel,'details',null,'nx-muted');
            add(bits,'summary','Show bits');
            for (const signal of row.signals) add(bits,'div',signal);
          }
        }
        if (pins.childElementCount===1) add(pins,'p','No additional input pins were listed.','nx-muted');
      });
    }
    if (hold?.arrival_probe) tab('Arrivals',()=>arrivalView(box,hold.arrival_probe,state));
    clockTab('Clocks',hold?.clock_replay);
    clockTab('Periodic clocks',hold?.periodic?.clock_replay);
    function trace(label, data) {
      if (!data?.trace?.length) return;
      tab(label + ' · ' + data.trace.length,()=>{
        add(box,'p',data.reason || data.failure);
        const parent = data===hold && divider ? divider.steps : null;
        if (parent) dividerLinks();
        if (data.capture_window) return captureWindow(box,data,parent);
        const list = add(box,'ol','','nx-trace');
        let index = 0;
        pages(list,data.trace,step=>{
          if (typeof step === 'string') {
            const li = add(list,'li',step);
            const tick = parent?.get(++index);
            if (tick) add(li,'div',tick,'nx-parent-tick');
            return;
          }
          const item = add(list,'li');
          const clock = step.edge === 'S' ? check.source_clock : check.dest_clock;
          const edge = ({S:'Source edge',D:'Destination edge'})[step.edge] || step.edge;
          add(item,'strong',[edge,clock].filter(Boolean).join(' · '));
          const values = Object.entries(step).filter(([k])=>k!=='inputs' && k!=='edge');
          add(item,'div',values.map(([key,v])=>key+'='+String(v)).join('  '));
          if (step.inputs) add(item,'div',Object.entries(step.inputs).map(([k,v])=>k+'='+v).join('  '),'nx-muted');
        });
      });
    }
    trace('Events',check);
    trace('Periodic',hold?.periodic);
    for (const [key,mode] of Object.entries(check?.failure_modes || {})) trace(key,mode);
    tab('JSON',()=> {
      const pre = add(box,'pre',JSON.stringify(f,null,2));
      pre.style.whiteSpace = 'pre-wrap';
    });
  } else {
    box.replaceChildren();
    add(box,'p','No finding selected. Search Signals to follow an available connection.');
  }
  pathTab(state,tab,box);
  rtlTab(state,tab,box);
  const receiver = state.node || state.edge?.b || endpoints[state.index]?.b;
  if (cdc && receiver?.trace_issues?.length && !receiver.ambiguous) {
    const partial = receiver.inputs.filter(e=>(e.flags & 64) && !isReview(e));
    if (partial.length) tab('Partial inputs · '+number(partial.length),()=>{
      const grid = add(box,'div',null,'nx-hop-info');
      const info = add(grid,'div'), list = add(grid,'div');
      add(info,'h3',receiver.name);
      add(info,'p','Capture · '+clockLabel(receiver.domain));
      traceNote(info,receiver,state.node ? 'source' : 'dest');
      add(list,'h3','Inspect a launch FF with incomplete tracing');
      edgeList(state,list,partial,'Partial inputs',e=>e.a,(rows,e)=>{
        const item = button(rows,e.a.name,()=>visit({edge:e}));
        const count = e.bitMap?.count;
        const mappings = count ? number(count)+(count===1 ? ' mapping' : ' mappings') : 'No bit mapping recorded';
        add(item,'div',[edgeKind(e),clockLabel(e.a.domain),mappings].join(' · '),'nx-muted');
      });
    });
  }
  (tabs.children[state.tab] || tabs.firstChild)?.click();
  box.scrollTop = state.scroll || 0;
}

const root = document.getElementById('nx');
const child = initial !== undefined;
let overview = !child && root.dataset.start === 'results';
const history = [];
let cursor = -1, signals = !findings.length, page = 0, matches = [];
const pageSize = 60;
function current() { return history[cursor] || {}; }
function follow(node, via) {
  const prev = current().node;
  if (prev && !via && prev!==node) {
    // A clicked node may be several rings away or have parallel mappings.
    // Only an unambiguous single dependency can extend this walk.
    const links = prev.inputs.filter(e=>e.a===node).concat(prev.outputs.filter(e=>e.b===node));
    if (links.length===1) via = links[0];
  }
  visit({node,via});
}
function drawTrail() {
  const home = $('origin'), steps = $('steps'), entry = current();
  const anchor = entry.anchor;
  home.hidden = anchor == null || anchor === entry.index;
  if (!home.hidden) {
    const f = findings[anchor];
    home.textContent = '↩ ' + (f.id || rule(f));
    home.title = 'Return to ' + [f.id,rule(f),sourceName(f),destName(f)].filter(Boolean).join(' · ');
    home.onclick = () => {
      for (let i=cursor-1; i>=0; i--) {
        if (history[i].index===anchor) return goTo(i);
      }
      view.openNetwork(f);
    };
  }
  steps.replaceChildren();
  let from = cursor;
  while (from>0 && history[from].via) from--;
  if (from===cursor) return;
  let range, lastForward;
  for (let i=from; i<=cursor; i++) {
    const {node,via} = history[i];
    if (i>from) {
      const forward = via.b===node;
      const mapped = walkBits(via,forward,forward===lastForward ? range : null);
      if (mapped.gap) add(steps,'span','Disjoint bits '+mapped.gap,'nx-gap');
      range = mapped.range;
      lastForward = forward;
      const hop = button(steps,(forward?'→ ':'← ')+edgeKind(via),()=>visit({edge:via}));
      hop.dataset.hop = via.kind;
      hop.title = 'Inspect ' + via.a.name + bits(via.raw?.source_bits) + ' → ' + via.b.name + bits(via.raw?.dest_bits);
    }
    const label = cdc ? leaf(node.name) : node.name.split('.').slice(-2).join('.');
    const step = button(steps,shorten(label,28),()=>goTo(i));
    step.dataset.step = node.name;
    step.title = [node.name,node.domain,bits(range)].filter(Boolean).join(' · ');
    step.setAttribute('aria-current',String(i===cursor));
  }
  steps.scrollLeft = steps.scrollWidth;
}
function saveView() {
  if (cursor < 0 || overview) return;
  const state = current();
  state.depth = $('depth').value;
  state.scroll = $('details').scrollTop;
}
function goTo(index) {
  if (index < 0 || index >= history.length) return;
  saveView();
  cursor = index;
  const state = current();
  if (state.nav) restoreList(state.nav);
  if (state.depth) $('depth').value = state.depth;
  show();
}
function visit(state) {
  saveView();
  state.anchor = initial ?? state.index ?? current().anchor ?? current().index;
  state.nav = saveList();
  history.splice(cursor+1);
  history.push(state);
  if (history.length > 120) history.shift();
  cursor = history.length-1;
  show();
}
function show() {
  const state = current();
  $('back').disabled = cursor <= 0;
  $('forward').disabled = cursor+1 >= history.length;
  const f = findings[state.index];
  const title = state.node?.name || (state.edge && (state.edge.a.name+' → '+state.edge.b.name))
    || (f && [f.id,rule(f),f.relationship].filter(Boolean).join(' · ')) || 'Network';
  $('current').textContent = $('current').title = title;
  drawTrail();
  inspect(state);
  drawGraph(state);
  for (const el of $('list').children)
    el.setAttribute('aria-current',String(el.dataset.row === String(signals ? state.node?.id : state.index)));
}
$('back').onclick = () => goTo(cursor-1);
$('forward').onclick = () => goTo(cursor+1);
$('pair').onclick = () => {
  const state = current();
  state.pairOnly = !state.pairOnly;
  delete state.camera;
  drawGraph(state);
};
$('depth').onchange = () => { delete current().camera; drawGraph(current()); };
$('expand').onclick = () => {
  const expanded = root.classList.toggle('nx-expanded');
  $('expand').setAttribute('aria-pressed',String(expanded));
  $('expand').title = expanded ? 'Restore panels' : 'Expand canvas';
};
document.addEventListener('keydown',e=>{
  if (root.hidden) return;
  if (e.key==='Escape' && root.classList.contains('nx-expanded')) $('expand').click();
  if (e.target.matches('input,select')) return;
  if (e.key==='/') { e.preventDefault(); $('search').focus(); }
  if (!overview && e.altKey && ['ArrowLeft','ArrowRight'].includes(e.key)) {
    e.preventDefault();
    $(e.key==='ArrowLeft'?'back':'forward').click();
  }
});

function option(el,label,key='') { el.add(new Option(label,key)); }
const levels = [...new Set(findings.map(level))];
option($('level'),'All levels');
for (const key of levels) option($('level'),key,key);
if (findings.some(warning)) option($('level'),'Review INFO','review');
const sourceClock = $('source-clock'), destClock = $('dest-clock');
option($('clock'),cdc?'All clocks':'All modules');
const groups = new Set(nodes.map(groupKey).filter(Boolean));
if (cdc) {
  for (const key of clocks.keys()) groups.add(key);
  for (const f of findings) {
    groups.add(domainsOf(f,'source'));
    groups.add(domainsOf(f,'dest'));
  }
  groups.delete('');
  option(sourceClock,'Source');
  option(destClock,'Target');
  // Index zero means unrestricted. Empty domain names identify unassigned clocks.
  for (const el of [sourceClock,destClock]) option(el,'Unknown');
}
for (const key of [...groups].sort().slice(0,1000)) {
  option($('clock'),key,key);
  if (cdc) for (const el of [sourceClock,destClock]) option(el,key,key);
}
if (groups.size > 1000) $('clock').title = 'First 1,000 groups listed. Search by full name for any group.';
function clearPair() {
  sourceClock.selectedIndex = destClock.selectedIndex = 0;
}
// Keep filter values, never the potentially enormous result set or DOM.
function saveList() {
  return {signals, page, top:$('list').scrollTop, query:$('search').value,
    level:$('level').value, clock:$('clock').value,
    source:sourceClock.selectedIndex, dest:destClock.selectedIndex};
}
function restoreList(nav) {
  $('search').value = nav.query;
  $('level').value = nav.level;
  $('clock').value = nav.clock;
  sourceClock.selectedIndex = nav.source;
  destClock.selectedIndex = nav.dest;
  listMode(nav.signals,true);
  page = Math.min(nav.page,Math.max(0,Math.ceil(matches.length/pageSize)-1));
  if (page) renderList();
  $('list').scrollTop = nav.top;
}
function reveal(i) {
  const rank = matches.indexOf(i);
  if (rank < 0) return;
  page = Math.floor(rank/pageSize);
  renderList();
  $('list').querySelector('[aria-current=true]')?.scrollIntoView({block:'nearest'});
  current().nav = saveList();
}
let resultList;
function switchView(results) {
  if (overview && !results) resultList = saveList();
  if (!overview) saveView();
  overview = results;
  root.classList.toggle('nx-overview',results);
  root.classList.remove('nx-expanded');
  $('expand').setAttribute('aria-pressed','false');
  $('intro').hidden = $('labels').hidden = !results;
  $('results').textContent = results ? 'Network explorer' : 'Results';
  if (results && resultList) restoreList(resultList);
  else listMode(!results && (signals || !findings.length),findings.length>0);
  if (!results) show();
}
function openDetail(i, item) {
  const detail = view.open('', '_blank', 'popup,width=1400,height=900,resizable=yes,scrollbars=yes');
  if (!detail) {
    switchView(false);
    visit({index:i});
    reveal(i);
    return;
  }
  const doc = detail.document;
  doc.title = (findings[i].id || rule(findings[i])) + ' · ' + design + ' · svlens';
  doc.head.append(doc.importNode(theme,true));
  doc.body.append(doc.importNode(layout,true));
  mount(detail,i);
  for (const row of $('list').children) row.setAttribute('aria-current',String(row===item));
}
function resultRow(item,i,f) {
  item.dataset.finding = f.id || i;
  const tint = color(f);
  const severity = add(item,'strong',level(f),'nx-level');
  severity.style.color = tint;
  const check = add(item,'div');
  add(check,'strong',rule(f));
  if (f.id) add(check,'small',f.id);
  for (const [side,name] of [['source',sourceName(f)],['dest',destName(f)]]) {
    const cell = add(item,'div');
    add(cell,'code',name || '–');
    const domain = domainsOf(f,side);
    if (f.task_limit) add(cell,'small',fmtSite(site(f,side)));
    else if (cdc && name) add(cell,'small',clockLabel(domain)).style.color = domainColor(domain);
    else if (!cdc && name && fmtSite(site(f,side))) add(cell,'small',fmtSite(site(f,side)));
  }
  const reason = f.hold_check ? holdLabel(f.hold_check) :
    f.detail || f.rationale || f.recommendation || f.relationship;
  add(item,'div',reason || '–','nx-reason');
  add(item,'span','↗','nx-launch');
  item.title = [f.id,rule(f),sourceName(f),destName(f),reason].filter(Boolean).join('\n');
}
function renderList() {
  const list = $('list');
  list.replaceChildren();
  const offset = page*pageSize;
  for (const i of matches.slice(offset,offset+pageSize)) {
    const n = signals && nodes[i], f = !signals && findings[i];
    const item = button(list,'',()=>overview ? openDetail(i,item) : visit(n?{node:n}:{index:i}));
    item.dataset.row = i;
    if (overview) {
      resultRow(item,i,f);
      continue;
    }
    item.setAttribute('aria-current',String((signals ? current().node?.id : current().index) === i));
    const line = add(item,'div',null,'nx-line');
    const tint = n ? domainColor(groupKey(n)) : color(f);
    add(line,'i','','nx-dot').style.color = tint;
    add(line,'strong',n?nodeKind(n):rule(f),'nx-elide').style.color = tint;
    add(line,'div','','nx-space');
    add(line,'span',n?nodeWidth(n):f.id || level(f),'nx-elide');
    if (n) {
      item.dataset.signal = n.name;
      item.title = n.name;
      add(item,'code',shorten(n.name,34),'nx-elide');
      const incoming = n.dependency_unknown && !n.inputs.length ? 'Fan-in unknown' : n.inputs.length+' in';
      add(item,'div',[n.domain,n.edge,incoming,n.outputs.length+' out'].filter(Boolean).join(' · '),'nx-sub nx-elide');
    } else {
      item.dataset.finding = f.id || i;
      if (f.task_limit) {
        item.title = f.rationale;
        add(item,'code',f.source,'nx-elide');
        add(item,'div',fmtSite(site(f,'source')),'nx-sub nx-elide');
        continue;
      }
      if (f.rule==='Setup_trace' && f.path?.length) {
        item.title = f.rationale;
        add(item,'code',traceReason(f) || 'Incomplete input tracing','nx-elide');
        add(item,'div','Affected endpoints · '+number(f.path.length),'nx-sub nx-elide');
        continue;
      }
      const a = sourceName(f), b = destName(f);
      item.title = [a,b].filter(Boolean).join(' → ');
      add(item,'code', b ? [a,b].filter(Boolean).map(leaf).join(' → ') : shorten(a || f.detail || '',30),'nx-elide');
      if (cdc && a && parent(a).includes('.'))
        add(item,'div',shorten(parent(a),31),'nx-sub nx-elide');
      const detail = cdc ? [domainsOf(f,'source') || '?',domainsOf(f,'dest') || '?'].join(' → ')
        : [a && parent(a),b && parent(b)].filter(Boolean).join(' → ');
      const hold = f.hold_check;
      add(item,'div',detail+(hold && !hold.proof_label?' · '+holdLabel(hold,true):''),'nx-sub nx-elide');
      if (hold?.proof_label) add(item,'div',holdLabel(hold,true),'nx-sub');
    }
  }
  if (!matches.length) add(list,'p',overview && !findings.length ?
    'No findings. Open Network explorer to inspect signals.' : 'No matches','nx-message');
  list.scrollTop = 0;
  $('page').firstElementChild.textContent = matches.length ?
    number(offset+1)+'–'+number(Math.min(offset+pageSize,matches.length))+' of '+number(matches.length) : '0 results';
  $('prev').disabled = !page;
  $('next').disabled = offset+pageSize >= matches.length;
}
function search() {
  clearTimeout(timer);
  const q = $('search').value.trim().toLowerCase(), severity = $('level').value, key = $('clock').value;
  const from = !signals && sourceClock.selectedIndex > 0 ? sourceClock.value : null;
  const to = !signals && destClock.selectedIndex > 0 ? destClock.value : null;
  $('swap-clocks').disabled = from === to;
  $('clear-clocks').disabled = !key && from === null && to === null;
  if (cdc) {
    sourceClock.title = 'Source clock · ' + (from === null ? 'Any' : from || 'Unknown');
    destClock.title = 'Destination clock · ' + (to === null ? 'Any' : to || 'Unknown');
  }
  matches = [];
  const warnings = [], remaining = [];
  const items = signals?nodes:findings;
  for (let i=0;i<items.length;i++) {
    const v = items[i];
    if (!signals && severity && (severity==='review' ? !warning(v) : level(v)!==severity)) continue;
    if (from !== null && domainsOf(v,'source') !== from) continue;
    if (to !== null && domainsOf(v,'dest') !== to) continue;
    if (key && (signals ? groupKey(v)!==key :
      cdc ? domainsOf(v,'source')!==key && domainsOf(v,'dest')!==key :
        ![sourceName(v),destName(v)].some(p=>p && parent(p)===key))) continue;
    if (q) {
      const values = signals ? [v.name,v.clock,v.domain,v.reset,v.direction] :
        [sourceName(v),destName(v),v.id,rule(v),domainsOf(v,'source'),domainsOf(v,'dest'),v.hold_check && holdLabel(v.hold_check,true),v.hold_check?.path_exclusion,
         v.hold_check?.proof_kind,v.hold_check?.status,v.detail];
      if (!values.some(x=>x && x.toLowerCase().includes(q))) continue;
    }
    if (!overview || level(v)==='ERROR' || level(v)==='VIOLATION') matches.push(i);
    else if (level(v)==='WARN' || level(v)==='CAUTION' || warning(v)) warnings.push(i);
    else remaining.push(i);
  }
  if (overview) matches = matches.concat(warnings,remaining);
  page = 0;
  renderList();
}
let timer;
$('search').oninput = () => { clearTimeout(timer); timer = setTimeout(search,findings.length>5000?160:0); };
$('search').onkeydown = e => {
  if (e.key!=='Enter' || e.isComposing) return;
  e.preventDefault();
  search();
  if (!matches.length) return;
  const query = $('search').value.trim();
  const folded = query.toLowerCase();
  const key = i => signals ? nodes[i].name : findings[i].id;
  // Respect case-sensitive RTL names before falling back to the search's case folding.
  let exact = query ? matches.filter(i => key(i) === query) : [];
  if (query && !exact.length) exact = matches.filter(i => key(i)?.toLowerCase() === folded);
  const position = exact.length ? matches.indexOf(exact[0]) : 0;
  if (position >= pageSize) {
    page = Math.floor(position/pageSize);
    renderList();
  }
  const item = $('list').children[position % pageSize];
  item.scrollIntoView({block:'nearest'});
  // Several physical FFs can share a hierarchical name. Let the user choose.
  if (exact.length <= 1) item.click();
};
$('level').onchange = search;
$('clock').onchange = () => { if (!signals) clearPair(); search(); };
sourceClock.onchange = destClock.onchange = () => { $('clock').value = ''; search(); };
$('swap-clocks').onclick = () => {
  [sourceClock.selectedIndex,destClock.selectedIndex] = [destClock.selectedIndex,sourceClock.selectedIndex];
  search();
};
$('clear-clocks').onclick = () => {
  clearPair();
  $('clock').value = '';
  search();
};
$('prev').onclick = () => { page--; renderList(); };
$('next').onclick = () => { page++; renderList(); };
function listMode(mode, keepSearch = false) {
  // Preserve the directed pair when switching back from a signal search.
  if (!mode && signals && (sourceClock.selectedIndex > 0 || destClock.selectedIndex > 0))
    $('clock').value = '';
  signals = mode;
  $('clock-pair').hidden = $('clear-clocks').hidden = !cdc || signals;
  if (cdc && groups.size <= 1000) $('clock').title = signals ? 'Filter by clock' : 'Filter by either clock';
  $('level').hidden = signals;
  if (!keepSearch) $('search').value = '';
  $('search').placeholder = signals?'Signal or clock':'Signal, rule or ID';
  $('findings').setAttribute('aria-pressed',String(!mode));
  $('signals').setAttribute('aria-pressed',String(mode));
  search();
}
$('signals').onclick = () => listMode(true);
$('findings').onclick = () => listMode(false);

$('mode').textContent = cdc?'CDC':'Connectivity';
$('top').textContent = $('top').title = design;
if (rtl) {
  const mark = badge($('totals'),rtl.truncated?'Partial RTL':'RTL included','var(--amber)');
  mark.title = 'This report contains source excerpts from the analyzed RTL. Review before sharing.';
}
$('context-label').textContent = cdc ? 'Assessment' : 'Diagnostic';
$('findings').querySelector('span').textContent = number(findings.length);
$('signals').querySelector('span').textContent = number(nodes.length);
for (const [key,tint] of (cdc?[['violations','red'],['cautions','amber']]:[['errors','red'],['warnings','amber']])) {
  const item = add($('totals'),'span');
  add(item,'b',number(report.summary[key])).style.color = 'var(--'+tint+')';
  item.append(report.summary[key]===1?key.slice(0,-1):key);
}
const reviews = findings.reduce((count,f)=>count + Number(!!warning(f)),0);
if (reviews) {
  const info = add($('totals'),'span',number(reviews)+' INFO to review');
  info.style.color = 'var(--amber)';
}
let showReport;
view.openNetwork = crossing => {
  root.hidden = false;
  document.body.classList.add('nx-active');
  if (crossing) {
    if (overview) switchView(false);
    const i = findings.indexOf(crossing);
    clearPair();
    $('level').value = $('clock').value = '';
    listMode(false);
    visit({index:i});
    reveal(i);
  }
  fit();
};
if (child) {
  $('report').hidden = true;
  $('results').textContent = 'Close window';
  $('results').onclick = () => view.close();
} else {
  $('results').onclick = () => switchView(!overview);
  $('report').onclick = () => {
    root.hidden = true;
    document.body.classList.remove('nx-active');
    showReport ??= window.openFullReport();
    const entry = current();
    const i = overview ? $('list').querySelector('[aria-current=true]')?.dataset.row :
      entry.index ?? entry.origin ?? entry.anchor;
    showReport(findings[i],i);
  };
  const opener = button(document.querySelector(cdc?'header':'#header'),'Network explorer',()=> {
    view.openNetwork();
    if (overview) switchView(false);
  });
  opener.id = 'nx-open';
}
view.openNetwork();
const first = findings.findIndex(f=>['ERROR','VIOLATION'].includes(level(f)) || warning(f));
const index = initial ?? Math.max(0, first);
const start = signals ? (nodes.length ? {node:nodes.find(n=>n.outputs.length) || nodes[0]} : {}) : {index};
if (overview) {
  history.push(start);
  cursor = 0;
  switchView(true);
} else {
  listMode(signals);
  visit(start);
  reveal(signals ? start.node?.id : index);
}
