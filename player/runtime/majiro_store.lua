-- Content-addressed, atomic save objects; identical prefixes are shared by slots.
local M={}
function M.new(codec,host,identity,compatible_identities,policy)
  assert(type(identity)=='string'and #identity==64,'save source identity missing')
  local store={codec=codec,host=host,identity=identity}
  local verified_chunks={}
  local index_encoding,profile_encodings,progress_shards=nil,{},nil
  local progress_pages,progress_locations
  local slot_tail
  policy=policy or{}
  local index_name='index.mjs'
  local compatible={}
  local progress_codec=policy.progress_codec
  store.progress_codec=progress_codec
  for _,value in ipairs(compatible_identities or{})do compatible[value]=true end
  function store:accepts_identity(value)
    return value==identity or compatible[value]==true
  end
  -- Reuse a digest only for identical immutable bytes, never for a filename
  -- or a previously seen descriptor. This also covers immediate read-back
  -- after migration. Bound retained payloads to eight transport chunks.
  local digests,recent,next_chunk={},{},1
  local function digest(data)
    local cacheable=policy.chunk_dedup~=false and #data<=60000
    if cacheable and digests[data]then return digests[data]end
    local value=host('sha256\n'..data):match('^OK ([0-9a-f]+)$')
    assert(value and #value==64,'save digest failed')
    if cacheable then
      local old=recent[next_chunk]
      if old then digests[old]=nil end
      recent[next_chunk]=data;digests[data]=value
      next_chunk=next_chunk%8+1
    end
    return value
  end
  local function exists(name)return host('save_exists '..name)=='OK 1'end
  local function read(name)
    local value=host('save_read '..name)
    if value=='OK absent'then return nil end
    assert(value:sub(1,8)=='OK data\n','save read failed');return value:sub(9)
  end
  local function write(name,data)
    assert(#data<=60000,'save chunk exceeds transport bound')
    assert(host('save_write '..name..'\n'..data)=='OK','save publication failed')
  end
  function store:put(data,maximum,previous_index)
    maximum=maximum or 56000
    local parts={}
    for at=1,#data,maximum do
      local chunk=data:sub(at,at+maximum-1)
      local key
      -- Only indexes published here have known chunk boundaries. A legacy
      -- descriptor can split the very same bytes at different positions.
      if previous_index and chunk==index_encoding:sub(at,at+maximum-1)then
        key=previous_index.parts[#parts+1]
      end
      key=key or digest(chunk)
      if self.maintenance then self.maintenance:protect(key..'.mjb')end
      local present=exists(key..'.mjb')
      if not present then write(key..'.mjb',chunk)
      elseif policy.chunk_dedup==false or not verified_chunks[key]then
        if read(key..'.mjb')~=chunk then write(key..'.mjb',chunk)end
      end
      verified_chunks[key]=true
      parts[#parts+1]=key
    end
    return {bytes=#data,parts=parts}
  end
  function store:get(object)
    assert(type(object)=='table'and type(object.parts)=='table'and object.bytes<=32*1024*1024,
      'invalid save object')
    local chunks={};local size=0
    for _,key in ipairs(object.parts)do
      assert(type(key)=='string'and #key==64 and not key:find('[^0-9a-f]'),'invalid save object key')
      local data=assert(read(key..'.mjb'),'save object missing')
      assert(digest(data)==key,'save object integrity failure')
      verified_chunks[key]=true
      chunks[#chunks+1]=data;size=size+#data
      assert(size<=object.bytes,'save object size mismatch')
    end
    assert(size==object.bytes,'truncated save object')
    return table.concat(chunks)
  end
  function store:object_key(object)
    local key=digest(tostring(object.bytes))
    for _,part in ipairs(object.parts)do key=digest(key..part)end
    return key
  end
  function store:load_index()
    if self.loaded_index then return codec.clone(self.loaded_index)end
    local partition='index_'..identity..'.mjs'
    if exists(partition)then index_name=partition end
    local root=read(index_name)
    if not root then
      self.loaded_index={schema=1,identity=identity,slots={}}
      return codec.clone(self.loaded_index)
    end
    local descriptor=codec.decode(root)
    local encoded=self:get(descriptor)
    local index=codec.decode(encoded)
    if index.schema==1 and not self:accepts_identity(index.identity)and policy.partition_foreign then
      -- Keep the original index and every referenced object intact. A changed
      -- script set gets its own index instead of preventing the game from
      -- starting or importing incompatible globals and instruction positions.
      self.foreign_identity=index.identity
      index_name='index_'..identity..'.mjs'
      root=read(index_name)
      if not root then
        self.loaded_index={schema=1,identity=identity,slots={}}
        return codec.clone(self.loaded_index)
      end
      descriptor=codec.decode(root);encoded=self:get(descriptor);index=codec.decode(encoded)
    end
    assert(index.schema==1 and self:accepts_identity(index.identity),
      'save data belongs to a different script set')
    -- Known proofreading revisions retain raw source hashes and offsets.
    -- Normalize the next index publication without rewriting slot objects.
    local normalized=index.identity~=identity
    index.identity=identity
    local encodings={}
    if index.profile_objects then
      assert(index.profile==nil,'ambiguous save profile')
      assert(progress_codec,'save progress decoder unavailable')
      index.profile={}
      local sharded=index.profile_progress_format==2 or index.profile_progress_format==3
      if sharded then progress_shards={};progress_pages={};progress_locations={};index.profile.progress={} end
      for field,object in pairs(index.profile_objects)do
        local data=self:get(object)
        local value=codec.decode(data)
        if field=='progress'or(sharded and field:sub(1,9)=='progress/')then
          if sharded then
            progress_pages[field]=value
            local decoded=progress_codec.unpack(value,function(name,leaf)
              assert(not progress_locations[name],'duplicate progress page leaf')
              progress_shards[name]=leaf;progress_locations[name]=field
            end)
            if value.format~='MajiroProgressPage'then progress_shards[field]=decoded end
            progress_codec.merge(index.profile.progress,decoded)
          else index.profile.progress=progress_codec.unpack(value)end
        else index.profile[field]=value end
        encodings[field]=data
      end
    end
    self.index_object=descriptor
    self.loaded_index=codec.clone(index)
    if not normalized then index_encoding=encoded end
    profile_encodings=encodings
    return index
  end
  function store:load_profile()
    if not self.loaded_index then return self:load_index().profile end
    return codec.clone(self.loaded_index.profile)
  end
  -- The sweep reads and validates every disk chunk even on a cache hit.
  -- Reuse only the immutable descriptor graph for these exact index bytes.
  function store:decode_for_maintenance(encoded)
    if encoded==index_encoding then return self.loaded_index end
    return codec.decode(encoded)
  end
  function store:index_name()return index_name end
  function store:external_index_deleted()
    self.loaded_index={schema=1,identity=identity,slots={}}
    self.index_object=nil;index_encoding,profile_encodings,progress_shards=nil,{},nil
    progress_pages,progress_locations=nil,nil
    slot_tail=nil
    return codec.clone(self.loaded_index)
  end
  function store:plan_commit(index)
    assert(index.identity==identity,'save plan source identity mismatch')
    local encoded=codec.encode(index)
    local parts,lengths={},{}
    -- A capacity probe needs the length of each fixed-width digest, never
    -- its value. No data or descriptor from this plan is published.
    local placeholder=string.rep('0',64)
    for at=1,#encoded,56000 do
      parts[#parts+1]=placeholder
      lengths[#lengths+1]=math.min(56000,#encoded-at+1)
    end
    -- Conservative new allocation: do not credit existing deduplicated chunks.
    -- Each part and the atomic index replacement gets its real encoded size.
    lengths[#lengths+1]=#codec.encode({bytes=#encoded,parts=parts})
    return lengths
  end
  function store:commit(index)
    assert(index.identity==identity,'save source identity mismatch')
    local dedup=policy.index_dedup~=false
    local physical,encodings,shards,pages,locations=index,{},nil,nil,nil
    if physical.profile and progress_codec then
      physical={};for field,value in pairs(index)do physical[field]=value end
      local published=self.loaded_index and self.loaded_index.profile_objects or{}
      local objects={}
      local values={}
      for field,value in pairs(index.profile)do if field~='progress'then values[field]=value end end
      if index.profile.progress then
        shards=progress_codec.split(index.profile.progress)
        pages,locations=progress_codec.pages(shards)
        for field,value in pairs(pages)do values[field]=value end
      end
      for field,value in pairs(values)do
        local data=codec.encode(value)
        encodings[field]=data
        -- The published index already protects these immutable chunks.
        -- Rehash and write only fields with new bytes.
        objects[field]=dedup and profile_encodings[field]==data and published[field]or self:put(data)
      end
      physical.profile=nil;physical.profile_objects=objects;physical.profile_progress_format=shards and 3 or nil
    end
    -- A catalog edit always starts a fresh cache. Only the private published
    -- clone below is reused by commit_profile; load_index returns a copy.
    local tail=dedup and {key='slots'}or nil
    local encoded=codec.encode(physical,tail)
    if dedup and encoded==index_encoding then return end
    local object=self:put(encoded,nil,slot_tail and self.index_object)
    write(index_name,codec.encode(object))
    local snapshot={}
    self.loaded_index=codec.clone(index,snapshot)
    self.loaded_index.profile_objects=codec.clone(physical.profile_objects,snapshot)
    self.loaded_index.profile_progress_format=physical.profile_progress_format
    if tail then tail.value=self.loaded_index.slots end
    slot_tail=tail
    index_encoding,profile_encodings,progress_shards=encoded,encodings,shards and codec.clone(shards)
    progress_pages,progress_locations=pages,locations
    local old=self.index_object;self.index_object=object
    if self.maintenance then self.maintenance:committed(self.loaded_index,object);return end
    if old and not policy.partition_foreign then
      local used={}
      for _,key in ipairs(object.parts)do used[key]=true end
      for _,obj in pairs(physical.profile_objects or{})do for _,key in ipairs(obj.parts)do used[key]=true end end
      for _,slot in pairs(index.slots)do
        for _,key in ipairs(slot.snapshot.parts)do used[key]=true end
        for _,part in ipairs(slot.graphics or{})do
          for _,key in ipairs(part.parts)do used[key]=true end
        end
      end
      for _,key in ipairs(old.parts)do if not used[key]then host('save_delete '..key..'.mjb')end end
    end
  end
  -- The gameplay path supplies exact dirty fields/marks. Preserve published
  -- immutable descriptors and inspect only the affected bounded readmark shards.
  -- Explicit slot saves and unknown/imported mutations use commit() above.
  function store:commit_profile(profile,changes)
    if not self.loaded_index then self:load_index()end
    if changes.all or not progress_shards or self.loaded_index.profile_progress_format~=3 or policy.index_dedup==false then
      local candidate={};for k,v in pairs(self.loaded_index)do candidate[k]=v end
      candidate.profile=profile;self:commit(candidate)
      return self.loaded_index.profile
    end
    local previous=self.loaded_index
    local objects={};for k,v in pairs(previous.profile_objects or{})do objects[k]=v end
    local encodings={};for k,v in pairs(profile_encodings)do encodings[k]=v end
    local next_profile={};for k,v in pairs(previous.profile or{})do next_profile[k]=v end
    local changed_shards={}
    local changed_pages={}
    local locations={};for name,page in pairs(progress_locations)do locations[name]=page end
    local updated=false
    local function put(field,value)
      local data=codec.encode(value)
      if data==profile_encodings[field]then return false end
      objects[field]=self:put(data);encodings[field]=data;updated=true
      return true
    end
    for field in pairs(changes)do
      if field~='progress'and field~='all'then
        if put(field,profile[field])then next_profile[field]=codec.clone(profile[field])end
      end
    end
    for field,keys in pairs(changes.progress or{})do
      for key in pairs(keys)do
        local name=progress_codec.shard(field,key)
        local shard=changed_shards[name]
        if not shard then shard=codec.clone(progress_shards[name]or{});changed_shards[name]=shard end
        shard[field]=shard[field]or{}
        shard[field][key]=codec.clone(profile.progress[field][key])
      end
    end
    local function page_for(name)
      local page_name=locations[name]
      if not page_name then
        local number=0
        repeat
          page_name='progress/page/'..number
          local page=changed_pages[page_name]or progress_pages[page_name]
          local count=0;for _ in pairs(page and page.shards or{})do count=count+1 end
          if count<16 then break end
          number=number+1
        until false
        locations[name]=page_name
      end
      local page=changed_pages[page_name]
      if not page then
        page={format='MajiroProgressPage',schema=1,shards={}}
        for name,leaf in pairs(progress_pages[page_name]and progress_pages[page_name].shards or{})do page.shards[name]=leaf end
        changed_pages[page_name]=page
      end
      return page
    end
    for name,shard in pairs(changed_shards)do
      local empty=name~='progress'
      for _,marks in pairs(shard)do if next(marks)then empty=false;break end end
      if name=='progress'then
        local packed=progress_codec.pack(shard);changed_pages.progress=packed;put(name,packed)
      elseif empty then page_for(name).shards[name]=nil;locations[name]=nil
      else page_for(name).shards[name]=progress_codec.pack(shard)end
    end
    for name,page in pairs(changed_pages)do
      if name~='progress'then
        if next(page.shards)then put(name,page)
        else
          if objects[name]then updated=true end
          objects[name]=nil;encodings[name]=nil
        end
      end
    end
    if not updated then return previous.profile end
    local physical={};for k,v in pairs(previous)do physical[k]=v end
    physical.profile=nil;physical.profile_objects=objects;physical.profile_progress_format=3
    -- A failed candidate can have different aliases between profile objects
    -- and slots. Stage only metadata; the byte string and catalog are immutable.
    local tail={key='slots'}
    for k,v in pairs(slot_tail or{})do tail[k]=v end
    local encoded=codec.encode(physical,tail)
    local object=self:put(encoded,nil,slot_tail and self.index_object)
    write(index_name,codec.encode(object))
    -- Only now mutate the in-memory published view. An interrupted atomic
    -- index replacement leaves both the dirty set and previous profile intact.
    for name,shard in pairs(changed_shards)do progress_shards[name]=(name=='progress'or locations[name])and shard or nil end
    for name,page in pairs(changed_pages)do progress_pages[name]=objects[name]and page or nil end
    progress_locations=locations
    for field,keys in pairs(changes.progress or{})do
      next_profile.progress[field]=next_profile.progress[field]or{}
      for key in pairs(keys)do next_profile.progress[field][key]=codec.clone(profile.progress[field][key])end
    end
    physical.profile=next_profile;self.loaded_index=physical;self.index_object=object
    slot_tail=tail
    index_encoding,profile_encodings=encoded,encodings
    if self.maintenance then self.maintenance:committed(physical,object,true)end
    return next_profile
  end
  function store:collect(old,index)
    if self.maintenance then return end -- commit already queues the complete reference delta
    if not old or policy.partition_foreign then return end
    local used={}
    for _,key in ipairs(self.index_object and self.index_object.parts or{})do used[key]=true end
    for _,obj in pairs(self.loaded_index and self.loaded_index.profile_objects or{})do
      for _,key in ipairs(obj.parts)do used[key]=true end
    end
    for _,slot in pairs(index.slots)do
      for _,key in ipairs(slot.snapshot.parts)do used[key]=true end
      for _,object in ipairs(slot.graphics or{})do
        for _,key in ipairs(object.parts)do used[key]=true end
      end
      if slot.thumbnail then used[slot.thumbnail]=true end
    end
    for _,object in ipairs(old.graphics or{})do
      for _,key in ipairs(object.parts)do if not used[key]then host('save_delete '..key..'.mjb')end end
    end
    for _,key in ipairs(old.snapshot.parts)do if not used[key]then host('save_delete '..key..'.mjb')end end
    if old.thumbnail and not used[old.thumbnail]then host('save_delete '..old.thumbnail)end
  end
  store.exists=exists;store.digest=digest
  store.path=function(name)return 'savedata-dev/port-data/'..name end
  return store
end
return M
