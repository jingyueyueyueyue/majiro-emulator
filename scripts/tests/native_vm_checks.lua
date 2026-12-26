local VM=dofile(PROJECT_ROOT..'/player/runtime/majiro_vm.lua')
local OPS=dofile(PROJECT_ROOT..'/player/tables/opcodes.lua')
local CODEC=dofile(PROJECT_ROOT..'/player/runtime/majiro_codec.lua')
local function word(value)return string.char(value%256,math.floor(value/256)%256)end
local function dword(value)
  value=value%4294967296
  return word(value%65536)..word(math.floor(value/65536))
end
local function mjo(code,entry)
  return 'MajiroObjV1.000\0'..dword(0)..dword(0)..dword(1)..dword(7)..dword(entry or 0)..dword(#code)..code
end
local function ins(op,operand)return word(op)..(operand or'')end
local function integer(value)return ins(0x800,dword(value))end
local function real(bits)return ins(0x803,dword(bits))end
local function load(hash,kind)return ins(0x802,word(32+(kind or 0)*256)..dword(hash)..word(65535))end
local function store(hash,kind)return ins(0x210+(kind or 0),word(32+(kind or 0)*256)..dword(hash)..word(65535))end
local function load_local(offset,flags,hash)
  return ins(0x802,word(96+(flags or 0))..dword(hash or 0)..word(offset))
end
local function make(bytes,native,profile)
  local script=PUSH_SCRIPT(bytes)
  local v=VM.new{opcodes=OPS,loader=function()return script end,
    native_run=native and NATIVE_RUN or nil,numeric_profile=profile or'sse32',stats_enabled=false,trace_limit=0,
    syscall=function(owner)owner.waiting={kind='yield'};return 0 end}
  v:begin(script.name);return v
end
local checked=0
local native_opcodes={}
-- Transaction and scheduling A/B tests also load archived native decoders.
if EXPECT_GRACE~=false and CURRENT_FEATURES~=false then
  for _,bad in ipairs{ins(0xffff),ins(0x800,'\0')}do
    local ok,why=pcall(PUSH_SCRIPT,mjo(integer(1)..bad))
    assert(not ok and tostring(why):find('.mjo',1,true)and tostring(why):find('offset 0x6',1,true),tostring(why))
  end
  local text=ins(0x840,word(6)..'hello\0')
  local prefix=text..string.rep(integer(0),126)..ins(0x83a,word(17))
  local tail=text..ins(0x83a,word(65535))
  local bytes=mjo(prefix..tail..text..ins(0x82b))
  local script=PUSH_SCRIPT(bytes)
  local offsets={[0]='before-line',[#prefix]='first-text',[#prefix+1]='unknown',
    [#prefix+#tail]='negative-line'}
  local matches,line,next_row=script.readmark_slice(script.code,1,#bytes,offsets)
  assert(not next(matches)and line==17 and next_row==129)
  matches,line,next_row=script.readmark_slice(script.code,next_row,#bytes,offsets,line)
  assert(not next_row and line==-1 and matches['first-text']==17 and matches['negative-line']==-1)
  assert(not matches.unknown and not next(script.execution_code),'migration decoded the instruction cache')
  local limited=script.readmark_slice(script.code,129,#prefix,offsets,17)
  assert(limited['first-text']==17 and not limited['negative-line'])
  local staged=VM.stage_script(script,CODEC)
  assert(staged~=script and staged.positions~=script.positions)
  assert(staged.positions[#prefix]==129 and not rawget(script.positions,#prefix))
  assert(not next(script.execution_code),'resolving a native offset decoded text')
  assert(staged.code[129][3]=='hello'and staged.execution_code[129]==staged.code[129])
  assert(staged.execution_indices[129]==129)
  script:materialize()
  assert(not script.readmark_slice and type(script.code)=='table')
  local mutable=VM.stage_script(script,CODEC)
  mutable.code[129][3]='translated'
  assert(script.code[129][3]=='hello' and staged.code[129][3]=='hello')

  -- The line cache optimizes only its own callback. Replacing the hook or
  -- restoring a profile must take effect on the very next native batch.
  do
    local progress=dofile(PROJECT_ROOT..'/player/runtime/majiro_progress.lua')
    local state={}
    progress.track(state)
    local hooks,info=progress.install_readmarks(function()end,state,{},{})
    local line=ins(0x83a,word(65535))
    local v=make(mjo(string.rep(line,6)..ins(0x82b)),true)
    local frame=v:frame()
    frame.script.line_count=9
    v.line_changed=hooks.line_changed
    v.native_readmarks=info
    assert(NATIVE_RUN(v,2)==1 and frame.line==-1 and state.current_line_read==false)
    assert(NATIVE_RUN(v,2)==2 and frame.native_line_read and state.current_line_read)
    local observed=0
    v.line_changed=function(owner,current)
      observed=observed+1
      assert(current.line==-1 and owner==v and current==frame)
    end
    assert(NATIVE_RUN(v,2)==1 and observed==1,'custom line callback skipped')
    v.line_changed=hooks.line_changed
    state.progress.lines={}
    assert(NATIVE_RUN(v,2)==1 and state.current_line_read==false)
    v.thread_id=2
    assert(NATIVE_RUN(v,1)==1 and not state.current_line_read)
    v.capture_syscall=false
    local retained=v:arguments(0)
    retained[1],retained._types[1]=42,0
    local fresh=v:arguments(0)
    assert(#fresh==0 and not next(fresh._types),'empty syscall arguments leaked')
  end

  -- Distinct functions with a duplicate hash keep their original order
  -- inside the sorted directory. Enumeration still uses disk order.
  local code=integer(1)..integer(2)..ins(0x82b)
  local disk=dword(20)..dword(6)..dword(10)..dword(0)..dword(20)..dword(12)
  local many=PUSH_SCRIPT('MajiroObjV1.000\0'..dword(0)..dword(0)..dword(3)..disk..dword(#code)..code)
  assert(many.function_directory==dword(10)..dword(0)..dword(20)..dword(6)..dword(20)..dword(12))
  assert(many.functions[1][1]==20 and many.functions[2][1]==10 and many.functions[3][2]==12)

  -- PC saves bind the same script through the live VM, frames and readmarks.
  -- The compact instruction userdata supports numeric indexing, not ipairs.
  local pc=dofile(PROJECT_ROOT..'/player/runtime/majiro_pc_save.lua')
  local hash=0xf1234567
  local function assignment(flags)return ins(0x1b0,word(flags)..dword(hash)..word(65535))end
  local prefix=text..assignment(32)
  local program=prefix..assignment(0)..text..assignment(0)
  local compact=PUSH_SCRIPT(mjo(program..ins(0x82b)))
  local loads,imports=0,0
  local options={source_identity='fixture',decode_bytes=function(raw)return raw end}
  local mock={globals={[0]={[hash]=17}},loader=function(name)
    loads=loads+1;assert(name:lower()==compact.name:lower());return compact
  end,export_state=function()return {scripts={{name=compact.name}}}end}
  local system={state={sprites={[17]=true},pages={},persist_changed=function()end},saves={}}
  system.saves.plan_native_import=function(_,_,manifest)
    local binding=assert(manifest.resource_globals[1])
    assert(binding.script==compact.name and binding.offset==#prefix and binding.kind=='sprite')
    assert(manifest.scripts[compact.name:lower()].sha256==compact.source_sha256)
    return manifest
  end
  system.saves.import_native=function()imports=imports+1 end
  local encoded=compact.name:upper():gsub('.',function(c)return string.format('%02x',c:byte())end)
  local frame={script_bytes_hex=encoded,fields={0,0,0,0,0,#program,0,0,0,#prefix}}
  local story={frames={frame,frame}}
  local marks={records={{script_bytes_hex=encoded,line_count=compact.line_count}}}
  local profile={variables={{hash='f1234567',native_type=0,value=65536}}}
  local function resume(exe)
    loads=0;pc.resume(options,system,mock,story,profile,marks,exe or string.rep('a',64))
    assert(loads==1)
  end
  assert(type(compact.code)=='userdata')
  resume()
  assert(imports==1 and not next(compact.execution_code),'PC binding decoded unrelated text')
  for _,field in ipairs{1,6,7,8,9,10}do
    local saved=frame.fields[field];frame.fields[field]=1
    assert(not pcall(resume)and imports==1);frame.fields[field]=saved
  end
  marks.records[1].line_count=compact.line_count+1
  assert(not pcall(resume)and imports==1)
  marks.records[1].line_count=compact.line_count
  assert(not pcall(resume,'invalid')and imports==1)
  compact:materialize()
  assert(not compact.positions and not compact.global_assignments)
  resume()
  compact.positions={[0]=1} -- partial position caches on older scripts
  resume()
  frame.fields[10]=1
  assert(not pcall(resume)and imports==3)

  local writer=dofile(PROJECT_ROOT..'/player/runtime/majiro_pc_writer.lua')
  local head=ins(0x829,word(0))
  local body=head..text..load(hash,1)
  local saved_script=PUSH_SCRIPT(mjo(body..ins(0x82b)))
  local saved_frame={script=saved_script.name,offset=#body,stack_base=0,locals={}}
  local thread={frames={saved_frame},stack={},stack_types={},globals={}}
  local point={vm={threads={thread},thread_id=1,globals={[1]={[hash]=3}}},
    state={savepoint={},media={channels={}}}}
  local owner={scripts={[saved_script.name]=saved_script},function_entry=function()return 0 end}
  local settings={cp932=function(value)return value end,modules=function()return VM end}
  local function write()return writer.story(settings,owner,point,'MajiroSavV1.104')end
  local packed=write()
  assert(not saved_script.execution_code[2],'writer decoded unrelated dialogue')
  assert(pc.story(packed,'fixture').frames[1].fields[1]==#body)
  saved_script:materialize()
  assert(not saved_script.positions and not saved_script.pc_type_hints and write()==packed)
  saved_frame.offset=1
  assert(not pcall(write),'writer accepted invalid instruction offset')
end
local function equal_state(a,b)
  local left,right=CODEC.encode(a:export_state()),CODEC.encode(b:export_state())
  if left~=right then
    local at=1;while at<=math.min(#left,#right)and left:sub(at,at)==right:sub(at,at)do at=at+1 end
    error('native state differs at '..checked..' byte '..at..' before='..left:sub(math.max(1,at-70),at+100)..' after='..right:sub(math.max(1,at-70),at+100))
  end
  assert(a.current_offset==b.current_offset,'current instruction offset differs')
  assert(CODEC.encode(a.last_syscall)==CODEC.encode(b.last_syscall),'last syscall differs')
end
local function compare(code,profile,budgets,entry,prepare)
  local bytes=mjo(code,entry)
  local a,b=make(bytes,false,profile),make(bytes,true,profile)
  if prepare then prepare(a);prepare(b)end
  for _,budget in ipairs(budgets or{1,2,7,31,257,17})do
    local ok1,why1=pcall(a.run,a,budget);local ok2,why2=pcall(b.run,b,budget)
    assert(ok1==ok2 and(ok1 or why1==why2),'error semantics differ: '..tostring(why1)..' / '..tostring(why2))
    equal_state(a,b);checked=checked+1
    if not ok1 or a.status=='finished'then break end
  end
  return b
end
for _,profile in ipairs{'sse32','x87'}do
  local unary={0x190,0x198,0x1a0,0x1a1,0x83e,0x83f}
  for _,opcode in ipairs(unary)do
    native_opcodes[opcode]=true
    for _,value in ipairs{0,1,-1,2147483647,-2147483648}do
      compare(integer(value)..ins(opcode)..ins(0x82b),profile)
    end
  end
  local binary={0x100,0x101,0x108,0x109,0x110,0x118,0x119,0x120,0x121,0x128,0x130,
    0x138,0x139,0x140,0x141,0x148,0x149,0x150,0x151,0x158,0x159,0x160,0x161,0x168,0x170,0x178,0x180,0x188}
  for _,opcode in ipairs(binary)do
    native_opcodes[opcode]=true
    for _,pair in ipairs{{0,0},{1,2},{-7,3},{2147483647,2147483647},{-2147483648,-1},{16777217,16777216},{-1,33}}do
      compare(integer(pair[1])..integer(pair[2])..ins(opcode)..ins(0x82b),profile,{1,2,3,7})
    end
  end
  for _,bits in ipairs{0,2147483648,1,8388607,2139095040,4286578688,2143289344,1065353216}do
    for _,op in ipairs{0x101,0x109,0x119,0x121,0x139,0x141,0x149,0x151,0x159,0x161}do
      compare(real(bits)..real(1065353216)..ins(op)..ins(0x82b),profile,{3,2})
    end
    compare(real(bits)..ins(0x83e)..ins(0x83f)..ins(0x82b),profile,{1,3,2})
    for _,branch in ipairs{0x82d,0x82e}do
      compare(real(bits)..ins(branch,dword(6))..integer(19)..integer(27)..ins(0x82b),profile,{2,1,4})
    end
  end
  for _,binary_op in ipairs{0x101,0x109,0x119,0x121}do
    for _,bits in ipairs{0,2143289344,4286578688,1,2147483649}do
      compare(real(1065353216)..real(bits)..ins(binary_op)..ins(0x82b),profile,{2,2})
    end
  end
  for _,bits in ipairs{1,2147483649,2139095039,3472883712}do
    compare(real(bits)..ins(0x1a1)..ins(0x83f)..ins(0x82b),profile,{1,3})
  end
  local code=integer(2147483647)..integer(7)..ins(0x118)..store(123)..load(123)..ins(0x83f)..store(124,1)..load(124,1)..ins(0x82b)
  compare(code,profile,{4,1,2,20})
  compare(integer(19)..ins(0x1b0,word(32)..dword(125)..word(65535))..ins(0x83f)..
    ins(0x1b1,word(288)..dword(126)..word(65535))..ins(0x191)..ins(0x1a8)..ins(0x1a9)..ins(0x82b),profile,{3,5})
  compare(ins(0x83f)..ins(0x82b),profile,{1,2},nil,function(v)v:push(1,1)end)
  compare(ins(0x190)..ins(0x82b),profile,{1,2},nil,function(v)v:push('')end)
  local local_code=ins(0x829,word(1)..string.char(0))..integer(99)..ins(0x210,word(96)..dword(0)..word(0))..
    ins(0x802,word(96)..dword(0)..word(0))..ins(0x82b)
  compare(local_code,profile,{1,1,8})
  local boundary=integer(5)..ins(0x83a,word(17))..ins(0x835,dword(1)..word(0))..
    ins(0x80f,dword(7)..dword(0)..word(0))..ins(0x82b)..integer(33)..ins(0x82b)
  compare(boundary,profile,{9,1,10},32,function(v)v.line_changed=function(owner,frame)owner.globals[1][91]=frame.line end end)
  compare(ins(0x118)..ins(0x82b),profile,{1},nil,function(v)v:push(17)end)
  local bytes=mjo(integer(2)..integer(3)..ins(0x118)..ins(0x82b))
  for _,flag in ipairs{'stats_enabled','before_instruction','trace_limit'}do
    local v=make(bytes,true,profile)
    if flag=='stats_enabled'then v.stats_enabled=true
    elseif flag=='trace_limit'then v.trace_limit=4
    else v.before_instruction=function()return false end end
    assert(NATIVE_RUN(v,3)==0 and v.steps==0,'native bypassed '..flag)
    v:run(3);assert(not v.native_steps)
  end
  local patched=make(bytes,true,profile)
  patched:frame().script:materialize();assert(NATIVE_RUN(patched,3)==0)
  patched:run(3);assert(not patched.native_steps)
  -- Context switching, call argument ownership and codec restore keep the
  -- same public state with native execution enabled in the restored VM.
  local threaded=mjo(integer(2)..ins(0x835,dword(1)..word(0))..ins(0x82c,dword(-20)))
  local a,b=make(threaded,false,profile),make(threaded,true,profile)
  a:spawn(7,{},false);b:spawn(7,{},false)
  for _,budget in ipairs{1,7,256,3,19}do a:run(budget);b:run(budget);equal_state(a,b);checked=checked+1 end
  local restored=make(threaded,true,profile)
  restored:import_state(CODEC.decode(CODEC.encode(b:export_state())))
  for _,budget in ipairs{13,257,1}do a:run(budget);restored:run(budget);equal_state(a,restored);checked=checked+1 end
  local argument=integer(19)..ins(0x80f,dword(7)..dword(0)..word(1))..ins(0x82b)..
    ins(0x836,word(1)..string.char(0))..ins(0x802,word(96)..dword(0)..word(65534))..integer(2)..ins(0x100)..ins(0x82b)
  compare(argument,profile,{3,1,17},20)
  local explicit_type=compare(load_local(-2)..ins(0x82b),profile,{1,1},nil,function(v)
    v:frame().args[1],v:frame().arg_types[1]=19,1
  end)
  assert(explicit_type.native_steps==1,'numeric argument did not enter native execution')
  local default_type=compare(load_local(-2,256)..ins(0x82b),profile,{1,1},nil,function(v)
    v:frame().args[1]=19
    v:frame().arg_types=nil
  end)
  assert(default_type.native_steps==1,'numeric argument without explicit type did not execute')
  local inherited=integer(19)..ins(0x80f,dword(7)..dword(0)..word(0))..ins(0x82b)..
    load_local(-2)..ins(0x82b)
  local fallback=compare(inherited,profile,{2,1,10},20)
  assert(fallback.native_steps==1,'inherited caller argument bypassed Lua')
  for _,code in ipairs{load_local(-1,0,2802105789),load_local(-1),load_local(-3),load_local(-2,1),
    load_local(-2,8),load_local(-2,512),ins(0x210,word(96)..dword(0)..word(-2))}do
    local setup=function(v)
      v:frame().args[1],v:frame().arg_types[1]=19,0
      v:push(23)
    end
    local v=make(mjo(code..integer(0)..ins(0x82b)),true,profile)
    setup(v)
    local before=CODEC.encode(v:export_state())
    assert(NATIVE_RUN(v,3)==0 and before==CODEC.encode(v:export_state()),'unsupported argument access changed VM state')
    compare(code..integer(0)..ins(0x82b),profile,{1,1,1},nil,setup)
  end
  local non_number=compare(load_local(-2)..ins(0x82b),profile,{1,1},nil,function(v)
    v:frame().args[1],v:frame().arg_types[1]='19',2
  end)
  assert(not non_number.native_steps,'numeric string bypassed Lua')
  local array_hash=2345
  local function array_store(scope,kind,dimensions,offset)
    return ins(0x2d0+kind,word((dimensions or 1)*2048+scope*32+kind*256)..dword(array_hash)..word(offset or 0))
  end
  local function array_load(scope,kind,dimensions,modifier)
    return ins(0x837,word((dimensions or 1)*2048+scope*32+kind*256+(modifier or 0))..dword(array_hash)..word(0))
  end
  local function array_fixture(kind,shape,revision)
    return {kind='array',element_type=kind,dims=shape,values={},revision=revision}
  end
  for _,scope in ipairs{1,2}do
    for _,kind in ipairs{0,1}do
      for _,index in ipairs{-2147483648,-7,-1,0,1,7,2147483647}do
        local value=kind==0 and integer(-1973)or real(1069547520)
        local setup=function(v)
          v.globals[scope][array_hash]=array_fixture(kind,{3},false)
        end
        local code=value..integer(index)..array_store(scope,kind)..integer(0)..ins(0x82b)
        local v=compare(code,profile,{2,1,2},nil,setup)
        local array=v.globals[scope][array_hash]
        assert(v.native_steps==4 and array.revision==1 and array.values[index%3]==(kind==0 and -1973 or 1.5),
          'wrapped typed array store did not execute natively')
      end
      for _,index in ipairs{-2147483648,-7,0,2147483647}do
        local value=kind==0 and 99 or -1.5
        local setup=function(v)
          local array=array_fixture(kind,{3},9)
          array.values[0]=value
          v.globals[scope][array_hash]=array
        end
        local code=integer(index)..array_load(scope,kind)..ins(0x82b)
        local v=compare(code,profile,{1,1,1},nil,setup)
        local array=v.globals[scope][array_hash]
        assert(v.native_steps==2 and array.revision==9 and array.values[index%3]==(index%3==0 and value or 0),
          'wrapped typed array load did not execute natively')
      end
    end
  end
  local function compare_array_fallback(store_code,setup,prepare)
    local code=store_code..integer(0)..ins(0x82b)
    local v=make(mjo(code),true,profile)
    setup(v)
    prepare(v)
    local before=CODEC.encode(v:export_state())
    assert(NATIVE_RUN(v,1)==0 and before==CODEC.encode(v:export_state()),'array fallback changed VM state')
    compare(code,profile,{1,2},nil,function(vm)
      setup(vm)
      prepare(vm)
    end)
  end
  for _,case in ipairs{
    {array_store(1,0),function()return nil end},
    {array_store(1,0),function()return array_fixture(0,{0})end},
    {array_store(1,0),function()return array_fixture(1,{3})end},
    {array_store(1,0),function()return {kind='array\0',element_type=0,dims={3},values={}} end},
    {array_store(1,0),function()return array_fixture(0,{3},'2')end},
    {array_store(1,0),function()return array_fixture(0,{3})end,true},
    {array_store(1,0,2),function()return array_fixture(0,{3,4})end,false,2},
  }do
    compare_array_fallback(case[1],function(v)v.globals[1][array_hash]=case[2]()end,function(v)
      if case[3]then v:push(1.5,1)else v:push(-1973,0)end
      for i=1,case[4]or 1 do v:push(-i,0)end
    end)
  end
  compare_array_fallback(array_store(0,0),function(v)
    v.globals[0][array_hash]=array_fixture(0,{3},5)
    v.persistent_changed=function()v.globals[1][array_hash]=12345 end
  end,function(v)v:push(1,0);v:push(0,0)end)
  compare_array_fallback(array_store(3,0,1,-2),function(v)
    v:frame().args[1],v:frame().arg_types[1]=array_fixture(0,{3}),3
  end,function(v)v:push(1,0);v:push(0,0)end)
  for _,case in ipairs{
    {array_load(1,0),function()return nil end},
    {array_load(1,0),function()return array_fixture(1,{3})end},
    {array_load(1,0),function()
      local array=array_fixture(0,{3});array.values[0]='19';return array
    end},
    {array_load(1,0,1,1),function()return array_fixture(0,{3})end},
  }do
    compare_array_fallback(case[1],function(v)v.globals[1][array_hash]=case[2]()end,function(v)v:push(0,0)end)
  end

  local switch=ins(0x850,word(3)..dword(8)..dword(12)..dword(16))
  local targets=integer(100)..ins(0x82b)..integer(200)..ins(0x82b)..integer(300)..ins(0x82b)
  for _,value in ipairs{integer(0),integer(1),integer(2),integer(-1),integer(3),real(0x4f000000)}do
    local v=compare(value..switch..targets,profile,{1,1,2})
    assert(v.native_steps==3,'integral switch did not execute natively')
  end
  for _,value in ipairs{real(0x3fc00000),real(0x7fc00000),real(0x7f800000)}do
    local v=compare(value..switch..targets,profile,{1,1})
    assert(v.native_steps==1,'invalid switch bypassed Lua')
  end
  local empty=compare(integer(0)..ins(0x850,word(0))..integer(1)..ins(0x82b),profile,{1,1})
  assert(empty.native_steps==1,'empty switch bypassed Lua')
  local prologue=ins(0x836,word(2)..string.char(0,1))..ins(0x829,word(2)..string.char(1,0))
  local v=compare(prologue..load_local(0,256)..ins(0x82b),profile,{1,1,2},nil,function(vm)
    local frame=vm:frame()
    frame.args[1],frame.args[2]=99,1.5
    frame.arg_types[1]=0
  end)
  assert(v.native_steps==3,'numeric prologue did not execute natively')
  local missing=compare(prologue..integer(0)..ins(0x82b),profile,{1})
  assert(not missing.native_steps,'invalid argument count bypassed Lua')
  local wrongtype=compare(prologue..integer(0)..ins(0x82b),profile,{1},nil,function(vm)
    local frame=vm:frame()
    frame.args[1],frame.args[2]=99,1
    frame.arg_types[1],frame.arg_types[2]=0,0
  end)
  assert(not wrongtype.native_steps,'invalid argument type bypassed Lua')
  local mixed=compare(ins(0x829,word(2)..string.char(0,2))..load_local(0)..ins(0x82b),profile,{1,1,1})
  assert(mixed.native_steps==1,'mixed locals bypassed Lua')
end
local loop=integer(0)..store(17)..load(17)..integer(1)..ins(0x118)..store(17)..ins(0x82c,dword(-34))
local bytes=mjo(loop)
local a,b=make(bytes,false),make(bytes,true)
for i=1,5 do a:run(30000);b:run(30000)end
equal_state(a,b)
local first,last={},{}
for sample=1,7 do
  for _,native in ipairs(sample%2==1 and{false,true}or{true,false})do
    local v=native and b or a
    local begin=os.clock();v:run(1000000);local elapsed=(os.clock()-begin)*1000
    local values=native and last or first;values[#values+1]=elapsed
  end
end
equal_state(a,b)
table.sort(first);table.sort(last)
assert((b.native_steps or 0)>0 and b.native_steps==b.steps,'numeric loop did not use native execution')
for _,native in ipairs{false,true}do
  local v=make(bytes,native);local ticks=0
  local function clock()ticks=ticks+1;return ticks end
  v:run(10000,3,clock)
  assert(v.steps==96 and v.host_budget_exhausted)
end
for _,opcode in ipairs{0x800,0x803,0x82f,0x82c,0x82d,0x82e,0x802,0x1b0,0x1b1,0x210,0x211,0x191,0x1a8,0x1a9,0x2d0,0x2d1,0x837,0x829,0x836,0x850}do native_opcodes[opcode]=true end
local opcode_count=0;for _ in pairs(native_opcodes)do opcode_count=opcode_count+1 end
print(string.format('{"status":"passed","state_comparisons":%d,"numeric_profiles":2,"native_opcode_forms":%d,"before_ms":%.6f,"after_ms":%.6f,"native_steps":%.0f,"native_batches":%.0f,"benchmark_steps_per_sample":1000000,"samples":7}',
  checked,opcode_count,first[4],last[4],b.native_steps,b.native_batches))
