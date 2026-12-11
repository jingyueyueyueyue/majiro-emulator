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
  function state.persist_changed(field)
    state.persist_dirty=true
    if field then changes[field]=true else changes.all=true end
  end
  function state.progress_changed(field,key,value)
    local marks=state.progress[field]
    if marks[key]==value then return false end
    marks[key]=value;state.persist_dirty=true
    changes.progress=changes.progress or{}
    changes.progress[field]=changes.progress[field]or{}
    changes.progress[field][key]=true
    return true
  end
  return {pending=function()return changes end,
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
function M.unpack(value)
  if value.format=='MajiroProgressPage'then
    assert(value.schema==1 and type(value.shards)=='table','invalid progress page')
    local out={};local count=0
    for name,shard in pairs(value.shards)do
      count=count+1
      assert(count<=16 and type(name)=='string'and name:sub(1,15)=='progress/lines/'and
        shard.format=='MajiroProgressBits','invalid progress page leaf')
      M.merge(out,M.unpack(shard))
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
          for bit=0,7 do if math.floor(bits/2^bit)%2==1 then
            out[prefix..':'..(block*256+(byte-1)*8+bit)]=true
          end end
        end
      end
    end
  end
  return result
end
return M
