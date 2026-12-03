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
local function make(bytes,native,profile)
  local script=PUSH_SCRIPT(bytes)
  local v=VM.new{opcodes=OPS,loader=function()return script end,
    native_run=native and NATIVE_RUN or nil,numeric_profile=profile or'sse32',stats_enabled=false,trace_limit=0,
    syscall=function(owner)owner.waiting={kind='yield'};return 0 end}
  v:begin(script.name);return v
end
local checked=0
local native_opcodes={}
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
for _,opcode in ipairs{0x800,0x803,0x82f,0x82c,0x82d,0x82e,0x802,0x1b0,0x1b1,0x210,0x211,0x191,0x1a8,0x1a9}do native_opcodes[opcode]=true end
local opcode_count=0;for _ in pairs(native_opcodes)do opcode_count=opcode_count+1 end
print(string.format('{"status":"passed","state_comparisons":%d,"numeric_profiles":2,"native_opcode_forms":%d,"before_ms":%.6f,"after_ms":%.6f,"native_steps":%.0f,"native_batches":%.0f,"benchmark_steps_per_sample":1000000,"samples":7}',
  checked,opcode_count,first[4],last[4],b.native_steps,b.native_batches))
