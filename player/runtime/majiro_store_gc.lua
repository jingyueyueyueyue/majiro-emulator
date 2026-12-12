-- Incremental mark/sweep across every identity index in the current save root.
-- No deletion until every initial index and referenced chunk has been verified.
local M={}
local function object_name(name)return type(name)=='string'and
  (name:match('^[0-9a-f]+%.mjb$')and #name==68 or
   name:match('^thumb_[0-9a-f]+%.png$')and #name==74)end
local function pending_name(name)
  if type(name)~='string'or name:sub(-8)~='.writing'then return false end
  local base=name:sub(1,-9)
  return object_name(base)or base=='index.mjs'or
    (#base==74 and base:match('^index_[0-9a-f]+%.mjs$'))
end
function M.new(store,host,notify)
  local codec=store.codec
  local gc={phase='waiting',deleted_files=0,deleted_bytes=0,validated_objects=0,
    scanned_files=0,compacted_bytes=0,foreign={},current={},pins={},queue={},queued={}}
  local token,worker
  local verified_packed={}
  local function request(text)
    local reply,packed=host(text);assert(type(reply)=='string'and reply:sub(1,2)=='OK','save maintenance host failed')
    return reply,packed
  end
  local function refs(index,descriptor,unchanged_slots)
    assert(type(index)=='table'and index.schema==1 and type(index.slots)=='table'
      and type(index.identity)=='string'and #index.identity==64,'invalid save index')
    local used={}
    local function add(object)
      assert(type(object)=='table'and type(object.parts)=='table'and type(object.bytes)=='number'
        and object.bytes>=0 and object.bytes<=32*1024*1024 and object.bytes%1==0,'invalid save object')
      local count=0
      for i,key in pairs(object.parts)do
        assert(type(i)=='number'and i>=1 and i%1==0 and type(key)=='string'
          and #key==64 and not key:find('[^0-9a-f]'),'invalid save object part')
        count=count+1;used[key..'.mjb']=true
      end
      assert(count==#object.parts and(object.bytes==0 or count>0),'invalid save part list')
    end
    add(descriptor)
    for _,object in pairs(index.profile_objects or{})do add(object)end
    if unchanged_slots then return used,unchanged_slots end
    local profile_refs=used
    used={}
    for _,slot in pairs(index.slots)do
      assert(type(slot)=='table'and type(slot.graphics)=='table','invalid save slot')
      add(slot.snapshot)
      local count=0
      for i,object in pairs(slot.graphics)do
        assert(type(i)=='number'and i>=1 and i%1==0,'invalid graphics object list')
        count=count+1;add(object)
      end
      assert(count==#slot.graphics,'sparse graphics object list')
      if slot.thumbnail then
        assert(object_name(slot.thumbnail)and slot.thumbnail:sub(1,6)=='thumb_','invalid save thumbnail')
        used[slot.thumbnail]=true
      end
    end
    return profile_refs,used
  end
  local function enqueue(name)
    if (object_name(name)or pending_name(name))and not gc.queued[name]then gc.queued[name]=true;gc.queue[#gc.queue+1]=name end
  end
  local function stop(why)
    gc.phase='blocked';gc.error=tostring(why);worker=nil;verified_packed=nil
    pcall(host,'save_gc_close')
    if notify then pcall(notify,'Save maintenance stopped: '..gc.error)end
  end
  function gc:protect(name)
    self.pins[name]=true
    -- The owner may replace this chunk while the mark coroutine is suspended.
    if verified_packed then verified_packed[name]=nil end
  end
  local slot_refs
  local function retire_refs(previous,current)
    for name in pairs(previous)do if not current[name]then enqueue(name)end end
  end
  function gc:committed(index,descriptor,profile_only)
    local ok,why=pcall(function()
      -- A system progress write shares the exact published slot graph.
      -- Keep both sets live, including chunks shared by a slot and profile.
      local profile,slots=refs(index,descriptor,profile_only and slot_refs)
      retire_refs(self.current,profile)
      if slots~=slot_refs then retire_refs(slot_refs or{},slots)end
      -- A failed write can leave a pin on an existing slot object. Scan the
      -- temporary pins, including on profile-only commits, not every slot.
      for name in pairs(self.pins)do
        if profile[name]or slots[name]then self.pins[name]=nil end
      end
      self.current,slot_refs=profile,slots
    end)
    if not ok then stop(why)end
  end
  local function read(name)
    local reply,packed=request('save_read '..name)
    assert(reply:sub(1,8)=='OK data\n','save maintenance object missing')
    return reply:sub(9),packed
  end
  local function mark()
    local response=request('save_gc_begin')
    token=response:match('^OK (%d+)$');assert(token,'invalid save maintenance token')
    local names={}
    repeat
      local reply=request('save_gc_indexes '..token)
      local state,offset=reply:match('^OK (%a+)\n()');assert(state=='more'or state=='done','invalid index listing')
      for name in reply:sub(offset):gmatch('([^\n]+)\n')do names[#names+1]=name end
      coroutine.yield()
      if state=='done'then break end
    until false
    assert(#names>0,'no published save index; retaining unindexed data')
    local verified={}
    local function validate(object,collect)
      assert(type(object)=='table'and type(object.parts)=='table'and type(object.bytes)=='number'
        and object.bytes>=0 and object.bytes<=32*1024*1024,'invalid saved object descriptor')
      local size,pieces=0,{}
      for _,key in ipairs(object.parts)do
        assert(type(key)=='string'and #key==64 and not key:find('[^0-9a-f]'),'invalid save digest')
        local name=key..'.mjb';local bytes=verified[name];local data
        if not bytes or collect then
          local packed
          data,packed=read(name)
          assert(#data<=60000 and store.digest(data)==key,'save maintenance integrity failure: '..name)
          -- Only an explicit flag from this verified read can skip compaction.
          verified_packed[name]=packed==true or nil
          bytes=#data;verified[name]=bytes;gc.validated_objects=gc.validated_objects+1
          coroutine.yield()
        end
        size=size+bytes;assert(size<=object.bytes,'save object exceeds descriptor')
        if collect then pieces[#pieces+1]=data end
      end
      assert(size==object.bytes,'save object is truncated')
      if collect then return table.concat(pieces)end
    end
    for _,name in ipairs(names)do
      local descriptor=codec.decode((read(name)))
      local encoded=validate(descriptor,true)
      local index=store:decode_for_maintenance(encoded)
      local profile,slots=refs(index,descriptor)
      for _,object in pairs(index.profile_objects or{})do validate(object,false)end
      if name~='index.mjs'then assert(name=='index_'..index.identity..'.mjs','save partition identity mismatch')end
      for _,slot in pairs(index.slots)do
        validate(slot.snapshot,false)
        for _,object in ipairs(slot.graphics)do validate(object,false)end
        if slot.thumbnail then assert(store.exists(slot.thumbnail),'save thumbnail missing');coroutine.yield()end
      end
      if name~=store:index_name()then
        for file in pairs(profile)do gc.foreign[file]=true end
        for file in pairs(slots)do gc.foreign[file]=true end
      end
      coroutine.yield()
    end
    request('save_gc_check '..token)
    gc:committed(assert(store.loaded_index),assert(store.index_object))
    assert(gc.phase~='blocked',gc.error)
    gc.phase='sweeping'
    repeat
      while #gc.queue>64 do coroutine.yield()end
      local result=request('save_gc_next '..token)
      local state,offset=result:match('^OK (%a+)\n()');assert(state=='more'or state=='done','invalid save listing')
      for name in result:sub(offset):gmatch('([^\n]+)\n')do gc.scanned_files=gc.scanned_files+1;enqueue(name)end
      coroutine.yield()
      if state=='done'then break end
    until false
    gc.phase='ready'
  end
  local function drain()
    if gc.phase~='sweeping'and gc.phase~='ready'then return end
    local batch={};local packed=0
    for _=1,32 do
      local name=table.remove(gc.queue)
      if not name then break end
      gc.queued[name]=nil
      local referenced=gc.foreign[name]or gc.current[name]or slot_refs[name]
      if not referenced and not gc.pins[name]then batch[#batch+1]=name
      elseif referenced and name:sub(-4)=='.mjb'and not(verified_packed and verified_packed[name])then
        local reply=request('save_gc_pack '..token..'\n'..name)
        local bytes=reply:match('^OK (%d+)$');assert(bytes,'invalid save compaction receipt')
        gc.compacted_bytes=gc.compacted_bytes+tonumber(bytes);packed=packed+1
        if packed>=2 then break end
      end
    end
    if #batch>0 then
      local reply=request('save_gc_delete '..token..'\n'..table.concat(batch,'\n'))
      local count,bytes=reply:match('^OK (%d+) (%d+)$');assert(count,'invalid save cleanup receipt')
      gc.deleted_files=gc.deleted_files+tonumber(count);gc.deleted_bytes=gc.deleted_bytes+tonumber(bytes)
    end
  end
  function gc:step()
    if self.phase=='blocked'or(self.phase=='ready'and #self.queue==0)then return end
    local ok,why=pcall(function()
      if self.phase=='waiting'then
        if not store.index_object then return end
        self.phase='marking';worker=coroutine.create(mark)
      end
      if worker then
        local success,problem=coroutine.resume(worker);assert(success,problem)
        if coroutine.status(worker)=='dead'then worker=nil end
      end
      drain()
      if self.phase=='ready'and #self.queue==0 then verified_packed=nil end
    end)
    if not ok then stop(why)end
  end
  function gc:status()return {phase=self.phase,error=self.error,deleted_files=self.deleted_files,
    deleted_bytes=self.deleted_bytes,validated_objects=self.validated_objects,scanned_files=self.scanned_files,
    compacted_bytes=self.compacted_bytes,queued=#self.queue}end
  function gc:close()pcall(host,'save_gc_close')end
  if store.loaded_index and store.index_object then gc:committed(store.loaded_index,store.index_object)end
  return gc
end
return M
