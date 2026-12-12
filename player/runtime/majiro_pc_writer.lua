-- Windows Majiro V1.102–V1.105. The original uses zero-based byte offsets,
-- three typed value banks and one shared pool for each saved file.
local M={}
local function u32(n)
  assert(type(n)=='number'and n%1==0,'invalid PC integer')
  n=n%4294967296
  return string.char(n%256,math.floor(n/256)%256,math.floor(n/65536)%256,math.floor(n/16777216))
end
local function fixed(s,length)
  assert(type(s)=='string'and #s<length and not s:find('\0',1,true),'PC name too long')
  return s..string.rep('\0',length-#s)
end
local function keys(t)
  local result={}
  for k in pairs(t)do result[#result+1]=k end
  table.sort(result)
  return result
end

local function bank_writer(encode,types)
  local pool,strings,arrays,rows={},{},{},{}
  local size=0
  local function append(data)
    local offset=size
    size=size+#data
    assert(size<=16*1024*1024,'PC object pool exceeds limit')
    pool[#pool+1]=data
    return offset
  end
  local function text(value)
    if strings[value]then return strings[value]end
    local raw=encode(value)
    assert(not raw:find('\0',1,true),'PC string contains NUL')
    local offset=append(u32(1)..u32(size)..u32(#raw+1)..raw..'\0')
    strings[value]=offset
    return offset
  end
  local function array(value)
    if arrays[value]then return arrays[value]end
    local a,b,c=value.dims[1],value.dims[2]or 1,value.dims[3]or 1
    local count=a*b*c
    assert(a>=0 and b>=0 and c>=0 and count<=1000000,'invalid PC array size')
    local data={}
    for i=0,count-1 do
      local item=value.values[i]
      if value.element_type==2 then data[i+1]=u32(item and text(item)or 4294967295)
      elseif value.element_type==1 then data[i+1]=u32(types.float_bits(item or 0))
      else data[i+1]=u32(item or 0)end
    end
    local payload=table.concat(data)
    if value.element_type==2 then payload=u32(0)..payload else payload=payload..u32(0)end
    local offset=append(u32(1)..u32(size)..u32(a)..u32(b)..u32(c)..payload)
    arrays[value]=offset
    return offset
  end
  local writer={}
  function writer.add(hash,scope,value,declared)
    local tag=types.value_type(value)
    if declared==1 and tag==0 then tag=1 end
    local offset,bits=scope,0
    if tag==0 then bits=value
    elseif tag==1 then bits=types.float_bits(value)
    elseif tag==2 then offset=text(value)
    else offset=array(value)end
    rows[#rows+1]=u32(hash)..u32(tag)..u32(offset)..u32(bits)
  end
  function writer.bank(scope,values,hints)
    local names=keys(values)
    for _,hash in ipairs(names)do writer.add(hash,scope,values[hash],hints[hash])end
    return #names
  end
  function writer.finish()return table.concat(rows)..table.concat(pool),size end
  return writer
end

local function position(script,offset)
  local index=script.positions and script.positions[offset]
  if index and (type(script.code)=='userdata'or
      (script.code[index]and script.code[index][1]==offset))then return index end
  -- A compact decoder already searched its validated instruction boundaries.
  if type(script.code)=='userdata'and script.positions and getmetatable(script.positions)then return nil end
  for i=1,#script.code do
    if script.code[i][1]==offset then return i end
  end
end

local function frame_layout(vm,script,pc)
  local entry=assert(vm:function_entry(script,pc),'missing PC frame entry')
  for index=assert(position(script,entry),'invalid PC frame entry'),#script.code do
    local row=script.code[index]
    if row[2]==0x829 then return row[3]end
    if row[2]~=0x836 and row[2]~=0x83a and row[2]~=0x191 then break end
  end
  return {}
end

local function frames(vm,thread,writer,encode,label)
  local result,count={},0
  local loaded={}
  local function push(value,tag)
    writer.add(0,3,value,tag);count=count+1
  end
  local stack=thread.stack
  assert(#thread.frames>0 and #thread.frames<=1001,'PC frame depth')
  for index,frame in ipairs(thread.frames)do
    local script=assert(vm.scripts[frame.script]or loaded[frame.script]or vm.loader(frame.script),'missing PC script')
    loaded[frame.script]=script
    local instruction=assert(position(script,frame.offset),'invalid PC instruction')
    local action=frame.on_return
    -- Returning from the last call of a completed sequence has no further
    -- host work. A pending callback would be lost in the Windows format.
    assert(not action or (action.kind=='sequence'and action.index==#action.calls and not action.done),
      'host continuation has no original equivalent')
    local args=frame.args or{}
    for i=#args,1,-1 do push(args[i],frame.arg_types and frame.arg_types[i])end
    if index>1 or #args>0 then push(#args,0)end
    local base=count
    local layout=frame_layout(vm,script,frame.offset)
    for i,tag in ipairs(layout)do
      local value=assert(frame.locals[i-1],'missing PC local')
      push(value,tag)
    end
    local next_frame=thread.frames[index+1]
    local top=next_frame and next_frame.stack_base or #stack
    local offset=frame.offset
    local previous=not next_frame and instruction>1 and script.code[instruction-1]
    local argument=false
    if not next_frame and previous and (previous[2]==0x834 or previous[2]==0x835)and previous[3]==0xf8004c93 then
      -- Lua captured after dispatch. Windows captures the syscall itself,
      -- with its arguments still on the operand stack.
      offset=previous[1]
      if previous[2]==0x834 then
        assert(stack[top]==0,'unexpected save point return value')
        top=top-1
      end
      assert(previous[4]<=1,'unsupported save point signature')
      argument=previous[4]==1
    end
    assert(frame.stack_base>=0 and frame.stack_base<=top and top<=#stack,'PC stack bounds')
    for i=frame.stack_base+1,top do push(stack[i],thread.stack_types[i])end
    if argument then push(label,2)end
    local handlers={}
    for _,hook in ipairs(frame.handlers or{})do handlers[hook.kind]=hook.offset end
    result[index]=fixed(encode(frame.script:upper()),128)..u32(offset)..u32(base)..u32(count)
      ..u32(next_frame and not next_frame.wants_result and 1 or 0)..u32(frame.line or 0)
      ..u32(handlers.left or 0)..u32(handlers.right or 0)..u32(handlers.middle or 0)
      ..u32(frame.branch4 or 0)..u32(handlers.destructor or 0)
  end
  return table.concat(result),count
end

local function media_header(state,encode,early)
  local channels=state.media.channels or{}
  local function names(channel,len)
    local spec=channels[channel]or{}
    return fixed(encode(spec.name or''),len)..fixed(encode(spec.loop_name or''),len)
  end
  local function gain(channel)return (channels[channel]or{}).channel_volume or 1000 end
  local music=channels.music
  local data=names('music',256)
  if not early then
    for _,id in ipairs{'sound','sound2','sound3','sound4'}do data=data..names(id,128)end
  end
  data=data..u32(gain('music'))..u32(0)..u32(music and music.loop and 1 or 0)
  if not early then
    data=data..string.rep('\0',20)..u32(1000)..string.rep('\0',100)
    for _,id in ipairs{'sound','sound2','sound3','sound4'}do data=data..u32(gain(id))end
  end
  local length=early and 0x2e0 or 0x6f0
  return data..string.rep('\0',length-#data)..u32(1)
end

local function type_hints(vm)
  local hints={[0]={},[1]={},[2]={}}
  for _,script in pairs(vm.scripts)do
    if script.pc_type_hints and type(script.code)=='userdata'then
      script.pc_type_hints(script.code,hints)
    else
      for i=1,#script.code do
        local row=script.code[i]
        if (row[2]==0x802 or row[2]>=0x1b0 and row[2]<=0x1cf)and type(row[3])=='number'and row[4]then
          local scope=math.floor(row[3]/32)%8
          if hints[scope]then hints[scope][row[4]]=math.floor(row[3]/256)%8 end
        end
      end
    end
  end
  return hints
end

function M.story(options,vm,point,signature,hints)
  local early=signature=='MajiroSavV1.102'
  local short=early or signature=='MajiroSavV1.103'
  local size=early and 0x9fd0 or short and 0xa3e0 or 0xa560
  local at=short and 0x90 or 0x210
  local saved=point.vm
  local thread=assert(saved.threads[saved.thread_id])
  assert(saved.thread_id==1,'PC slots require the primary script context')
  local encode=options.cp932
  local writer=bank_writer(encode,options.modules('runtime/majiro_vm.lua'))
  hints=hints or type_hints(vm)
  local globals=writer.bank(1,saved.globals[1],hints[1])
  local locals=writer.bank(2,thread.globals or saved.globals[2],hints[2])
  local stack,count=frames(vm,thread,writer,encode,point.state.savepoint.label or'')
  local payload,length=writer.finish()
  local label=encode(point.state.savepoint.label or'')
  if #label>=at-16 then label=''end
  local header=fixed(signature,16)..fixed(label,at-16)..u32(#thread.frames-1)..u32(0)..u32(0)
    ..u32(globals)..u32(locals)..u32(count)..u32(length)..media_header(point.state,encode,early)
  assert(#header<=size-40000,'PC header size')
  return header..string.rep('\0',size-#header)..stack..payload
end

function M.system(options,vm,progress,hints)
  local images={}
  for hash,seen in pairs(progress.native_pictures or{})do if seen then images[hash%4294967296]=true end end
  for name,seen in pairs(progress.pictures or{})do
    if seen then images[vm.string_ops.hash(name)%4294967296]=true end
  end
  images[0]=nil
  local list=keys(images)
  assert(#list<=10000,'PC picture table full')
  for i,hash in ipairs(list)do list[i]=u32(hash)end
  local writer=bank_writer(options.cp932,options.modules('runtime/majiro_vm.lua'))
  local count=writer.bank(0,vm.globals[0],(hints or type_hints(vm))[0])
  local payload,size=writer.finish()
  return 'MajiroSysV1.100\0'..u32(count)..u32(size)..table.concat(list)..string.rep('\0',40000-#list*4)..payload
end

function M.readmarks(options,vm,progress,previous)
  local rows={}
  for _,record in ipairs(previous and previous.records or{})do
    local name=record.script_bytes_hex:gsub('..',function(v)return string.char(tonumber(v,16))end)
    rows[name:lower()]=record.raw
  end
  for _,script in pairs(vm.scripts)do
    local count=script.line_count
    if count and count>0 and count<=2000000 then
      local name=options.cp932(script.name)
      local buffer,seen={},false
      local prefix=script.source_sha256..':'
      for i=0,math.ceil(count/8)+15 do
        local value=0
        for bit=0,7 do
          local line=i*8+bit
          if line<=count and progress.lines[prefix..line]then value=value+2^bit;seen=true end
        end
        buffer[i+1]=string.char(value)
      end
      if seen then
        rows[name:lower()]=fixed(name,128)..u32(#buffer)..u32(count)..string.rep('\0',12)..table.concat(buffer)
      end
    end
  end
  local out={}
  for _,name in ipairs(keys(rows))do out[#out+1]=rows[name]end
  return table.concat(out)
end

function M.files(options,vm,point,progress,signature,previous)
  local hints=type_hints(vm)
  return M.story(options,vm,point,signature,hints),M.system(options,vm,progress,hints),
    M.readmarks(options,vm,progress,previous)
end
return M
