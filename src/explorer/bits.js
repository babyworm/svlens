// Invert ffRange for one RTL bit, including ascending and unpacked indices.
// A split writer without declaration metadata uses its FF offset instead.
function bitOffset(node,text) {
  text = text.trim();
  if (!text) return null;
  const packed = node.element_packed || node.packed;
  const dims = [...(node.dimensions || [])];
  if (packed?.length) dims.push(packed);
  if (!dims.length) dims.push([node.width-1,0]);
  if (!/^(?:-?\d+|(?:\[-?\d+\])+)$/.test(text)) return NaN;
  const values = text.match(/-?\d+/g).map(Number);
  if (dims.length!==values.length) return NaN;
  let offset = 0;
  for (const [i,[left,right]] of dims.entries()) {
    const bit = values[i];
    if (bit<Math.min(left,right) || bit>Math.max(left,right)) return NaN;
    offset = offset*(Math.abs(left-right)+1)+Math.abs(right-bit);
  }
  return offset;
}

// Only the endpoints of a mapping can be shared across register pairs.
function extraPath(edge,index) {
  if (!(index>=0)) return 0;
  return Array.isArray(edge.morePaths) ? edge.morePaths[index] : edge.morePaths;
}

function selectMapping(state,map,lane,ordered) {
  saveView();
  state.mapping = ordered && (lane===map.primary || lane===map.alternate) ? null : lane;
  state.branch = lane===map.alternate ? 1 : 0;
  delete state.hop;
  inspect(state);
  drawGraph(state);
}

function bitsTab(state,tab,box,edge,ordered) {
  const {a,b,bitMap:map} = edge;
  const button = tab('Bits · '+number(map.count),()=>{
    const lanes = [map.primary].concat(map.alternate || [],map.more || []);
    const filter = state.bitFilter ||= {role:'',source:'',dest:'',page:0};
    const controls = add(box,'div',null,'nx-bit-controls');
    const role = add(controls,'select');
    role.id = 'nx-bits-role';
    role.setAttribute('aria-label','Bit role');
    option(role,'All roles');
    option(role,'Data','data');
    option(role,'Control','control');
    role.value = filter.role;
    function input(node,label,key) {
      const el = add(controls,'input');
      el.type = 'search';
      el.value = filter[key];
      el.placeholder = label;
      el.setAttribute('aria-label',label);
      el.title = node.name+' · '+(node.dimensions ? 'Enter indices such as [1][2]' :
        node.packed ? 'Enter an RTL bit index' : 'Enter a zero-based FF offset');
      return el;
    }
    const source = input(a,'Launch bit','source'), dest = input(b,'Capture bit','dest');
    const results = add(controls,'span',null,'nx-muted nx-space');
    results.setAttribute('role','status');
    const size = 32;
    const prev = pageButton('Previous mappings','‹',-1);
    const next = pageButton('Next mappings','›',1);
    function pageButton(name,text,step) {
      const el = add(controls,'button',text);
      el.setAttribute('aria-label',name);
      el.title = name;
      el.onclick = ()=>{filter.page+=step; render();};
      return el;
    }
    if (edge.flags & 64 || lanes.length!==map.count)
      add(box,'p','Partial mapping · further dependencies may be missing.','nx-muted');
    function wordCounts(label,node,key) {
      const counts = new Set(lanes.map(lane=>lane[key]?.count));
      counts.delete(undefined);
      if (!counts.size) return;
      if (counts.size>1) return label+' rows vary by mapping';
      const [count] = counts;
      const dim = node.dimensions?.[0];
      const depth = dim && Math.abs(dim[0]-dim[1])+1;
      if (depth && count<depth)
        return label+' · '+number(count)+' of '+number(depth)+' words'+(lanes.length>1 ? ' per repeated mapping' : '');
      return label+' [*] covers '+number(count)+' words';
    }
    const words = [wordCounts('Launch',a,'source_repeat'),wordCounts('Capture',b,'repeat')].filter(Boolean);
    if (words.length) add(box,'p',words.join(' · ')+'. Filter by [row][bit].','nx-muted');
    const rows = add(box,'div',null,'nx-bit-rows');
    function choose(lane) {
      selectMapping(state,map,lane,ordered);
      box.querySelector('[data-mapping][aria-pressed=true]')?.focus({preventScroll:true});
    }
    function render() {
      const src = bitOffset(a,source.value), dst = bitOffset(b,dest.value);
      source.setAttribute('aria-invalid',String(Number.isNaN(src)));
      dest.setAttribute('aria-invalid',String(Number.isNaN(dst)));
      function column(bit,range,repeat) {
        if (bit==null) return null;
        if (!(bit>=range[0] && bit<range[1])) return -1;
        const offset = bit-range[0];
        const col = repeat ? offset%repeat.stride : offset;
        return col<rangeWidth(range,repeat) ? col : -1;
      }
      const matches = [];
      lanes.forEach((lane,i)=>{
        if (role.value && (lane.kind==='control')!==(role.value==='control')) return;
        const from = column(src,lane.source,lane.source_repeat);
        const to = column(dst,lane.dest,lane.repeat);
        if (from===-1 || to===-1) return;
        if (from!=null && to!=null && alignedLane(lane) && from!==to) return;
        matches.push(i);
      });
      const start = filter.page*size, end = Math.min(start+size,matches.length);
      results.textContent = Number.isNaN(src) || Number.isNaN(dst) ? 'Invalid index or outside the FF' :
        matches.length ? number(start+1)+'–'+number(end)+' of '+number(matches.length) : 'No matching mappings';
      prev.disabled = start===0;
      next.disabled = end>=matches.length;
      rows.replaceChildren();
      for (const i of matches.slice(start,end)) {
        const lane = lanes[i], control = lane.kind==='control';
        const item = add(rows,'button');
        item.dataset.mapping = i;
        item.setAttribute('aria-pressed',String(state.routeBits===lane));
        item.onclick = ()=>choose(lane);
        badge(item,control ? 'Control' : 'Data',control ? 'var(--amber)' : 'var(--accent)');
        for (const [node,range,repeat] of [[a,lane.source,lane.source_repeat],[b,lane.dest,lane.repeat]]) {
          if (node===b) add(item,'span','→','nx-muted');
          const suffix = ffRange(node,range,repeat);
          add(item,'code',leaf(node.name)+suffix,'nx-elide').title = node.name+suffix;
        }
        const kind = alignedLane(lane) ? 'Aligned' : lane.kind==='broadcast' ? 'Replicated' :
          control ? 'Selector' : 'Range';
        add(item,'span',kind,'nx-muted');
        const examples = map.alternate ? 2 : 1;
        const route = i<examples ? ordered && 'Path '+(i+1) : extraPath(edge,i-examples) && 'Path';
        add(item,'span',route || 'Pins only','nx-muted');
      }
      box.scrollTop = 0;
    }
    role.onchange = source.oninput = dest.oninput = ()=>{
      Object.assign(filter,{source:source.value,dest:dest.value,role:role.value,page:0});
      render();
    };
    render();
  });
  button.id = 'nx-bits-tab';
}
