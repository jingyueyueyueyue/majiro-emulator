-- Sparse per-script bitmaps. Runtime callers keep the established tables;
-- only the persistent representation changes. Unusual legacy values survive.
local M={}
-- A readmark shard covers 2048 source positions (256 bitmap bytes). Its
-- identity is independent of insertion order and of other scripts' progress.
function M.shard(field,key)
  if field=='lines'then
    local prefix,suffix
    if type(key)=='string'then prefix,suffix=key:match('^(.*):(%d+)$')end
    local position=tonumber(suffix)
    if position and position<=2147483647 and tostring(position)==suffix then
      return 'progress/'..field..'/'..prefix..':'..math.floor(position/2048)
    end
  end
  return 'progress'
end
function M.split(progress)
  local shards={progress={read={},lines={}}}
  for field,values in pairs(progress)do
    if (field=='read'or field=='lines')and type(values)=='table'then
      for key,value in pairs(values)do
        local name=M.shard(field,key)
        local shard=shards[name]or{};shards[name]=shard
        shard[field]=shard[field]or{};shard[field][key]=value
      end
    else shards.progress[field]=values end
  end
  return shards
end
function M.merge(progress,shard)
  for field,values in pairs(shard)do
    if field=='read'or field=='lines'then
      progress[field]=progress[field]or{}
      for key,value in pairs(values)do progress[field][key]=value end
    else progress[field]=values end
  end
end
-- Bundle up to sixteen native bitmap leaves per immutable object. Updating
-- a leaf repacks only that leaf; sibling leaves retain their encoded bitmaps.
function M.pages(shards)
  local pages={progress=M.pack(shards.progress)}
  local names={};for name in pairs(shards)do if name~='progress'then names[#names+1]=name end end
  table.sort(names)
  local locations={}
  for i,name in ipairs(names)do
    local page='progress/page/'..math.floor((i-1)/16)
    pages[page]=pages[page]or{format='MajiroProgressPage',schema=1,shards={}}
    pages[page].shards[name]=M.pack(shards[name]);locations[name]=page
  end
  return pages,locations
end
-- Keep transient dirty sets in closures: checkpoints must not serialize them.
function M.track(state)
  local changes={}
  -- A successful story point replaces the previous private point. Recycle
  -- its flat boolean mark maps, but never mutate them during fallible capture.
  -- Flush and checkpoint have independent lifetimes.
  local captured={}
  function state.persist_changed(field)
    state.persist_dirty=true
    if not field or field=='progress'then captured={} end
    if field then changes[field]=true else changes.all=true end
  end
  function state.progress_changed(field,key,value)
    local marks=state.progress[field]
    if marks[key]==value then return false end
    local prior=captured[field]
    if prior then
      if prior.source~=marks or type(key)~='string'or
          (value~=nil and type(value)~='boolean')or prior.count>=2048 then
        captured[field]=nil
      elseif not prior.keys[key]then
        prior.keys[key]=true
        prior.count=prior.count+1
      end
    end
    marks[key]=value;state.persist_dirty=true
    changes.progress=changes.progress or{}
    changes.progress[field]=changes.progress[field]or{}
    changes.progress[field][key]=true
    return true
  end
  local function snapshot_memo(previous)
    local memo={}
    for field,prior in pairs(captured)do
      if previous and previous[field]==prior.saved and state.progress[field]==prior.source then
        memo[prior.source]=prior.saved
      end
    end
    return memo
  end
  local function boolean_marks(marks)
    if type(marks)~='table'or getmetatable(marks)then return false end
    for key,value in pairs(marks)do
      if type(key)~='string'or type(value)~='boolean'then return false end
    end
    return true
  end
  local function captured_point(progress)
    for _,field in ipairs{'read','lines'}do
      local source,saved=state.progress[field],progress[field]
      local prior=captured[field]
      if prior and saved==prior.saved and source==prior.source then
        for key in pairs(prior.keys)do saved[key]=source[key]end
        prior.keys={};prior.count=0
      elseif state.progress.read~=state.progress.lines and boolean_marks(source)then
        captured[field]={source=source,saved=saved,keys={},count=0}
      else captured[field]=nil end
    end
  end
  return {pending=function()return changes end,snapshot_memo=snapshot_memo,captured_point=captured_point,
    forget_point=function()captured={}end,
    reset=function()changes={};state.persist_dirty=false end}
end
function M.pack(progress)
  local result={format='MajiroProgressBits',schema=1,other={},bits={},extra={}}
  for field,value in pairs(progress)do
    if field~='read'and field~='lines'then result.other[field]=value
    else
      local scripts,extra={},{};result.bits[field]=scripts;result.extra[field]=extra
      for key,flag in pairs(value)do
        local prefix,suffix
        if type(key)=='string'then prefix,suffix=key:match('^(.*):(%d+)$')end
        local position=tonumber(suffix)
        if flag==true and position and position<=2147483647 and tostring(position)==suffix then
          local blocks=scripts[prefix]or{};scripts[prefix]=blocks
          local block=math.floor(position/256);local bytes=blocks[block]or{};blocks[block]=bytes
          local byte=math.floor(position%256/8)+1;local bit=2^(position%8)
          bytes[byte]=(bytes[byte]or 0)+bit
        else extra[key]=flag end
      end
      for _,blocks in pairs(scripts)do
        for block,bytes in pairs(blocks)do
          local text={};for i=1,32 do text[i]=string.char(bytes[i]or 0)end
          blocks[block]=table.concat(text)
        end
      end
    end
  end
  return result
end
function M.unpack(value,visit_leaf)
  if value.format=='MajiroProgressPage'then
    assert(value.schema==1 and type(value.shards)=='table','invalid progress page')
    local out={};local count=0
    for name,shard in pairs(value.shards)do
      count=count+1
      assert(count<=16 and type(name)=='string'and name:sub(1,15)=='progress/lines/'and
        shard.format=='MajiroProgressBits','invalid progress page leaf')
      local decoded=M.unpack(shard)
      if visit_leaf then visit_leaf(name,decoded)end
      M.merge(out,decoded)
    end
    return out
  end
  if value.format~='MajiroProgressBits'then return value end
  assert(value.schema==1 and type(value.other)=='table'and type(value.bits)=='table','invalid progress bitmap')
  local result={};for field,data in pairs(value.other)do result[field]=data end
  for field,scripts in pairs(value.bits)do
    assert(field=='read'or field=='lines','invalid progress field')
    local out={};result[field]=out
    for key,flag in pairs(value.extra[field]or{})do out[key]=flag end
    for prefix,blocks in pairs(scripts)do
      assert(type(prefix)=='string','invalid progress script')
      for block,bytes in pairs(blocks)do
        assert(type(block)=='number'and block>=0 and block%1==0 and block<=8388607 and
          type(bytes)=='string'and #bytes==32,'invalid progress block')
        for byte=1,32 do
          local bits=bytes:byte(byte)
          if bits~=0 then
            local position=block*256+(byte-1)*8
            while bits>0 do
              if bits%2==1 then out[prefix..':'..position]=true end
              bits=math.floor(bits/2)
              position=position+1
            end
          end
        end
      end
    end
  end
  return result
end
-- Runtime read ownership and legacy migration share the same mutation
-- tracker. VM dispatch only receives the three callbacks below.
function M.install_readmarks(define,state,options,strings)
  state.progress=options.progress or{}
  state.progress.pictures=state.progress.pictures or{}
  state.progress.read=state.progress.read or{}
  state.progress.lines=state.progress.lines or{}
  -- Keep the on-disk readmark keys unchanged. Loaded script objects own a
  -- transient integer-line lookup so repeated line opcodes do not rebuild a
  -- SHA-256-prefixed string. Weak keys release this cache with trimmed scripts.
  local line_keys=setmetatable({},{__mode='k'})
  local function line_changed(vm,frame)
    -- Original line handlers update read marks only for context ID zero.
    -- Portable context IDs start at one; independent and child threads alike
    -- must not overwrite the main story's current-read state.
    if vm.thread_id~=1 then return end
    local script=frame.script
    local count=script.line_count or 0
    if count==0 then
      if #vm.frames<=1 then state.current_line_read=false end
      return
    end
    local keys=line_keys[script]
    if not keys then keys={};line_keys[script]=keys end
    local key=keys[frame.line]
    if not key then
      key=(script.source_sha256 or script.name)..':'..frame.line
      keys[frame.line]=key
    end
    -- Always consult the current persisted table: loading a checkpoint can
    -- replace progress and merge readmarks while the script remains loaded.
    local was_read=state.progress.lines[key]or false
    frame.native_line_read=was_read
    state.current_line_read=was_read
    if not was_read then state.progress_changed('lines',key,true)end
  end
  define(0xf6416e87,function(vm,args)assert(#args==0);return state.current_line_read and 1 or 0 end)
  state.progress.scripts=state.progress.scripts or{}
  local function script_key(name)
    local base=name:gsub('\\','/'):match('[^/]+$')or''
    return base:gsub('%.[^%.]*$',''):lower()..'.mjo'
  end
  local legacy_text_marks={}
  for position,flag in pairs(state.progress.read)do
    local name,offset
    if type(position)=='string'then name,offset=position:match('^(.-):(%d+)$')end
    if name then
      name=script_key(name)
      -- Persist the inferred visit before migration retires its last offset.
      state.progress_changed('scripts',name,true)
      if flag==true then
        legacy_text_marks[name]=legacy_text_marks[name]or{}
        legacy_text_marks[name][position]=tonumber(offset)
      end
    end
  end
  local function readmark_slice(code,first,maximum,offsets,line)
    local matches={}
    for i=first,math.min(#code,first+127)do
      local row=code[i]
      if row[1]>maximum then return matches,line end
      if row[2]==0x83a then line=row[3]>=32768 and row[3]-65536 or row[3]end
      local position=offsets[row[1]]
      if position and row[2]==0x840 then matches[position]=line end
    end
    if first+128<=#code then return matches,line,first+128 end
    return matches,line
  end
  local function migrate_text_marks(key,script,pause)
    local legacy=legacy_text_marks[key]
    if not legacy or not script or(script.line_count or 0)<=0 or not script.source_sha256 then return end
    local offsets,maximum={},0
    for position,offset in pairs(legacy)do offsets[offset]=position;maximum=math.max(maximum,offset)end
    local scan=script.readmark_slice or readmark_slice
    local matches,line,first=nil,nil,1
    while first do
      matches,line,first=scan(script.code,first,maximum,offsets,line)
      for position,source_line in pairs(matches)do
        if state.progress.lines[script.source_sha256..':'..source_line]then
          state.progress_changed('read',position,nil)
        end
      end
      if pause and first then pause()end
    end
    legacy_text_marks[key]=nil
  end
  local progress_worker,progress_error
  local progress_migrated=not next(legacy_text_marks)
  local function progress_maintenance()
    if progress_migrated or progress_error or not options.readmark_script then return end
    progress_worker=progress_worker or coroutine.create(function()
      for name in pairs(legacy_text_marks)do
        local ok,script=pcall(options.readmark_script,name)
        if ok then migrate_text_marks(name,script,coroutine.yield)end
        legacy_text_marks[name]=nil
        coroutine.yield()
      end
      progress_migrated=true
    end)
    local ok,why=coroutine.resume(progress_worker)
    if not ok then progress_error=tostring(why)end
    if progress_migrated or progress_error then progress_worker=nil end
  end
  define('$is_read',function(vm,args)
    -- 0x441AF0 checks the read-record list, created at script load by
    -- 0x440EB4 -> 0x43A370, even before its first text instruction.
    assert(#args==1 and type(args[1])=='string')
    return state.progress.scripts[script_key(args[1])]and 1 or 0
  end)
  define(0x99a5de25,function(vm,args)
    -- Original 0x450CA0 looks up the same normalized ID as 0x451330.
    assert(#args==1 and type(args[1])=='string')
    local key=args[1]:match('^[^.]*'):lower()
    local native=state.progress.native_pictures
    return(state.progress.pictures[key]or native and native[strings.hash(key)])and 1 or 0
  end)
  define(0xeb5cc468,function(vm,args)
    -- Original handler 0x451330 records normalized picture IDs in a bounded
    -- global viewed-picture table. It does not create or display the picture.
    assert(#args==1 and type(args[1])=='string')
    local key=args[1]:match('^[^.]*'):lower()
    if not state.progress.pictures[key] then
      local count=0;for _ in pairs(state.progress.pictures)do count=count+1 end
      if count>=10000 then return -1 end
      state.progress_changed('pictures',key,true)
    end
    return 0
  end)
  local function script_loaded(name,script)
    local key=script_key(name)
    if not options.readmark_script then migrate_text_marks(key,script)end
    state.progress_changed('scripts',key,true)
  end
  local native_readmarks={state=state,line_keys=line_keys,line_changed=line_changed}
  return {line_changed=line_changed,script_loaded=script_loaded,maintenance=progress_maintenance,
    native_readmarks=native_readmarks},native_readmarks
end
return M
