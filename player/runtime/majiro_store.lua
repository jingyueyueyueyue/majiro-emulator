-- Content-addressed, atomic save objects; identical prefixes are shared by slots.
local M={}
function M.new(codec,host,identity,compatible_identities,policy)
  assert(type(identity)=='string'and #identity==64,'save source identity missing')
  local store={codec=codec,host=host,identity=identity}
  local verified_chunks={}
  local index_encoding,profile_encodings=nil,{}
  policy=policy or{}
  local index_name='index.mjs'
  local compatible={}
  local progress_codec=policy.progress_codec
  store.progress_codec=progress_codec
  for _,value in ipairs(compatible_identities or{})do compatible[value]=true end
  function store:accepts_identity(value)
    return value==identity or compatible[value]==true
  end
  local function digest(data)
    local value=host('sha256\n'..data):match('^OK ([0-9a-f]+)$')
    assert(value and #value==64,'save digest failed');return value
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
  function store:put(data,maximum)
    maximum=maximum or 56000
    local parts={}
    for at=1,#data,maximum do
      local chunk=data:sub(at,at+maximum-1);local key=digest(chunk)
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
    index.identity=identity
    local encodings={}
    if index.profile_objects then
      assert(index.profile==nil,'ambiguous save profile')
      assert(progress_codec,'save progress decoder unavailable')
      index.profile={}
      for field,object in pairs(index.profile_objects)do
        local data=self:get(object)
        local value=codec.decode(data)
        if field=='progress'then value=progress_codec.unpack(value)end
        index.profile[field]=value
        encodings[field]=data
      end
    end
    self.index_object=descriptor
    self.loaded_index=codec.clone(index)
    index_encoding,profile_encodings=encoded,encodings
    return index
  end
  function store:index_name()return index_name end
  function store:external_index_deleted()
    self.loaded_index={schema=1,identity=identity,slots={}}
    self.index_object=nil;index_encoding,profile_encodings=nil,{}
    return codec.clone(self.loaded_index)
  end
  function store:plan_commit(index)
    assert(index.identity==identity,'save plan source identity mismatch')
    local encoded=codec.encode(index)
    local parts,lengths={},{}
    for at=1,#encoded,56000 do
      local chunk=encoded:sub(at,at+55999)
      parts[#parts+1]=digest(chunk);lengths[#lengths+1]=#chunk
    end
    -- Conservative new allocation: do not credit existing deduplicated chunks.
    -- Each part and the atomic index replacement gets its real encoded size.
    lengths[#lengths+1]=#codec.encode({bytes=#encoded,parts=parts})
    return lengths
  end
  function store:commit(index)
    assert(index.identity==identity,'save source identity mismatch')
    local dedup=policy.index_dedup~=false
    local physical,encodings=index,{}
    if physical.profile and progress_codec then
      physical={};for field,value in pairs(index)do physical[field]=value end
      local published=self.loaded_index and self.loaded_index.profile_objects or{}
      local objects={}
      for field,value in pairs(index.profile)do
        if field=='progress'then value=progress_codec.pack(value)end
        local data=codec.encode(value)
        encodings[field]=data
        -- The published index already protects these immutable chunks.
        -- Rehash and write only fields with new bytes.
        objects[field]=dedup and profile_encodings[field]==data and published[field]or self:put(data)
      end
      physical.profile=nil;physical.profile_objects=objects
    end
    local encoded=codec.encode(physical)
    if dedup and encoded==index_encoding then return end
    local object=self:put(encoded)
    write(index_name,codec.encode(object))
    self.loaded_index=codec.clone(index)
    self.loaded_index.profile_objects=codec.clone(physical.profile_objects)
    index_encoding,profile_encodings=encoded,encodings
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
