-- Read Windows saves directly from the selected directory. All offsets are
-- zero-based byte offsets. Native pointers are never used as live handles.
local M={}
local formats={
  ['MajiroSavV1.102']={0x9fd0,0x90,3},
  ['MajiroSavV1.103']={0xa3e0,0x90,3},
  ['MajiroSavV1.104']={0xa560,0x210,3},
  ['MajiroSavV1.105']={0xa560,0x210,4},
}
local bytes,hex={},{}
for i=0,255 do
  local c=string.char(i)
  hex[c]=string.format('%02x',i)
  bytes[hex[c]]=c
end
local function encode(s)return (s:gsub('.',hex))end
local function word(s,offset)
  local a,b,c,d=s:byte(offset+1,offset+4)
  assert(d,'truncated PC word')
  return a+b*256+c*65536+d*16777216
end
local function signed(n)return n<2147483648 and n or n-4294967296 end
local function key(n)return string.format('%08x',n)end
local function cstring(s,offset,length)
  local endpos=assert(s:find('\0',offset+1,true),'missing NUL')
  assert(endpos<=offset+length,'PC string exceeds field')
  return s:sub(offset+1,endpos-1)
end
local function read(storage,name)
  local response=storage('pc_read '..name)
  if response=='missing'then return nil end
  assert(type(response)=='string'and response:sub(65,65)=='\n','PC file unavailable')
  local digest=response:sub(1,64)
  local raw=response:sub(66):gsub('..',bytes)
  assert(storage('sha256\n'..raw)=='OK '..digest,'PC checksum mismatch')
  return raw,digest
end

local function values(s,at,counts,pool_size)
  local total=0
  for _,count in ipairs(counts)do total=total+count end
  local pool=at+total*16
  assert(total<=1000000 and pool+pool_size==#s,'invalid PC record sizes')
  local objects,kinds,spans={},{},{}
  local elements=0
  local function object(offset,tag)
    if objects[offset]then
      assert(kinds[offset]==tag,'PC object alias type mismatch')
      return objects[offset]
    end
    local begin=pool+offset
    assert(begin+12<=#s and word(s,begin+4)==offset,'invalid PC object offset')
    local result={object_offset=offset}
    kinds[offset]=tag
    if tag==2 then
      local length=word(s,begin+8)
      assert(length>=1 and begin+12+length<=#s,'PC string exceeds pool')
      local raw=cstring(s,begin+12,length)
      assert(#raw+1==length,'invalid PC string size')
      result.bytes_hex=encode(raw)
      spans[#spans+1]={begin,begin+12+length}
    else
      local dims={word(s,begin+8),word(s,begin+12),word(s,begin+16)}
      for _,n in ipairs(dims)do assert(n<=1000000,'invalid array size')end
      local count=dims[1]*dims[2]*dims[3]
      elements=elements+count
      assert(elements<=1000000 and begin+24+count*4<=#s,'PC array exceeds pool')
      spans[#spans+1]={begin,begin+24+count*4}
      result.dimensions=dims;result.values={}
      local pos=begin+(tag==5 and 24 or 20)
      for i=1,count do
        local v=word(s,pos);pos=pos+4
        if tag==3 then result.values[i]=signed(v)
        elseif tag==4 then result.values[i]={float32_bits=key(v)}
        elseif v==4294967295 then result.values[i]={bytes_hex=''}
        else result.values[i]=object(v,2)end
      end
    end
    objects[offset]=result
    return result
  end
  local groups={}
  for group,count in ipairs(counts)do
    local rows={}
    for i=1,count do
      local hash,tag,offset,bits=word(s,at),word(s,at+4),word(s,at+8),word(s,at+12)
      assert(tag<=5,'unsupported PC value type')
      local value
      if tag==0 then value=signed(bits)
      elseif tag==1 then value={float32_bits=key(bits)}
      else value=object(offset,tag)end
      rows[i]={hash=key(hash),native_type=tag,value=value}
      at=at+16
    end
    groups[group]={common_value_view={variables=rows}}
  end
  table.sort(spans,function(a,b)return a[1]<b[1]end)
  for i=2,#spans do assert(spans[i-1][2]<=spans[i][1],'overlapping PC objects')end
  return groups
end

function M.story(s,digest)
  local name=cstring(s,0,16)
  local fmt=assert(formats[name],'unsupported PC save version')
  local size,at,pixel=fmt[1],fmt[2],fmt[3]
  assert(#s>=size,'truncated PC header')
  local depth,width,height=word(s,at),word(s,at+4),word(s,at+8)
  local pos=size+width*height*pixel
  assert(depth<=1000 and pos+168*(depth+1)<=#s,'invalid PC frame count')
  local frames={}
  for i=1,depth+1 do
    local raw=cstring(s,pos,128)
    assert(#raw>0,'missing PC script name')
    local fields={}
    for j=1,10 do fields[j]=word(s,pos+128+(j-1)*4)end
    frames[i]={script_bytes_hex=encode(raw),fields=fields}
    pos=pos+168
  end
  local counts={word(s,at+12),word(s,at+16),word(s,at+20)}
  return {format=name,source_sha256=digest,header_bytes_hex=encode(s:sub(1,size)),
    label_bytes_hex=encode(cstring(s,16,at-16)),count_fields_offset=at,frame_depth=depth,
    frames=frames,groups=values(s,pos,counts,word(s,at+24))}
end

function M.system(s,digest)
  assert(s:sub(1,16)=='MajiroSysV1.100\0'and #s>=0x9c58,'invalid PC system header')
  local count=word(s,16)
  local rows=values(s,0x9c58,{count},word(s,20))[1].common_value_view.variables
  local seen={}
  for _,row in ipairs(rows)do
    assert(not seen[row.hash],'duplicate PC system variable')
    seen[row.hash]=true
  end
  local pictures,ended={},false
  for pos=24,24+9999*4,4 do
    local hash=word(s,pos)
    if hash==0 then ended=true
    else
      assert(not ended,'invalid PC picture terminator')
      pictures[#pictures+1]=key(hash)
    end
  end
  return {format='MajiroSysV1.100',source_sha256=digest,variables=rows,picture_basename_hashes=pictures}
end

function M.marks(s,digest)
  local records,seen={},{}
  local pos,marked=0,0
  while pos<#s do
    local raw=cstring(s,pos,128)
    assert(raw:lower():match('%.mjo$')and not seen[raw:lower()],'invalid PC readmark name')
    seen[raw:lower()]=true
    local size,count=word(s,pos+128),word(s,pos+132)
    pos=pos+148
    assert(size==math.ceil(count/8)+16 and pos+size<=#s and count<=2000000,'invalid PC readmark size')
    local lines={}
    for line=0,count do
      local byte=s:byte(pos+1+math.floor(line/8))
      if math.floor(byte/2^(line%8))%2==1 then
        marked=marked+1;assert(marked<=1000000,'PC readmark limit')
        lines[#lines+1]=line
      end
    end
    records[#records+1]={script_bytes_hex=encode(raw),line_count=count,marked_line_ids=lines,
      raw=s:sub(pos-148+1,pos+size)}
    pos=pos+size
  end
  return {format='Majiro native readmarks',records=records,source_sha256=digest}
end

local function script_name(options,record)
  local name=options.decode_bytes((record.script_bytes_hex:gsub('..',bytes)))
  assert(name and not name:find('[/\\:]') and name:lower():match('%.mjo$'),'invalid PC script name')
  return name
end

-- The original save has offsets but no script digest. Require explicit version
-- confirmation from the player and bind every referenced offset to this source.
function M.resume(options,system,vm,story,profile,marks,exe)
  assert(type(exe)=='string'and #exe==64 and not exe:find('[^0-9a-f]'),'PC engine version mismatch')
  local scripts,assignments,loaded={},{},{}
  local resources,wanted={},{}
  for _,row in ipairs(profile and profile.variables or{})do
    local hash=tonumber(row.hash,16)
    local current=vm.globals[0][hash]
    if row.native_type==0 and type(current)=='number'and row.value~=current and row.value>=65536 then
      local kind=system.state.sprites[current]and'sprite'or system.state.pages[current]and'page'
      if kind then
        wanted[hash]=true
        resources[#resources+1]={hash=row.hash,kind=kind,native_value=row.value,current_value=current}
      end
    end
  end
  local function bind(name)
    local key=name:lower()
    if loaded[key]then return loaded[key]end
    local script=vm.loader(name)
    assert(script and script.source_sha256,'PC script unavailable')
    local id=script.name:lower()
    loaded[key]=script
    if not scripts[id]then
      loaded[id]=script
      scripts[id]={sha256=script.source_sha256,version_identity=options.source_identity}
      if next(wanted)then
        if script.global_assignments and type(script.code)=='userdata'then
          for hash,offset in pairs(script.global_assignments(script.code,wanted))do
            assignments[hash]={script.name,offset}
            wanted[hash]=nil
          end
        else
          for i=1,#script.code do
            local op=script.code[i]
            if op[2]==0x1b0 and math.floor(op[3]/32)%8==0 and wanted[op[4]]then
              assignments[op[4]]={script.name,op[1]}
              wanted[op[4]]=nil
              if not next(wanted)then break end
            end
          end
        end
      end
    end
    return script
  end
  for _,record in ipairs(vm:export_state().scripts)do bind(record.name)end
  for _,frame in ipairs(story.frames)do
    local script=bind(script_name(options,frame))
    local needed={[frame.fields[1]]=true}
    for i=6,10 do if frame.fields[i]~=0 then needed[frame.fields[i]]=true end end
    if script.positions then
      for offset in pairs(needed)do
        local index=script.positions[offset]
        if index and (type(script.code)=='userdata'or
            (script.code[index]and script.code[index][1]==offset))then needed[offset]=nil end
      end
    end
    if next(needed)and not(script.positions and type(script.code)=='userdata'and getmetatable(script.positions))then
      for i=1,#script.code do
        needed[script.code[i][1]]=nil
        if not next(needed)then break end
      end
    end
    assert(not next(needed),'PC script positions differ')
  end
  for _,record in ipairs(marks and marks.records or{})do
    local script=bind(script_name(options,record))
    assert(script.line_count==record.line_count,'PC readmark script version mismatch')
  end
  loaded=nil
  for _,binding in ipairs(resources)do
    local op=assert(assignments[tonumber(binding.hash,16)],'missing PC resource assignment')
    binding.script,binding.offset=op[1],op[2]
  end
  local manifest={schema=1,restore_kind='native_story',scripts=scripts,resource_globals=resources,
    source_identity=options.source_identity,native_exe_sha256=exe,save_sha256=story.source_sha256,
    verified_same_script_version=true,system_save_sha256=profile and profile.source_sha256,
    readmarks_sha256=marks and marks.source_sha256}
  local plan=system.saves.plan_native_import(vm,story,manifest,profile,marks)
  system.saves.import_native(vm,plan)
  system.state.persist_changed()
end

function M.save(options,vm,point,progress,slot)
  if slot<0 or slot>9999 or slot%1~=0 then return end
  local storage=options.storage
  local format=storage('pc_format')
  assert(formats[format],'missing or ambiguous PC executable version')
  local raw,digest=read(storage,'majiro_readmark.mss')
  local previous=raw and M.marks(raw,digest)
  local writer=options.modules('runtime/majiro_pc_writer.lua')
  local story,sys,marks=writer.files(options,vm,point,progress,format,previous)
  -- Refuse to publish any file if the entire bundle cannot be decoded.
  M.story(story);M.system(sys);M.marks(marks)
  assert(storage('pc_write '..slot..'\n'..encode(story)..'\n'..encode(sys)..'\n'..encode(marks))=='OK',
    'original file publication failed')
end

function M.open(options,system,vm,command)
  local storage=options.storage
  local sys,sys_hash=read(storage,'majiro_system.mss')
  local profile=sys and M.system(sys,sys_hash)
  local data,mark_hash=read(storage,'majiro_readmark.mss')
  local marks=data and M.marks(data,mark_hash)
  if command==60000 or command==60001 then
    if not profile and not marks then return 'pc-empty'end
    local progress=system.state.progress
    local lines={}
    for _,record in ipairs(marks and marks.records or{})do
      local ok,script=pcall(options.readmark_script,script_name(options,record))
      if ok and script and script.line_count==record.line_count then
        for _,id in ipairs(record.marked_line_ids)do lines[script.source_sha256..':'..id]=true end
      end
    end
    progress.native_pictures=progress.native_pictures or{}
    local changed=false
    for _,hash in ipairs(profile and profile.picture_basename_hashes or{})do
      local id=tonumber(hash,16)
      if not progress.native_pictures[id]then progress.native_pictures[id]=true;changed=true end
    end
    for id in pairs(lines)do
      if not progress.lines[id]then progress.lines[id]=true;changed=true end
    end
    if profile and command==60001 and vm.steps==0 and not next(vm.globals[0])then
      local globals=options.modules('runtime/majiro_native_import.lua').new(options).persistent(profile)
      for hash,value in pairs(globals)do vm.globals[0][hash]=value end
      changed=true
    end
    if changed then system.state.persist_changed()end
    return 'pc-progress'
  end
  local raw,digest=read(storage,string.format('majiro_%04d.sav',command-50000))
  if not raw then return 'pc-empty'end
  local story=M.story(raw,digest)
  M.resume(options,system,vm,story,profile,marks,storage('pc_exe '..story.format))
  return 'pc-story'
end
return M
