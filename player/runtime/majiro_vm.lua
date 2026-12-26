-- Majiro execution core, Lua 5.1. Unsupported semantics stop at their source.
-- No coroutine stack is saved; all execution frames are explicit.
local M = {}
local SET_SYSON_SELECT,SELECT_MODE_SET=0xf084921e,0x50e31171
-- Portable selection policy, not a reconstruction of the missing function.
-- Prefer any original definition and require the game's real mode setter.
M.script_function_fallbacks={
  [SET_SYSON_SELECT]={name='$set_syson_select@MENU',argc=0,
    target_hash=SELECT_MODE_SET,target_name='$select_mode_set@MENU',target_args={0},
    scope='ordinary_call_only',policy='selection right-click: default system menu',
    original_equivalence_proven=false},
}
local VM = {}; VM.__index = VM
local U32 = 4294967296
local COMPARISONS = {cle=true,clt=true,cge=true,cgt=true,ceq=true,cne=true}
local CASE_OPERATIONS = {['bne.case']='cne',['bge.case']='cge',['ble.case']='cle',
  ['blt.case']='clt',['bgt.case']='cgt'}
local KIND_TAGS = {'i','r','s'}
local BSEL_KINDS = {['bsel.1']='left',['bsel.2']='right',['bsel.3']='middle',
  ['bsel.x']='any',['bsel.5']='destructor'}
local BSEL_ANY_BUTTONS = {'left','middle','right'}
local NIBBLE_OPS={['and']={},['or']={},xor={}}
for left=0,15 do
  for right=0,15 do
    local and_value,or_value,xor_value=0,0,0
    local a,b=left,right
    for bit=1,4 do
      local x,y=a%2,b%2
      if x==1 and y==1 then and_value=and_value+2^(bit-1) end
      if x==1 or y==1 then or_value=or_value+2^(bit-1) end
      if x~=y then xor_value=xor_value+2^(bit-1) end
      a,b=math.floor(a/2),math.floor(b/2)
    end
    NIBBLE_OPS['and'][left*16+right]=and_value
    NIBBLE_OPS['or'][left*16+right]=or_value
    NIBBLE_OPS.xor[left*16+right]=xor_value
  end
end
local function unsigned(n) return n % U32 end
local function signed(n)
  n = unsigned(n)
  if n >= 2147483648 then return n - U32 end
  return n
end
local function bitop(a,b,op)
  a,b=unsigned(a),unsigned(b)
  local result,power=0,1
  local table=NIBBLE_OPS[op]
  for _=1,8 do
    result=result+table[a%16*16+b%16]*power
    a,b,power=math.floor(a/16),math.floor(b/16),power*16
  end
  return signed(result)
end
local function truth(x) return x~=0 and x~=false and x~=nil and x~='' end
local function clear_click_handlers(frame)
  for i=#(frame.handlers or {}),1,-1 do
    if frame.handlers[i].kind~='destructor' then table.remove(frame.handlers,i) end
  end
end
local function set_handler(frame,kind,offset,stack_size)
  frame.handlers=frame.handlers or {}
  for i=#frame.handlers,1,-1 do
    if frame.handlers[i].kind==kind then table.remove(frame.handlers,i) end
  end
  frame.handlers[#frame.handlers+1]={kind=kind,offset=offset,stack_size=stack_size}
end
local function bool(x) return x and 1 or 0 end
local function trunc(x) return x<0 and math.ceil(x) or math.floor(x) end
local function f32(x)
  -- Explicit round-to-nearest, ties-to-even for binary32.
  if x==0 or x~=x or x==math.huge or x==-math.huge then return x end
  local sign=x<0 and -1 or 1; x=math.abs(x)
  local _,exponent=math.frexp(x)
  local scale=math.max(exponent-24,-149)
  local units=math.ldexp(x,-scale); local floor=math.floor(units)
  if units-floor>0.5 or (units-floor==0.5 and floor%2==1) then floor=floor+1 end
  local value=math.ldexp(floor,scale)
  if value>=math.ldexp(1,128) then value=math.huge end
  return sign*value
end
-- LuaJIT provides native bit operations and binary32 casts while the plain
-- Lua 5.1 reference keeps its independently tested arithmetic fallback.
local band,shift_left,shift_right
do
  local ok,bit=pcall(require,'bit')
  if ok then
    local operations={['and']=bit.band,['or']=bit.bor,xor=bit.bxor}
    bitop=function(a,b,op)return operations[op](a,b)end
    band,shift_left,shift_right=bit.band,bit.lshift,bit.arshift
  end
  local available,ffi=pcall(require,'ffi')
  if available then
    local scalar=ffi.new('float[1]')
    f32=function(value)scalar[0]=value;return tonumber(scalar[0])end
  end
end
local function value_type(value)
  if type(value)=='string'then return 2 end
  if type(value)=='table'and value.kind=='array'then return 3+value.element_type end
  return type(value)=='number'and value%1~=0 and 1 or 0
end
local function float_bits(value)
  value=f32(value)
  if value~=value then return 2143289344 end
  local sign=(value<0 or(value==0 and 1/value==-math.huge))and 2147483648 or 0
  value=math.abs(value)
  if value==math.huge then return sign+2139095040 end
  if value==0 then return sign end
  if value<math.ldexp(1,-126)then return sign+math.ldexp(value,149)end
  local fraction,exponent=math.frexp(value)
  return sign+(exponent+126)*8388608+(fraction*2-1)*8388608
end
local function bits_float(bits)
  bits=unsigned(bits)
  local sign=bits>=2147483648 and -1 or 1
  bits=bits%2147483648
  local exponent=math.floor(bits/8388608)
  local fraction=bits%8388608
  if exponent==255 then return fraction==0 and sign*math.huge or 0/0 end
  if exponent==0 then return sign*math.ldexp(fraction,-149)end
  return sign*math.ldexp(1+fraction/8388608,exponent-127)
end
local function raw_number(value,source,target)
  if source==target then return value end
  if source==1 and target==0 then return signed(float_bits(value))end
  if source==0 and target==1 then return bits_float(value)end
  return value
end
local function default(t)
  if t==2 then return '' end
  if t>=3 then return {kind='array',element_type=t-3,dims={1},values={}} end
  return 0
end

local SECTION_LIBRARIES={source=true,text45=true,text_dispatch=true,
  layers=true,text47=true,secondary_text=true}
local function section_library(name)
  return SECTION_LIBRARIES[name:match('^psp_(.+)_s%d+%.mjo$')]==true
end
local function read_u32(data,at)
  local a,b,c,d=data:byte(at,at+3)
  return a+b*256+c*65536+d*16777216
end
local function write_u32(value)
  return string.char(value%256,math.floor(value/256)%256,
    math.floor(value/65536)%256,math.floor(value/16777216)%256)
end
local function function_directory(script)
  if script.function_directory then return script.function_directory end
  local first,keys={},{}
  for _,row in ipairs(script.functions)do
    local hash=row[1]
    if first[hash]==nil then first[hash]=row[2];keys[#keys+1]=hash end
  end
  table.sort(keys)
  for i,hash in ipairs(keys)do keys[i]=write_u32(hash)..write_u32(first[hash])end
  return table.concat(keys)
end
local function function_offset(directory,hash)
  local first,last=0,#directory/8
  while first<last do
    local middle=math.floor((first+last)/2)
    if read_u32(directory,middle*8+1)<hash then first=middle+1 else last=middle end
  end
  local at=first*8+1
  if at<=#directory and read_u32(directory,at)==hash then return read_u32(directory,at+4)end
end
local function code_positions(code)
  return setmetatable({}, {__index=function(positions,offset)
    local first,last=1,#code
    while first<=last do
      local middle=math.floor((first+last)/2)
      local at=code[middle][1]
      if at==offset then positions[offset]=middle;return middle
      elseif at<offset then first=middle+1 else last=middle-1 end
    end
  end})
end

function VM:reset_loaded_scripts()
  self.scripts={};self.script_names={};self.load_order={};self.duplicate_functions={}
  self.function_sources={};self.function_source_by_name={};self.resolved_sources={}
  self.unloaded_functions={};self.script_uses={};self.script_clock=0;self.section_script_count=0
  self.functions=setmetatable({}, {__index=function(_,hash)
    return self:resolve_global(hash)
  end})
end

function M.new(options)
  assert(options and options.loader and options.opcodes and options.syscall)
  local numeric_profile=options.numeric_profile or 'sse32'
  assert(numeric_profile=='sse32'or numeric_profile=='x87','unknown numeric semantics profile')
  local trace_limit=options.trace_limit==nil and 48 or math.max(0,math.floor(options.trace_limit))
  local trace_slots={}
  for i=1,trace_limit do trace_slots[i]={} end
  local dispatch={}
  for opcode,spec in pairs(options.opcodes)do
    local name=spec[1]
    local store=name:match('^stelemp?%.')or name:match('^stp?%.')
    local tail=store and(name:match('^stp?%.(.*)')or name:match('^stelemp?%.(.*)'))
    local operation,kind=name:match('^([%a]+)%.([irs])$')
    if not operation and({rem=true,shr=true,shl=true,xor=true,andl=true,orl=true,
      ['and']=true,['or']=true})[name]then operation,kind=name,'i'end
    dispatch[opcode]={store=store,element=store and name:sub(1,6)=='stelem',
      store_operation=tail and not({i=true,r=true,s=true,iarr=true,rarr=true,sarr=true})[tail]
        and tail:match('^([%a]+)'),
      discard=name:match('^stp%.')or name:match('^stelemp%.'),
      array_compare=name:match('^ceq%.[irs]arr$')or name:match('^cne%.[irs]arr$'),
      nop=name:match('^nop%.'),bsel=name:match('^bsel'),operation=operation,kind=kind}
  end
  local vm=setmetatable({
    dispatch=dispatch,
    loader=options.loader,opcodes=options.opcodes,syscall=options.syscall,
    native_run=options.native_run,
    native_line=options.native_line,
    native_readmarks=options.native_readmarks,
    capture_syscall=options.capture_syscall==true,
    transaction_active=options.transaction_active,
    after_init=options.after_init,
    restart_on_return=options.restart_on_return,
    persistent_changed=options.persistent_changed,
    script_loaded=options.script_loaded,
    string_ops=options.string_ops,
    text_ops=options.text_ops,
    line_changed=options.line_changed,
    before_instruction=options.before_instruction,
    resume_action=options.resume_action,
    wall_deadline=options.wall_deadline,
    numeric_profile=numeric_profile,
    array_3d_legacy_stride=options.array_3d_legacy_stride==true,
    case_string_relations=options.case_string_relations~=false,
    libraries={},frames={},stack={},stack_types={},
    globals={[0]=options.persistent_globals or{},[1]={},[2]={}},hooks={},steps=0,status='ready',
    trace={},trace_slots=trace_slots,trace_count=0,trace_head=0,trace_limit=trace_limit,
    stats_enabled=options.stats_enabled~=false,
    call_count=0,syscall_count=0,
    opcode_counts={},syscall_counts={},syscall_keys={},flag_cache={},thread_id=1,next_thread=2,
    threads={},thread_order={1},schedule_cursor=0,context_generation=0,
    frame_storage_pool={},
  },VM)
  vm:reset_loaded_scripts()
  vm.threads[1]={id=1,frames=vm.frames,stack=vm.stack,stack_types=vm.stack_types,globals=vm.globals[2]}
  return vm
end
local function trace_buffer(vm)
  local limit=vm.trace_limit or 0
  if limit<=0 then return nil end
  if #vm.trace_slots<limit then
    for i=#vm.trace_slots+1,limit do vm.trace_slots[i]={} end
  end
  return limit
end
function VM:trace_view()
  local result={}
  local limit=trace_buffer(self)
  if not limit or self.trace_count==0 then return result end
  local count=math.min(self.trace_count,limit)
  local first=(self.trace_head-count)%limit+1
  for i=1,count do result[i]=self.trace_slots[(first+i-2)%limit+1] end
  return result
end
function VM:flags(value)
  local cached=self.flag_cache[value]
  if cached then return cached end
  cached={scope=math.floor(value/32)%8,vartype=math.floor(value/256)%8,
    dimensions=math.floor(value/2048)%4,invert=math.floor(value/8)%4,
    modifier=value%8}
  self.flag_cache[value]=cached
  return cached
end
function VM:save_thread()
  local t=self.threads[self.thread_id]
  t.frames,t.stack,t.globals,t.waiting=self.frames,self.stack,self.globals[2],self.waiting
  t.stack_types=self.stack_types
end
function VM:select_thread(id)
  self:save_thread()
  local t=assert(self.threads[id],'thread not found')
  self.thread_id=id
  self.frames,self.stack,self.globals[2],self.waiting=t.frames,t.stack,t.globals,t.waiting
  t.stack_types=t.stack_types or {};self.stack_types=t.stack_types
end
function VM:active_thread_ids()
  -- Keep the public thread records and checkpoint order intact. Only the
  -- derived traversal excludes completed contexts; long sessions can retain
  -- thousands of historical IDs without rescanning them on every host tick.
  if not self.active_thread_order then
    self.active_thread_order={};self.active_thread_members={};self.thread_positions={}
    for position,id in ipairs(self.thread_order)do
      self.thread_positions[id]=position
      if not self.threads[id].finished then
        self.active_thread_order[#self.active_thread_order+1]=id
        self.active_thread_members[id]=true
      end
    end
    self.active_threads_dirty=nil;self.active_threads_reordered=nil
  elseif self.active_threads_dirty then
    local order,members={},{}
    for _,id in ipairs(self.active_thread_order)do
      if not self.threads[id].finished then order[#order+1]=id;members[id]=true end
    end
    if self.active_threads_reordered then
      local positions=self.thread_positions
      table.sort(order,function(a,b)return positions[a]<positions[b]end)
    end
    self.active_thread_order,self.active_thread_members=order,members
    self.active_threads_dirty=nil;self.active_threads_reordered=nil
  end
  return self.active_thread_order
end
function VM:each_thread(callback)
  local original=self.thread_id
  local order=self:active_thread_ids()
  local index=1
  while index<=#order do
    local id=order[index]
    local t=self.threads[id]
    if not t.finished then self:select_thread(id);callback(t);self:save_thread() end
    local current=self:active_thread_ids()
    if current~=order then
      -- A callback may finish, spawn or reactivate a context. Continue after
      -- the same historical position, exactly as the public order did.
      order=current;index=1
      while index<=#order and self.thread_positions[order[index]]<=self.thread_positions[id]do
        index=index+1
      end
    else index=index+1 end
  end
  self:select_thread(original)
end
function VM:resolve(hash)
  hash=unsigned(hash)
  local frame=self:frame()
  local local_function=frame and frame.script.function_map[hash]
  if local_function then return local_function end
  return self.functions[hash]
end
function VM:resolve_global(hash)
  if type(hash)~='number'then return nil end
  -- Schema 1 checkpoints may reserve hashes through the old unload map.
  local legacy=self.unloaded_functions[hash]
  if legacy then return self:load(legacy).function_map[hash]or nil end
  local source=self.resolved_sources[hash]
  if not source then
    for _,candidate in ipairs(self.function_sources)do
      if function_offset(candidate.directory,hash)then source=candidate;break end
    end
    if not source then return nil end
    self.resolved_sources[hash]=source
  end
  local script=self.scripts[source.name]or self:load(source.name)
  return script.function_map[hash]or nil
end
function VM:trim_scripts(limit,deadline)
  if self.section_script_count<=limit then return self.section_script_count end
  -- Only frames and executable continuations can retain section code.
  -- Scope arrays, dialogue buffers and arguments never hold a script object.
  local pinned,seen={},{}
  local expired=function()return deadline and os.clock()>=deadline end
  local function visit(action)
    if type(action)~='table'or seen[action]then return end
    if expired()then return end
    seen[action]=true
    if type(action.script)=='string'then pinned[action.script]=true end
    if action.calls then
      for i=(action.index or 0)+1,#action.calls do
        if expired()then return end
        visit(action.calls[i])
      end
    end
    visit(action.done);visit(action.waiting)
  end
  for _,id in ipairs(self:active_thread_ids())do
    local thread=self.threads[id]
    if expired()then return self.section_script_count end
    if not thread.finished then
      for _,frame in ipairs(thread.frames)do
        if expired()then return self.section_script_count end
        pinned[frame.script.name]=true;visit(frame.on_return)
      end
      visit(thread.at_end);visit(thread.waiting)
    end
  end
  local candidates={}
  for _,name in ipairs(self.load_order)do
    if expired()then return self.section_script_count end
    if self.function_source_by_name[name].evictable and not pinned[name]then
      candidates[#candidates+1]=name
    end
  end
  table.sort(candidates,function(a,b)return(self.script_uses[a]or 0)<(self.script_uses[b]or 0)end)
  for _,name in ipairs(candidates)do
    if self.section_script_count<=limit or expired()then break end
    self.scripts[name]=nil;self.script_names[name:lower()]=nil;self.script_uses[name]=nil
    self.section_script_count=self.section_script_count-1
    for i,loaded in ipairs(self.load_order)do if loaded==name then table.remove(self.load_order,i);break end end
  end
  return self.section_script_count
end
function VM:spawn(hash,args,child)
  local fn=self:resolve(hash)
  if not fn then self:fail(string.format('thread function missing %08x',unsigned(hash)),'thread',hash,args)end
  local parent=self.thread_id
  local id=self.next_thread;self.next_thread=id+1
  local active=self:active_thread_ids()
  self.threads[id]={id=id,frames={},stack={},stack_types={},globals={},owner=child and parent or nil}
  self.thread_order[#self.thread_order+1]=id
  self.thread_positions[id]=#self.thread_order
  active[#active+1]=id;self.active_thread_members[id]=true
  self:select_thread(id);self:enter(fn.script,fn.offset,args,false);self:save_thread()
  self:select_thread(parent)
  return id
end
function VM:inject_event(id,calls,hook_hash)
  -- Native do_event_single pushes callback frames on the target context,
  -- then restores the sender. A parent's wait belongs to its suspended
  -- frame, so callbacks run before that wait resumes.
  self:save_thread()
  local target=self.threads[id]
  if not target or target.finished or target.terminate_requested then return false end
  if #calls==0 then return true end
  for _,call in ipairs(calls)do
    local script=self:load(call.script)
    if not script.positions[call.offset]then
      self:fail('event callback source position missing','event_callback',call.hash or hook_hash,call.args)
    end
  end
  local sender=self.thread_id
  self:select_thread(id)
  local waiting=self.waiting
  self.waiting=nil
  self:resume{kind='sequence',calls=calls,
    done={kind='event_return',waiting=waiting,depth=#self.frames}}
  self:save_thread()
  self:select_thread(sender)
  return true
end
function VM:terminate(id)
  local t=self.threads[id]
  if not t or t.finished then return end
  t.terminate_requested=true
  if id==self.thread_id then self.waiting=nil else t.waiting=nil end
  for _,child_id in ipairs(self:active_thread_ids())do
    local child=self.threads[child_id]
    if child.owner==id then self:terminate(child.id)end
  end
end
function VM:unwind()
  local thread=self.threads[self.thread_id]
  if thread.unwind_depth and #self.frames>=thread.unwind_depth then
    self:step()
    if thread.unwind_depth and #self.frames<thread.unwind_depth then thread.unwind_depth=nil end
    return
  end
  thread.unwind_depth=nil
  local frame=self:frame()
  if not frame then
    self.threads[self.thread_id].finished=true;self.active_threads_dirty=true;return
  end
  frame.on_return=nil;frame.wants_result=false
  if frame.cancel_cleanup then self:step();return end
  self:truncate_stack(frame.stack_base)
  local depth=#self.frames
  self:push(0);frame.cancel_cleanup=true;self:finish()
  if #self.frames>=depth then thread.unwind_depth=depth end
end
-- A host asking for a wake delay needs both timers and runnable contexts.
-- Keep deadline-only callers (replay and save reconstruction) single-valued.
function VM:next_deadline(excluded_thread,delay)
  self:save_thread()
  local next_time
  for _,id in ipairs(self:active_thread_ids())do
    local t=self.threads[id]
    if delay and not t.finished and #t.frames>0 then
      local pending=t.waiting
      if pending and pending.kind=='yield'then delay=0
      elseif not pending or t.terminate_requested or t.pending_input or
          pending.kind=='present'or pending.kind=='context'then delay=math.min(delay,1)end
    end
    if id~=excluded_thread and not t.finished and t.waiting and
        (t.waiting.kind=='time'or t.waiting.kind=='movie'or t.waiting.kind=='audio')then
      local deadline=t.waiting.until_ms
      if self.wall_deadline and t.waiting.kind=='time'then deadline=self.wall_deadline(deadline)end
      if deadline then next_time=math.min(next_time or math.huge,deadline)end
    end
  end
  if delay then return next_time,delay end
  return next_time
end
function VM:frame() return self.frames[#self.frames] end
function VM:float(value)return f32(value)end
function VM:fail(reason,call_type,hash,args)
  local frame=self:frame()
  self.status='blocked'
  self.problem={
    reason=tostring(reason),script=frame and frame.script.name or '',
    offset=self.current_offset or -1,line=frame and frame.line or 0,steps=self.steps,thread=self.thread_id,
  }
  local detail=''
  if call_type then
    local problem=self.problem
    problem.call_type=call_type
    problem.hash=hash and unsigned(hash)
    problem.argc=type(args)=='number'and args or type(args)=='table'and #args or 0
    detail=string.format(' [%s hash=%s argc=%d thread=%s]',call_type,
      problem.hash and string.format('%08x',problem.hash)or'?',problem.argc,tostring(self.thread_id))
  end
  error(string.format('%s@%08x line %d: %s%s',self.problem.script,
    math.max(0,self.problem.offset),self.problem.line,self.problem.reason,detail),0)
end
function VM:push(value,kind)
  if value==nil then self:fail('nil cannot be placed on Majiro stack') end
  local index=#self.stack+1
  self.stack[index]=value;self.stack_types[index]=kind or value_type(value)
end
function VM:pop_typed()
  local frame=self:frame()
  if #self.stack<=(frame and frame.stack_base or 0) then self:fail('operand stack underflow') end
  local index=#self.stack
  local value,kind=self.stack[index],self.stack_types[index]
  self.stack[index]=nil;self.stack_types[index]=nil
  return value,kind or value_type(value)
end
function VM:pop()
  local value=self:pop_typed()
  return value
end
function VM:truncate_stack(size)
  while #self.stack>size do
    self.stack_types[#self.stack]=nil;table.remove(self.stack)
  end
end
function VM:arguments(count)
  local kinds={}
  local args={_types=kinds}
  local stack,types=self.stack,self.stack_types
  local frame=self:frame()
  local base,top=frame and frame.stack_base or 0,#stack
  -- Majiro's first declared argument is nearest the top of the caller stack.
  -- Each syscall still owns its argument arrays: event and wait providers may
  -- retain them. Cache the stack bounds once without changing partial-pop
  -- behavior on an underflow, value types or the public argument-table ABI.
  for i=1,count do
    if top<=base then self:fail('operand stack underflow')end
    local value=stack[top]
    args[i],kinds[i]=value,types[top]or value_type(value)
    stack[top],types[top]=nil,nil
    top=top-1
  end
  return args
end
function VM:argument_slice(args,first,last)
  local values={_types={}}
  for i=first,math.min(last or #args,#args)do
    local target=i-first+1
    values[target]=args[i]
    values._types[target]=args._types and args._types[i]or value_type(args[i])
  end
  return values
end
-- Only the native decoder owns the compact execution cache. A data-only copy
-- would detach its Lua tables from the userdata that fills them on misses.
-- Keep all mutable script metadata and the lazy position map private.
function M.stage_script(script,codec)
  if not script or not script.compact_native_bytes or type(script.code)~='userdata'then
    return codec.clone(script)
  end
  local memo={}
  if script.execution_code then memo[script.execution_code]=script.execution_code end
  if script.execution_indices then memo[script.execution_indices]=script.execution_indices end
  local positions=script.positions
  local meta=positions and getmetatable(positions)
  if type(meta)=='table'and type(meta.__index)=='function'then
    memo[positions]=setmetatable({},meta)
  end
  return codec.clone(script,memo)
end
function VM:load(name)
  -- Original script loading uses _splitpath's filename and replaces its
  -- extension with .mjo. Source scripts can legitimately name a .mjs file.
  name=name:match('^[^%z]*'):gsub('\\','/'):match('([^/]*)$'):gsub('^[A-Za-z]:','')
  name=name:gsub('%.[^.]*$','')..'.mjo'
  if self.scripts[name] then return self.scripts[name] end
  local canonical=self.script_names[name:lower()]
  if canonical then return self.scripts[canonical] end
  local script=self.loader(name)
  if not script then self:fail('script not found: '..name) end
  -- The host resolves CP932/fullwidth case aliases to the archive's name.
  -- Reuse that script object before registering callbacks/functions again.
  if self.scripts[script.name]then return self.scripts[script.name]end
  local position_meta=script.positions and getmetatable(script.positions)
  if not script.positions or(script.compact_native_bytes and
      (type(position_meta)~='table'or type(position_meta.__index)~='function'))then
    -- Save restore stages native scripts through the data-only snapshot clone.
    -- That clone intentionally drops metatables, including the native compact
    -- offset index. Rebuild the index instead of trusting its partial raw cache.
    script.positions=code_positions(script.code)
  end
  local directory=function_directory(script)
  local source=self.function_source_by_name[script.name]
  if not source then
    source={name=script.name,directory=directory,evictable=section_library(script.name)}
    self.function_sources[#self.function_sources+1]=source
    self.function_source_by_name[script.name]=source
  end
  script.function_map=setmetatable({}, {__index=function(map,hash)
    local offset=function_offset(directory,hash)
    local fn=offset and {script=script,offset=offset}or false
    map[hash]=fn
    return fn
  end})
  self.scripts[script.name]=script
  self.script_names[script.name:lower()]=script.name
  self.load_order[#self.load_order+1]=script.name
  if source.evictable then self.section_script_count=self.section_script_count+1 end
  if self.script_loaded then self.script_loaded(script.name,script)end
  return script
end
function VM:function_entry(script,pc)
  local entry=script.main<=pc and script.main or nil
  local directory=function_directory(script)
  for at=5,#directory,8 do
    local offset=read_u32(directory,at)
    if offset<=pc and (entry==nil or offset>entry)then entry=offset end
  end
  return entry
end
function VM:enter(script,offset,args,wants_result,on_return)
  self.call_count=self.call_count+1;self.script_clock=self.script_clock+1
  self.script_uses[script.name]=self.script_clock
  local index=script.positions[offset]
  if not index then self:fail('invalid function offset '..tostring(offset)) end
  -- Event hooks may reuse the same argument list for several calls. Each
  -- Majiro frame owns its scalar slots; arrays retain their referenced value.
  local pool=self.frame_storage_pool
  local storage=pool[#pool]
  if storage then pool[#pool]=nil
  else storage={args={},types={},locals={},system={},tail={}} end
  local parameters,parameter_types=storage.args,storage.types
  local parent=self:frame()
  local count
  if type(args)=='number' then
    -- The first declared argument is nearest the top of the caller stack.
    local stack,types=self.stack,self.stack_types
    local top=#stack
    count=args
    for i=1,count do
      local at=top-i+1
      local value=stack[at]
      parameters[i],parameter_types[i]=value,types[at]or value_type(value)
      stack[at],types[at]=nil,nil
    end
  else
    count=0
    if args then
      local types=args._types
      for i,value in ipairs(args)do
        parameters[i],parameter_types[i]=value,types and types[i]or value_type(value)
      end
      count=#args
    end
  end
  local argument_tail
  if parent then
    -- Original negative offsets address physical caller slots beyond argc.
    -- Keep explicit references to that layout instead of inventing optional
    -- arguments or weakening argcheck. Some shipped vararg helpers read here.
    argument_tail=storage.tail
    argument_tail.stack,argument_tail.top,argument_tail.base=self.stack,#self.stack,parent.stack_base
    argument_tail.locals,argument_tail.system=parent.locals,parent.system
    argument_tail.args,argument_tail.parent=parent.args,parent.argument_tail
  end
  storage.system[2802105789]=count
  self.frames[#self.frames+1]={script=script,index=index,entry_offset=offset,args=parameters,locals=storage.locals,
    arg_types=parameter_types,storage=storage,
    argument_tail=argument_tail,
    system=storage.system,
    stack_base=#self.stack,wants_result=wants_result,on_return=on_return,line=0}
  -- A host may explicitly reactivate a completed context and enter another
  -- top-level call. Keep the derived active traversal in historical order;
  -- finished/status remain under the caller's existing control.
  if not parent and self.active_thread_order and not self.threads[self.thread_id].finished
      and not self.active_thread_members[self.thread_id]then
    local id=self.thread_id
    self.active_thread_order[#self.active_thread_order+1]=id
    self.active_thread_members[id]=true
    self.active_threads_dirty=true;self.active_threads_reordered=true
  end
end
local function inherited_slot(view,index)
  while view do
    -- Accept checkpoints written with the former flattened slot list.
    if not view.stack then return view[index]end
    local count=view.top-view.base
    if index<=count then return {bank=view.stack,key=view.top-index+1}end
    index=index-count
    if not view.local_order then
      view.local_order={}
      for key in pairs(view.locals)do
        if type(key)=='number'then view.local_order[#view.local_order+1]=key end
      end
      table.sort(view.local_order)
    end
    count=#view.local_order
    if index<=count then return {bank=view.locals,key=view.local_order[count-index+1]}end
    index=index-count
    if index==1 then return {bank=view.system,key=2802105789}end
    index=index-1
    if index<=#view.args then return {bank=view.args,key=index}end
    index=index-#view.args;view=view.parent
  end
end
function VM:resume(action,result)
  if not action then return end
  if type(action)=='function'then action(self,result);return end
  if action.kind=='push'then
    if action.wants then self:push(result or 0)end
  elseif action.kind=='enter'then
    self:enter(self:load(action.script),action.offset,action.args,action.wants,action.done)
  elseif action.kind=='after_init'then
    local script=self:load(action.script)
    local next_step={kind='enter',script=script.name,offset=script.main}
    if self.after_init then self.after_init(self,next_step)else self:resume(next_step)end
  elseif action.kind=='sequence'then
    action.index=(action.index or 0)+1
    local call=action.calls[action.index]
    if call then
      self:enter(self:load(call.script),call.offset,call.args,false,action)
    else self:resume(action.done,result or 0)end
  elseif action.kind=='event_return'then
    assert(#self.frames==action.depth,'event callback changed suspended frame ownership')
    self.waiting=action.waiting
  elseif action.kind=='host'then
    assert(self.resume_action,'host continuation provider missing')
    self.resume_action(self,action)
    self:resume(action.done,result)
  else self:fail('unknown continuation '..tostring(action.kind))end
end
function VM:begin(name)
  assert(#self.frames==0,'VM already started')
  local script=self:load(name)
  self.entry_script=script.name
  local init=script.function_map[2981858012]
  self.status='running'
  if init then
    self:enter(script,init.offset,{},false,{kind='after_init',script=script.name})
  else self:enter(script,script.main,{},false) end
end
function VM:load_library(name,wants_result)
  local script=self:load(name)
  if self.libraries[script.name] then
    if wants_result then self:push(0) end
    return
  end
  self.libraries[script.name]=true
  self:enter(script,script.main,{},wants_result)
end
function VM:call(hash,args,wants_result,on_return)
  hash=unsigned(hash)
  local fn=self:resolve(hash)
  if not fn and hash==SET_SYSON_SELECT then
    local setter=self:resolve(SELECT_MODE_SET)
    if setter then
      local kind,count=type(args),nil
      if args==nil then count=0
      elseif kind=='number'then count=args
      elseif kind=='table'then count=#args end
      if count~=0 then
        self:fail('$set_syson_select@MENU compatibility requires 0 arguments',wants_result and 'call'or'callp',hash,args)
      end
      -- Enter the real source frame directly, preserving return continuations
      -- and checkpoint identity without inventing a missing-script frame.
      fn,args=setter,{0,_types={0}}
    end
  end
  if not fn then self:fail(string.format('unresolved function %08x',hash),wants_result and 'call'or'callp',hash,args)end
  self:enter(fn.script,fn.offset,args,wants_result,on_return)
end
local clear_table=table.clear
if not clear_table then
  local available,clear=pcall(require,'table.clear')
  if available then clear_table=clear
  else clear_table=function(entries)for key in pairs(entries)do entries[key]=nil end end end
end
function VM:finish()
  local frame=self:frame()
  if #self.stack<frame.stack_base+1 then
    self:fail('return requires a value above frame base')
  end
  local result,result_type=self:pop_typed()
  if frame.return_value~=nil then result,result_type=frame.return_value,frame.return_type end
  for i=frame.handlers and #frame.handlers or 0,1,-1 do
    if frame.handlers[i].kind=='destructor' then
      frame.return_value=result
      frame.return_type=result_type
      local offset=frame.handlers[i].offset
      -- Original 0x43D2B8 consumes the cleanup slot before entering it.
      table.remove(frame.handlers,i)
      self:jump(offset)
      return
    end
  end
  self:truncate_stack(frame.stack_base)
  self.frames[#self.frames]=nil
  local storage=frame.storage
  if storage and #self.frame_storage_pool<32 then
    clear_table(storage.args)
    clear_table(storage.types)
    clear_table(storage.locals)
    clear_table(storage.system)
    clear_table(storage.tail)
    self.frame_storage_pool[#self.frame_storage_pool+1]=storage
  end
  if frame.wants_result then self:push(result,result_type) end
  if frame.on_return then self:resume(frame.on_return,result) end
  if #self.frames==0 then
    local thread=self.threads[self.thread_id]
    if thread.at_end then
      local target=thread.at_end;thread.at_end=nil
      thread.terminate_requested=nil;thread.unwind_depth=nil
      thread.ending_callback=true
      self:enter(self:load(target.script),target.offset,{},false)
      return
    end
    thread.ending_callback=nil;thread.finished=true;self.active_threads_dirty=true
    if self.thread_id==1 and not self.exiting_context then
      if self.restart_on_return then self:exit_context(5)
      else self.status='finished'end
    end
    for _,id in ipairs(self:active_thread_ids())do
      local t=self.threads[id]
      if t.owner==self.thread_id then self:terminate(t.id)end
    end
  end
end
function VM:exec_at(script,offset,args,preserve_globals)
  self:save_thread()
  local active=self:active_thread_ids()
  self.frames,self.stack,self.stack_types,self.waiting={},{},{},nil
  local thread=self.threads[self.thread_id]
  thread.frames,thread.stack,thread.waiting=self.frames,self.stack,nil
  thread.stack_types=self.stack_types
  if not preserve_globals then thread.globals={}end
  thread.areas={};thread.area_defaults={};thread.fontout=nil
  thread.terminate_requested=nil;thread.unwind_depth=nil;thread.finished=nil
  if not self.active_thread_members[self.thread_id]then
    active[#active+1]=self.thread_id;self.active_thread_members[self.thread_id]=true
    self.active_threads_dirty=true;self.active_threads_reordered=true
  end
  self.globals[2]=thread.globals
  self.context_generation=self.context_generation+1
  self:enter(script,offset,args,false)
end
function VM:exec(script,args)
  self:exec_at(script,script.main,args,false)
end
function VM:exec_function(hash,args)
  -- The native context is cleared before resolving this hash. Its PC is
  -- therefore zero: only loaded-script order supplies the fallback target.
  local fn=self.functions[unsigned(hash)]
  if not fn then self:fail(string.format('unresolved function %08x',unsigned(hash)),'exec_function',hash,args)end
  self:exec_at(fn.script,fn.offset,args,true)
end
function VM:exit_context(reason)
  self.exiting_context=true
  self.reset_reason=reason or 5
  for _,id in ipairs(self:active_thread_ids())do self:terminate(id)end
end
function VM:restore_context()
  self.frames,self.stack,self.stack_types,self.waiting={},{},{},nil
  self.thread_id=1;self.next_thread=2;self.schedule_cursor=0;self.thread_order={1}
  self.threads={[1]={id=1,frames=self.frames,stack=self.stack,stack_types=self.stack_types,globals={}}}
  self.active_thread_order=nil;self.active_thread_members=nil;self.thread_positions=nil
  self.active_threads_dirty=nil;self.active_threads_reordered=nil
  self.globals[2]=self.threads[1].globals
  -- Original 0x44E7A0 -> 0x44F2D0 discards volatile banks before restart.
  -- Persistent variables (bank 0) retain progress and player preferences.
  self.globals[1]={}
  self.exiting_context=nil;self.status='running'
  self.context_generation=self.context_generation+1
  local script=self:load(assert(self.entry_script,'entry script missing'))
  local next_step={kind='enter',script=script.name,offset=script.main}
  if self.after_init then self.after_init(self,next_step,self.reset_reason or 5)
  else self:resume(next_step)end
  self.reset_reason=nil
end
function VM:signal(kind,forward_only)
  for depth=#self.frames,1,-1 do
    local frame=self.frames[depth]
    for i=#(frame.handlers or {}),1,-1 do
      local hook=frame.handlers[i]
      local next_row=frame.script.code[frame.index]
      if (hook.kind==kind or hook.kind=='any')and
         (not forward_only or(next_row and hook.offset>next_row[1]))then
        self.waiting=nil
        self.threads[self.thread_id].pending_input={depth=depth,offset=hook.offset,
          stack_size=hook.stack_size or frame.stack_base}
        -- Original scheduler clears all three mouse slots on selection.
        clear_click_handlers(frame)
        return true
      end
    end
  end
  return false
end
function VM:unwind_input()
  local thread=self.threads[self.thread_id]
  local pending=assert(thread.pending_input)
  if #self.frames>pending.depth then self:unwind();return end
  assert(#self.frames==pending.depth,'input handler frame disappeared')
  self:truncate_stack(pending.stack_size)
  thread.pending_input=nil;thread.unwind_depth=nil;self.waiting=nil
  self:jump(pending.offset)
end
local function export_thread(thread)
  local saved={frames={}}
  for k,v in pairs(thread)do if k~='frames'then saved[k]=v end end
  for i,frame in ipairs(thread.frames)do
    assert(type(frame.on_return)~='function','non-serializable VM continuation')
    -- Snapshot tables can outlive the returning frame.
    frame.storage=nil
    local copy={}
    for k,v in pairs(frame)do if k~='script'and k~='index'then copy[k]=v end end
    local row=assert(frame.script.code[frame.index],'checkpoint outside bytecode')
    copy.script=frame.script.name;copy.offset=row[1]
    saved.frames[i]=copy
  end
  return saved
end
function VM:export_state()
  assert(not self.modal_dialog and not self.external_checker,
    'cannot checkpoint while an external owner request is pending')
  self:save_thread()
  local scripts={}
  for _,name in ipairs(self.load_order)do
    scripts[#scripts+1]={name=name,sha256=self.scripts[name].source_sha256}
  end
  local function_sources={}
  if #self.function_sources>#self.load_order then
    for _,source in ipairs(self.function_sources)do
      function_sources[#function_sources+1]={name=source.name,
        directory=not self.scripts[source.name] and source.directory or nil}
    end
  end
  -- Preserve the historical scheduler cursor without traversing every
  -- terminated thread on each page. The finished main/current records
  -- are retained by the save format even when absent from the active list.
  local order=self:active_thread_ids()
  if self.threads[1].finished or self.threads[self.thread_id].finished then order=self.thread_order end
  local threads,thread_order,cursor={},{},0
  for _,id in ipairs(order)do
    local thread=self.threads[id]
    if not thread.finished or id==self.thread_id or id==1 then
      threads[id]=export_thread(thread)
      thread_order[#thread_order+1]=id
      if self.thread_positions[id]<=self.schedule_cursor then cursor=#thread_order end
    end
  end
  return {schema=1,scripts=scripts,threads=threads,thread_id=self.thread_id,
    thread_order=thread_order,next_thread=self.next_thread,schedule_cursor=cursor,
    globals=self.globals,libraries=self.libraries,status=self.status,steps=self.steps,
    unloaded_functions=self.unloaded_functions,function_sources=function_sources,
    entry_script=self.entry_script,exiting_context=self.exiting_context,reset_reason=self.reset_reason,
    numeric_profile=self.numeric_profile,array_3d_legacy_stride=self.array_3d_legacy_stride}
end
function VM:import_state(data)
  assert(data.schema==1 and data.threads[data.thread_id],'invalid VM checkpoint')
  for _,thread in pairs(data.threads)do
    local wait=thread.waiting
    assert(not wait or(wait.kind~='dialog'and wait.kind~='external_checker'),
      'checkpoint contains an unavailable external owner request')
  end
  assert(not data.numeric_profile or data.numeric_profile==self.numeric_profile,
    'checkpoint engine numeric profile changed')
  assert(data.array_3d_legacy_stride==nil or
    data.array_3d_legacy_stride==self.array_3d_legacy_stride,'checkpoint array indexing profile changed')
  self:reset_loaded_scripts()
  self.unloaded_functions=data.unloaded_functions or{}
  for _,record in ipairs(data.scripts)do
    local script=self:load(record.name)
    assert(script.source_sha256==record.sha256,'checkpoint script changed: '..record.name)
  end
  if data.function_sources and #data.function_sources>0 then
    local sources,seen={},{}
    for _,record in ipairs(data.function_sources)do
      local name=record.name
      assert(type(name)=='string'and not seen[name],'invalid checkpoint script order')
      local source=self.function_source_by_name[name]
      if not source then
        local directory=record.directory
        assert(section_library(name)and type(directory)=='string'and #directory%8==0,
          'invalid evicted checkpoint script')
        source={name=name,directory=directory,evictable=true}
        self.function_source_by_name[name]=source
      end
      sources[#sources+1]=source;seen[name]=true
    end
    for _,name in ipairs(self.load_order)do assert(seen[name],'missing checkpoint script order')end
    self.function_sources=sources
  end
  local function import_threads(threads)
  for _,thread in pairs(threads)do
    for _,frame in ipairs(thread.frames)do
      local script=assert(self.scripts[frame.script])
      frame.index=assert(script.positions[frame.offset],'checkpoint source position missing')
      frame.script=script;frame.offset=nil
    end
  end
  end
  import_threads(data.threads)
  self.threads=data.threads;self.thread_order=data.thread_order
  self.active_thread_order=nil;self.active_thread_members=nil;self.thread_positions=nil
  self.active_threads_dirty=nil;self.active_threads_reordered=nil
  self.thread_id,self.next_thread,self.schedule_cursor=data.thread_id,data.next_thread,data.schedule_cursor
  self.globals,self.libraries=data.globals,data.libraries
  self.status,self.steps=data.status,data.steps
  self.entry_script=data.entry_script or self.entry_script;self.exiting_context=data.exiting_context
  self.reset_reason=data.reset_reason
  self.context_generation=self.context_generation+1
  self.problem=nil;self.trace_count=0;self.trace_head=0
  for i=1,#self.trace do self.trace[i]=nil end
  self.current_offset=nil;self.last_syscall=nil
  local thread=self.threads[self.thread_id]
  self.frames,self.stack,self.waiting=thread.frames,thread.stack,thread.waiting
  thread.stack_types=thread.stack_types or {};self.stack_types=thread.stack_types
  self.globals[2]=thread.globals
end
local function variable(self,decoded,hash,offset)
  local scope,vartype=decoded.scope,decoded.vartype
  if vartype>5 then self:fail('unsupported variable type '..vartype) end
  if scope==3 then
    local frame=self:frame()
    if offset==-1 and hash==2802105789 then return frame.system,hash,vartype end
    if offset<=-2 then
      local index=-offset-1
      if index>#frame.args then
        local inherited=inherited_slot(frame.argument_tail,index-#frame.args)
        if inherited then return inherited.bank,inherited.key,vartype end
      end
      return frame.args,index,vartype
    end
    if offset<0 then self:fail('invalid local offset '..offset) end
    return frame.locals,offset,vartype
  end
  if scope>2 then self:fail('invalid variable scope '..scope) end
  return self.globals[scope],hash,vartype
end
function VM:variable(flags,hash,offset)
  return variable(self,self:flags(flags),hash,offset)
end
local function slot(self,decoded,hash,offset,element)
  local bank,key,vartype=variable(self,decoded,hash,offset)
  local owner
  if bank[key]==nil then
    -- Parameters and allocated locals must exist. Global defaults are typed.
    if decoded.scope==3 then self:fail('unallocated local/argument '..offset) end
    bank[key]=default(element and vartype+3 or vartype)
  end
  if element then
    local array=bank[key]
    owner=array
    if type(array)~='table' or array.kind~='array' then self:fail('array variable required') end
    local dimensions=decoded.dimensions
    local shape=array.dims
    if array.native_dimensions and #shape==3 and dimensions>0 then
      shape={}
      for i=1,dimensions do shape[i]=array.dims[3-dimensions+i]end
    end
    if dimensions==0 or #shape~=dimensions then self:fail('array dimensionality mismatch') end
    local third=dimensions==3 and self:pop()or nil
    local second=dimensions>=2 and self:pop()or nil
    local first=self:pop()
    local flat=0
    for i=1,dimensions do
      local index=i==1 and first or i==2 and second or third
      if type(index)~='number' or index%1~=0 then self:fail('nonintegral array index')end
      if shape[i]<=0 then self:fail('array dimension is empty')end
      -- Original 0x43A590 wraps every coordinate by its dimension, adding
      -- the dimension for negative remainders. -1 addresses the last item.
      index=index%shape[i]
      if self.array_3d_legacy_stride and dimensions==3 then
        flat=flat+index*(i==1 and shape[2]or i==2 and shape[3]or 1)
      else flat=flat*shape[i]+index end
    end
    bank,key,vartype=array.values,flat,array.element_type
    if bank[key]==nil then bank[key]=default(vartype) end
  end
  return bank,key,vartype,owner
end
function VM:slot(flags,hash,offset,element)
  return slot(self,self:flags(flags),hash,offset,element)
end
function VM:jump(offset)
  local index=self:frame().script.positions[offset]
  if not index then self:fail('jump target missing: '..tostring(offset)) end
  self:frame().index=index
end
function VM:binary(op,a,b,t)
  local result
  local comparison=COMPARISONS[op]
  if t=='r'and comparison then
    -- Newer SSE builds compare after converting both operands to binary32;
    -- older x87 builds retain integer precision and treat unordered flags
    -- as true for <=, < and ==. These are observable engine differences.
    if self.numeric_profile=='sse32'then a,b=f32(a),f32(b)end
    if a~=a or b~=b then
      if self.numeric_profile=='x87'then
        return op=='clt'and -1 or(op=='cle'or op=='ceq')and 1 or 0
      end
      return op=='cne'and 1 or 0
    end
  end
  if t=='s' and COMPARISONS[op] then
    local compare=self.string_ops and self.string_ops.compare
    if compare then a,b=compare(a,b),0 else a,b=a:lower(),b:lower() end
  end
  if op=='add' then result=t=='s' and (a..b) or a+b
  elseif op=='sub' then result=a-b
  elseif op=='mul' then
    if t=='i' then
      -- Avoid loss of low bits in Lua doubles on 32x32 multiplication.
      local ua,ub=unsigned(a),unsigned(b)
      result=(ua%65536)*(ub%65536)+
        (((math.floor(ua/65536)*(ub%65536)+(ua%65536)*math.floor(ub/65536))%65536)*65536)
    else result=a*b end
  elseif op=='div' or op=='rem' then
    if t=='i'and a==-2147483648 and b==-1 then self:fail('signed division overflow')end
    if b==0 then
      if op=='rem'then return 0 end
      if t=='i'then return signed(a*10000)end
    end
    -- Original real division substitutes 0.00001 for a zero divisor.
    -- The x87 comparison also takes this path for a NaN divisor.
    if t=='r'and(b==0 or(self.numeric_profile=='x87'and b~=b))then b=0.00001 end
    local quotient=a/b
    if op=='rem' then result=a-trunc(quotient)*b
    else result=t=='i' and trunc(quotient) or quotient end
  elseif op=='cle' then return bool(a<=b)
  elseif op=='clt' then return (t=='r'and -1 or 1)*bool(a<b)
  elseif op=='cge' then return (t~='s'and -1 or 1)*bool(a>=b)
  elseif op=='cgt' then return bool(a>b)
  elseif op=='ceq' or op=='cne' then
    if type(a)=='table' or type(b)=='table' then self:fail('array comparison semantics unverified') end
    return bool((a==b)==(op=='ceq'))
  elseif op=='andl' then return bool(truth(a) and truth(b))
  elseif op=='orl' then return bool(truth(a) or truth(b))
  elseif op=='and' or op=='or' or op=='xor' then return bitop(a,b,op)
  elseif op=='shl' then
    if shift_left then return shift_left(a,b) end
    local shift=unsigned(b)%32
    result=(unsigned(a)%2^(32-shift))*2^shift
  elseif op=='shr' then
    if shift_right then return shift_right(a,b) end
    return math.floor(signed(a)/2^(unsigned(b)%32))
  else self:fail('unsupported operator '..op) end
  if t=='i' then return signed(result) end
  if t=='r' then return f32(result) end
  return result
end
function VM:integer(value)
  -- cvttss2si returns INT_MIN for non-finite/out-of-range input. Older
  -- _ftol2 truncates to signed 64 bits, then retains the low 32 bits.
  if self.numeric_profile=='x87'then
    if value~=value or value>=9223372036854775808 or value< -9223372036854775808 then return 0 end
  elseif value~=value or value>=2147483648 or value< -2147483648 then return -2147483648 end
  return signed(trunc(value))
end
function VM:step()
  local frame=self:frame()
  if not frame then self.status='finished';return false end
  local script=frame.script
  local cache=script.execution_code
  local row
  if cache then
    if script.execution_ways==1 then row=cache[frame.index]or script.code[frame.index]
    else
      local mask=script.execution_mask
      local set=band and mask and band(frame.index-1,mask)or(frame.index-1)%script.execution_sets
      local slot=set*2+1
      if script.execution_indices[slot]==frame.index then row=cache[slot]
      elseif script.execution_indices[slot+1]==frame.index then row=cache[slot+1]
      else row=script.code[frame.index]end
    end
  else row=script.code[frame.index]end
  if not row then self:fail('execution beyond script') end
  local spec=self.opcodes[row[2]]
  if not spec then self:fail('opcode description missing') end
  if self.before_instruction and self.before_instruction(self,spec[1],row)then return false end
  self.current_offset=row[1]
  frame.index=frame.index+1
  local name=spec[1]
  local decoded=self.dispatch[row[2]]
  self.steps=self.steps+1
  if self.stats_enabled then
    self.opcode_counts[name]=(self.opcode_counts[name] or 0)+1
  end
  local limit=self.trace_limit and self.trace_limit>0 and trace_buffer(self)
  if limit then
    self.trace_head=self.trace_head%limit+1
    local slot=self.trace_slots[self.trace_head]
    slot.script=frame.script.name;slot.offset=row[1];slot.opcode=name
    self.trace_count=math.min(self.trace_count+1,limit)
    self.trace[self.trace_head]=slot
  end
  if name=='line' then
    frame.line=row[3]>=32768 and row[3]-65536 or row[3]
    if self.line_changed then self.line_changed(self,frame)end
  elseif name=='argcheck' then
    if #frame.args<#row[3] then self:fail('not enough function arguments') end
    for i,t in ipairs(row[3]) do
      local actual=frame.arg_types and frame.arg_types[i]or value_type(frame.args[i])
      if actual~=t then
        self:fail(string.format('argument type mismatch at %d: expected %d, got %d',i,t,actual))
      end
    end
  elseif name=='alloca' then
    for i,t in ipairs(row[3]) do frame.locals[i-1]=default(t) end
  elseif name=='ldc.i' or name=='ldc.r' or name=='ldstr' then
    self:push(row[3],name=='ldc.r'and 1 or name=='ldstr'and 2 or 0)
  elseif name=='pop' then self:pop()
  elseif name=='ret' then self:finish()
  elseif name=='call' or name=='callp' then
    local count=row[5]
    if count>#self.stack-frame.stack_base then self:fail('operand stack underflow')end
    self:call(row[3],count,name=='call')
  elseif name=='syscall' or name=='syscallp' then
    self.syscall_count=self.syscall_count+1
    local args=self:arguments(row[4])
    if self.stats_enabled then
      local key=self.syscall_keys[row]
      if not key then
        key=string.format('%08x/%d/%s',row[3],row[4],name)
        self.syscall_keys[row]=key
      end
      self.syscall_counts[key]=(self.syscall_counts[key] or 0)+1
    end
    if self.capture_syscall then self.last_syscall={hash=row[3],args=args,opcode=name}end
    local value,deferred,kind=self.syscall(self,row[3],args,name=='syscall')
    if name=='syscall' and not deferred then self:push(value,kind) end
  elseif name=='br' then self:jump(row[3])
  elseif name=='brtrue' or name=='brfalse' then
    local value,kind=self:pop_typed()
    local condition=truth(value)
    if kind==1 and value~=value and self.numeric_profile=='x87'then condition=false end
    if condition==(name=='brtrue') then self:jump(row[3]) end
  elseif name=='switch' then
    local index=self:pop()
    if index%1~=0 then self:fail('nonintegral switch index') end
    if #row[3]==0 then self:fail('empty switch table')end
    -- The final table entry is the original default, including negative
    -- selectors. It is not a fall-through after the jump table.
    if index<0 or index>=#row[3]then index=#row[3]-1 end
    self:jump(row[3][index+1])
  elseif name=='br.case' then
    local value,kind=self:pop_typed()
    self.globals[2][0x11f91fd3]=value;self.threads[self.thread_id].case_type=kind
    self:jump(row[3])
  elseif name=='bne.case' or name=='bge.case' or name=='ble.case' or
         name=='blt.case' or name=='bgt.case' then
    local value=self.stack[#self.stack];local a=self.globals[2][0x11f91fd3]
    if a==nil then self:fail('case selector missing') end
    if value==nil then self:fail('case comparison operand missing')end
    local kind=self.stack_types[#self.stack]or value_type(value)
    local operation=CASE_OPERATIONS[name]
    local selector_type=self.threads[self.thread_id].case_type or value_type(a)
    if kind<=1 and selector_type<=1 then a=raw_number(a,selector_type,kind)end
    if kind==2 and operation~='cne'and not self.case_string_relations then
      self:fail('original engine does not define string relational case instructions')
    end
    local yes
    if kind==1 and(a~=a or value~=value)then
      yes=self.numeric_profile=='sse32'or name=='bge.case'or name=='bgt.case'
    else yes=self:binary(operation,a,value,KIND_TAGS[kind+1])~=0 end
    if yes then self:jump(row[3]) end
  elseif name=='ld' or name=='ldelem' then
    local flags=self:flags(row[3])
    local bank,key,t=slot(self,flags,row[4],row[5],name=='ldelem')
    local value=bank[key];local modifier=flags.modifier
    if modifier~=0 then
      if modifier>4 then self:fail('invalid reserved load modifier '..modifier)end
      if t>1 then self:fail('unsupported nonnumeric load modifier')end
      local updated=value+((modifier==1 or modifier==3)and 1 or -1)
      updated=t==1 and f32(updated)or signed(updated)
      bank[key]=updated
      if flags.scope==0 and self.persistent_changed then self.persistent_changed()end
      if modifier<=2 then value=updated end
    end
    local invert=flags.invert
    if invert==1 then value=t==1 and f32(-value) or signed(-value)
    elseif invert==2 and t==0 then value=bool(not truth(value))
    elseif invert==3 and t==0 then value=signed(4294967295-unsigned(value)) end
    local kind=t
    if flags.scope==3 and row[5]<=-2 and frame.arg_types then
      kind=frame.arg_types[-row[5]-1]or kind
    end
    if t==0 and(invert==2 or invert==3)then kind=0 end
    self:push(value,kind)
  elseif decoded.store then
    local element=decoded.element
    local flags=self:flags(row[3])
    local bank,key,t,array=slot(self,flags,row[4],row[5],element)
    local previous=bank[key]
    local value,source_type=self:pop_typed()
    local source_value=value
    local operation=decoded.store_operation
    local expression
    if element then
      local operand=t<=1 and raw_number(value,source_type,t)or value
      if operation=='add'and t==1 then
        value=operand -- Original floating array-add opcode performs assignment.
      elseif operation=='mul'and t==1 then
        value=f32(bank[key]*f32(raw_number(source_value,source_type,0)))
      elseif operation=='div'and t==1 and operand==0 then
        value=f32(bank[key]*10000)
      elseif operation then value=self:binary(operation,bank[key],operand,KIND_TAGS[t+1])
      else value=operand end
      -- Most array compound handlers leave the RHS slot untouched. Integer
      -- multiplication is the exception: it publishes its computed value.
      if operation=='mul'and t==0 then expression=raw_number(value,t,source_type)
      elseif operation=='add'and t==2 then expression=value
      else expression=source_value end
    elseif operation then
      local operand=t<=1 and raw_number(value,source_type,t)or value
      if operation=='rem'and operand==0 then value=bank[key];expression=0
      else
        value=self:binary(operation,bank[key],operand,KIND_TAGS[t+1])
        expression=t<=1 and raw_number(value,t,source_type)or value
      end
    else
      if t==0 then value=self:integer(value) elseif t==1 then value=f32(value)end
      expression=value;source_type=t
    end
    bank[key]=value
    if array then array.revision=(array.revision or 0)+1 end
    if flags.scope==0 and previous~=value and self.persistent_changed then self.persistent_changed()end
    local discard=decoded.discard
    if not discard then self:push(expression,source_type) end
  elseif name=='notl' then self:push(bool(not truth(self:pop())))
  elseif name=='not' then self:push(signed(4294967295-unsigned(self:pop())))
  elseif name=='neg.i' then self:push(signed(-self:pop()))
  elseif name=='neg.r' then self:push(f32(-self:pop()),1)
  elseif name=='conv.i' then self:push(self:integer(self:pop()))
  elseif name=='conv.r' then self:push(f32(self:pop()),1)
  elseif decoded.array_compare then
    -- Original 0x43BB90 / 0x43CE30 compare the array object addresses,
    -- release both operands and push an integer; contents are not compared.
    local b,a=self:pop(),self:pop()
    if type(a)~='table'or type(b)~='table'or a.kind~='array'or b.kind~='array'then
      self:fail('array comparison requires array operands')
    end
    self:push(bool((a==b)==(name:sub(1,3)=='ceq')))
  elseif decoded.nop then -- documented no-op opcodes only
  elseif name=='bsel.4' then
    -- Original 0x439E23 stores one destination in frame+0x20. It is
    -- separate from mouse hooks and from the return/destructor target.
    frame.branch4=row[3]
  elseif name=='bsel.jmp.4' then
    -- Original 0x4407E0 scans inward to outward, changes the first
    -- forward destination, and consumes that slot. An ancestor's PC is
    -- updated in place: its callee continues and returns normally.
    for depth=#self.frames,1,-1 do
      local target=self.frames[depth]
      local next_row=target.script.code[target.index]
      if target.branch4 and next_row and target.branch4>next_row[1]then
        target.index=assert(target.script.positions[target.branch4],'branch4 target missing')
        target.branch4=nil
        break
      end
    end
  elseif decoded.bsel then
    frame.handlers=frame.handlers or {}
    if name=='bsel.clr' then
      -- Original 0x43C810 zeros three mouse slots; repeated clears are valid.
      -- The independent return-cleanup slot must survive this instruction.
      clear_click_handlers(frame)
    else
      local kind=BSEL_KINDS[name]
      if not kind then self:fail('unimplemented event opcode '..name) end
      if kind=='any' then
        for _,button in ipairs(BSEL_ANY_BUTTONS)do
          set_handler(frame,button,row[3],#self.stack)
        end
      else set_handler(frame,kind,row[3],#self.stack)end
    end
  elseif name=='text' or name=='proc' or name=='ctrl' then
    if not self.text_ops then self:fail('text provider missing')end
    self.text_ops.execute(self,name,row[3])
  else
    local operation,t=decoded.operation,decoded.kind
    if not operation then self:fail('unimplemented opcode '..name) end
    local b,a=self:pop(),self:pop()
    local comparison=COMPARISONS[operation]
    self:push(self:binary(operation,a,b,t),t=='r'and not comparison and 1 or nil)
  end
  return true
end
function VM:run(budget,deadline,clock,hard_deadline)
  if self.status=='blocked' or self.status=='finished' then return self.status end
  self.host_budget_exhausted=false
  self.host_transaction_grace=false
  local function budget_expired()
    if not deadline then return false end
    local now=clock()
    if now<deadline then return false end
    if hard_deadline and now<hard_deadline and self.transaction_active and self.transaction_active()then
      self.host_transaction_grace=true
      return false
    end
    self.host_budget_exhausted=true
    return true
  end
  -- Immediate waits surrender a source quantum, not a display frame. Drain
  -- distinct yield sites in this host slice so a prepared scene cannot flash
  -- before the following transition installs its old-picture cover. A repeated
  -- site in the same live call frame is a polling loop: leave it until the
  -- next host tick so input and the cached virtual clock can advance.
  local yield_sites
  self:save_thread()
  for _,id in ipairs(self:active_thread_ids())do
    local t=self.threads[id]
    if t.waiting and t.waiting.kind=='yield'then t.waiting=nil end
  end
  self.waiting=self.threads[self.thread_id].waiting
  local consumed=0
  while consumed<budget do
    -- A native dialog suspends the complete interpreter while the owner
    -- host keeps rendering and servicing its asynchronous UI response.
    if self.modal_dialog or self.external_checker then return 'waiting'end
    -- Source threads may repeatedly yield against the same cached tick.
    -- Bound host CPU time as well as instruction count, preserving all PCs.
    if consumed>0 and budget_expired()then break end
    self:save_thread()
    local id
    local order=self:active_thread_ids()
    local low,high=1,#order
    if high>1 then
      while low<=high do
        local middle=math.floor((low+high)/2)
        if self.thread_positions[order[middle]]<=self.schedule_cursor then low=middle+1
        else high=middle-1 end
      end
    end
    for shift=1,#order do
      local position=(low+shift-2)%#order+1
      local candidate=order[position]
      local t=self.threads[candidate]
      if not t.finished and (#t.frames>0) and (not t.waiting or t.terminate_requested) then
        id=candidate;self.schedule_cursor=self.thread_positions[candidate];break
      end
    end
    if not id then
      if self.exiting_context then
        self:restore_context()
        if self.status=='finished'then return self.status end
      else self:select_thread(1);return 'waiting'end
    else
    -- The current context was saved immediately before the runnable scan.
    if id~=self.thread_id then self:select_thread(id)end
    local generation=self.context_generation
    local quantum,quantum_limit=1,math.min(256,budget-consumed)
    while quantum<=quantum_limit do
      if quantum>1 and quantum%32==1 and budget_expired()then break end
      local executed=0
      if self.threads[id].terminate_requested then self:unwind()
      elseif self.threads[id].pending_input then self:unwind_input()
      else
        if self.native_run and not self.before_instruction and not self.stats_enabled and self.trace_limit==0 then
          local available=quantum_limit-quantum+1
          if deadline then available=math.min(available,32-(quantum-1)%32)end
          executed=self.native_run(self,available)
          if executed>0 then
            self.native_steps=(self.native_steps or 0)+executed
            self.native_batches=(self.native_batches or 0)+1
          end
        end
        if executed==0 then self:step()end
      end
      local used=math.max(1,executed)
      consumed=consumed+used;quantum=quantum+used
      if self.waiting and self.waiting.kind=='yield'then
        local frame=self:frame()
        yield_sites=yield_sites or{}
        local sites=yield_sites[frame]
        if not sites then sites={};yield_sites[frame]=sites end
        if not sites[frame.index]then
          sites[frame.index]=true
          self.waiting=nil
          -- Still return the quantum to the other source threads.
          break
        end
      end
      if generation~=self.context_generation or self.waiting or self.threads[id].finished or self.status=='finished' then break end
    end
    if self.status=='finished' then break end
    end
  end
  if self.status~='blocked' then self:select_thread(1) end
  if(self.host_budget_exhausted or consumed>=budget)and self.status~='finished'then
    self:save_thread()
    self.host_budget_exhausted=false
    for _,id in ipairs(self:active_thread_ids())do
      local thread=self.threads[id]
      if not thread.finished and #thread.frames>0 and(not thread.waiting or thread.terminate_requested)then
        self.host_budget_exhausted=true
        break
      end
    end
  end
  return self.status
end
M.signed=signed;M.unsigned=unsigned;M.f32=f32
M.float_bits=float_bits;M.value_type=value_type
return M
