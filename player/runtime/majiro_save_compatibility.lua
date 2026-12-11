-- Upgrade only recognized same-game identities; old indexes remain immutable.
local M={}
local audio_fields={'musicvolume','soundvolume','voicevolume'}

local function portable_audio(profile)
  local settings=type(profile)=='table'and profile.settings
  if type(settings)~='table'then return nil end
  local result={}
  for _,field in ipairs(audio_fields)do
    local value=settings[field]
    if type(value)~='number'or value<0 or value>1000 or value%1~=0 then return nil end
    result[field]=value
  end
  return result
end

function M.new(store,host,json,resources,validate)
  local codec=store.codec
  local accepted={[store.identity]=true}
  local response=host('save_legacy_identity')
  local previous=response:match('^OK ([0-9a-f]+)$')
  assert(previous and #previous==64,'legacy source identity missing')
  if resources.text then previous=store.digest(previous..resources.text.identity)end
  accepted[previous]=true
  local api={}
  function api.accepts(value)return accepted[value]==true end
  local function read(root,name)
    local result=host('save_legacy_read '..root..' '..name)
    if result=='OK absent'then return nil end
    assert(result:sub(1,8)=='OK data\n','legacy save read failed')
    return result:sub(9)
  end
  local function object(root,descriptor)
    assert(type(descriptor)=='table'and type(descriptor.parts)=='table'
      and type(descriptor.bytes)=='number'and descriptor.bytes>=0
      and descriptor.bytes<=32*1024*1024,'invalid legacy save object')
    local pieces,size={},0
    for _,part in ipairs(descriptor.parts)do
      assert(type(part)=='string'and #part==64 and not part:find('[^0-9a-f]'),
        'invalid legacy object key')
      local data=assert(read(root,part..'.mjb'),'legacy object missing')
      assert(store.digest(data)==part,'legacy object integrity failure')
      size=size+#data;assert(size<=descriptor.bytes,'legacy object exceeds size')
      pieces[#pieces+1]=data
    end
    assert(size==descriptor.bytes,'legacy object is truncated')
    return table.concat(pieces)
  end
  local function profile(root,index)
    if type(index.profile)=='table'then return index.profile end
    if type(index.profile_objects)~='table'then return nil end
    assert(store.progress_codec,'legacy profile decoder unavailable')
    local result={}
    local sharded=index.profile_progress_format==2 or index.profile_progress_format==3
    if sharded then result.progress={} end
    for field,descriptor in pairs(index.profile_objects)do
      local value=codec.decode(object(root,descriptor))
      if field=='progress'or(sharded and field:sub(1,9)=='progress/')then
        value=store.progress_codec.unpack(value)
        if sharded then store.progress_codec.merge(result.progress,value)
        else result.progress=value end
      else result[field]=value end
    end
    return result
  end
  function api.recover()
    local value=host('save_legacy_catalog')
    assert(value:sub(1,8)=='OK data\n','legacy catalog unavailable')
    local sources=json.decode(value:sub(9))
    local index=store:load_index()
    local changed=false
    local recovered,rejected,conflicts=0,0,0
    local had_slots=next(index.slots)~=nil
    local needs_profile=not had_slots and index.profile==nil
    local profile_recovered=false
    local newest_audio,newest_audio_time
    index.recovered=index.recovered or{}
    for _,source in ipairs(sources)do
      if not(source.root==0 and source.name==store:index_name())then
        local ok,problem=pcall(function()
          local encoded=assert(read(source.root,source.name),'legacy index missing')
          local receipt=store.digest(source.root..'/'..source.name..'\n'..encoded)
          if index.recovered[receipt]then return end
          local old=codec.decode(object(source.root,codec.decode(encoded)))
          -- The active root index is the same game's previous local save
          -- partition. Allow it through the upgrade validator when a text
          -- patch revision changed its identity; companion roots still need
          -- an explicitly recognized identity.
          local same_directory_root=source.root==0 and source.name=='index.mjs'
          -- New script partitions can reuse master volumes from the same
          -- game and mode without accepting foreign checkpoints or globals.
          local modified=source.modified_ms
          if needs_profile and source.root==0 and type(modified)=='number'
             and modified>0 and (not newest_audio_time or modified>newest_audio_time)
             and old.schema==1 and type(old.identity)=='string'
             and #old.identity==64 and source.name=='index_'..old.identity..'.mjs'then
            local audio=portable_audio(profile(source.root,old))
            if audio then newest_audio,newest_audio_time=audio,modified end
          end
          if not api.accepts(old.identity)and not same_directory_root then return end
          assert(old.schema==1 and type(old.slots)=='table','invalid legacy index')
          local candidate=codec.clone(index)
          local imported=0
          local all_valid=true
          for slot,record in pairs(old.slots)do
            if candidate.slots[slot]then
              conflicts=conflicts+1
            else
              local valid,why=pcall(function()
                local packet=codec.decode(object(source.root,record.snapshot))
                assert(packet.identity==old.identity and packet.schema==1,'legacy checkpoint identity differs')
                local copy=codec.clone(record)
                local graphics,commands={},{}
                for _,entry in ipairs(record.graphics or{})do
                  local data=object(source.root,entry)
                  local batch=data:sub(1,5)=='MJS1\n'and codec.decode(data)or data
                  assert(type(batch)=='string'and batch:sub(1,6)=='batch\n','legacy graphics format')
                  local offset=7
                  while offset<=#batch do
                    local ending=assert(batch:find('\n',offset,true),'legacy graphics length missing')
                    local length=assert(tonumber(batch:sub(offset,ending-1)),'legacy graphics length invalid')
                    assert(length>0 and length%1==0 and ending+length<=#batch,'legacy graphics truncated')
                    commands[#commands+1]=batch:sub(ending+1,ending+length)
                    offset=ending+length+1
                  end
                  graphics[#graphics+1]=data
                end
                local checked=packet
                if packet.progress_format==1 then
                  assert(store.progress_codec,'legacy progress decoder unavailable')
                  checked=codec.clone(packet)
                  checked.state.progress=store.progress_codec.unpack(checked.state.progress)
                  checked.progress_format=nil
                end
                validate(checked,commands)
                if record.thumbnail then
                  assert(host('save_legacy_copy '..source.root..' '..record.thumbnail)=='OK',
                    'legacy thumbnail copy failed')
                end
                for i,data in ipairs(graphics)do graphics[i]=store:put(data)end
                packet.identity=store.identity
                copy.snapshot=store:put(codec.encode(packet));copy.graphics=graphics
                candidate.slots[slot]=copy;imported=imported+1
              end)
              if not valid then
                all_valid=false;rejected=rejected+1
                if M.log then M.log('legacy slot '..tostring(slot)..': '..tostring(why))end
              end
            end
          end
          if needs_profile and not profile_recovered and all_valid then
            local recovered_profile=profile(source.root,old)
            if type(recovered_profile)=='table'then
              candidate.profile=codec.clone(recovered_profile);profile_recovered=true
            end
          end
          -- A receipt is published in the same atomic index as recovered slots.
          -- Deleted recovered slots therefore stay deleted on later launches.
          if all_valid then candidate.recovered[receipt]=true end
          index=candidate
          if imported>0 or all_valid or profile_recovered then changed=true end
          recovered=recovered+imported
        end)
        if not ok then
          rejected=rejected+1
          if M.log then M.log('legacy index '..tostring(source.name)..': '..tostring(problem))end
        end
      end
    end
    if newest_audio then
      index.profile=index.profile or{}
      if type(index.profile.settings)~='table'then index.profile.settings={}end
      for field,value in pairs(newest_audio)do index.profile.settings[field]=value end
      changed=true
    end
    if changed then store:commit(index)end
    return {recovered=recovered,rejected=rejected,conflicts=conflicts}
  end
  return api
end
return M
