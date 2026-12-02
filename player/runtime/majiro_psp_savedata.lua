-- Interactive original mode7 compatibility over the target save namespace.
-- Host list tokens bind canonical roots and exact index bytes; this module
-- decodes the production data codec and retains objects used by every other
-- partition in the selected root before asking for one atomic index removal.
local M={hashes={begin=3460108309,receipt=3461051730}}
function M.install(define,state,options,saves)
  local codec=options.modules('runtime/majiro_codec.lua')
  local json=options.modules('runtime/majiro_json.lua')
  local generation,current=0,{generation=0,status=0,error=''}
  local function integer(n)return type(n)=='number'and n%1==0 and n>=0 and n<=2147483647 end
  local function key(n)return n<0 and n+4294967296 or n end
  local function text(request)
    local reply=assert(options.storage,'savedata namespace storage unavailable')(request)
    assert(type(reply)=='string'and reply:sub(1,8)=='OK data\n','savedata namespace request failed: '..tostring(reply))
    return reply:sub(9)
  end
  local function digest(data)
    local reply=options.storage('sha256\n'..data)
    local value=type(reply)=='string'and reply:match('^OK ([0-9a-f]+)$')
    assert(value and #value==64,'savedata namespace digest failed');return value
  end
  local function read(row,name)return text('psp_savedata_read '..row.id..' '..name)end
  local function object(row,descriptor,refs)
    assert(type(descriptor)=='table'and type(descriptor.parts)=='table'and integer(descriptor.bytes)
      and descriptor.bytes<=32*1024*1024,'invalid savedata index descriptor')
    local chunks,size={},0
    for _,part in ipairs(descriptor.parts)do
      assert(type(part)=='string'and #part==64 and not part:find('[^0-9a-f]'),'invalid savedata object key')
      refs[part..'.mjb']=true
      local data=read(row,part..'.mjb');assert(digest(data)==part,'savedata index integrity failure')
      size=size+#data;assert(size<=descriptor.bytes,'savedata index size mismatch');chunks[#chunks+1]=data
    end
    assert(size==descriptor.bytes,'truncated savedata index');return table.concat(chunks)
  end
  local function references(value,refs,seen,depth)
    if type(value)~='table'then return end
    seen=seen or{};if seen[value]then return end;seen[value]=true;depth=(depth or 0)+1
    assert(depth<=256,'savedata index nesting limit')
    if value.parts~=nil then
      assert(type(value.parts)=='table'and integer(value.bytes),'invalid nested savedata descriptor')
      for _,part in ipairs(value.parts)do
        assert(type(part)=='string'and #part==64 and not part:find('[^0-9a-f]'),'invalid nested savedata object')
        refs[part..'.mjb']=true
      end
    end
    if value.thumbnail~=nil then
      assert(type(value.thumbnail)=='string'and value.thumbnail:match('^thumb_[A-Za-z0-9_-]+%.png$'),'invalid savedata thumbnail')
      refs[value.thumbnail]=true
    end
    for _,child in pairs(value)do references(child,refs,seen,depth)end
  end
  local function dialog(action)
    local provider=assert(options.psp_dialog or options.dialog,'savedata list UI unavailable')
    return provider(action,current.token,393217,current.message,'')
  end
  local function refresh(notice)
    local catalog=json.decode(text('psp_savedata_catalog'))
    assert(catalog.schema==1 and catalog.scope=='target-namespace-all-partitions'and type(catalog.entries)=='table','invalid savedata namespace catalog')
    current.rows,current.byid={},{}
    for _,row in ipairs(catalog.entries)do
      assert(type(row.id)=='string'and row.id:match('^[0-9]+%-[0-9]+$')and not current.byid[row.id]
        and type(row.root)=='string'and type(row.index)=='string'and type(row.fingerprint)=='string'
        and #row.fingerprint==64 and not row.fingerprint:find('[^0-9a-f]'),'invalid savedata catalog entry')
      local raw=read(row,row.index);assert(digest(raw)==row.fingerprint,'savedata index changed while reading catalog')
      local refs={};local index=codec.decode(object(row,codec.decode(raw),refs))
      assert(index.schema==1 and type(index.identity)=='string'and type(index.slots)=='table','invalid target savedata index')
      references(index,refs);row.refs=refs
      row.active=row.current_root==true and options.store and row.index==options.store:index_name()or false
      local count=0;for _ in pairs(index.slots)do count=count+1 end
      row.records=count;current.rows[#current.rows+1]=row;current.byid[row.id]=row
    end
    local visible=json.array()
    for _,row in ipairs(current.rows)do
      visible[#visible+1]={id=row.id,title=row.title,game=row.game,variant=row.variant,index=row.index,
        active=row.active,records=row.records,modified=row.modified}
    end
    current.round=current.round+1;current.token='psp-savedata-'..generation..'-'..current.round
    current.empty=#visible==0
    current.message=json.encode{schema=1,scope=catalog.scope,entries=visible,notice=notice}
    assert(dialog('begin')=='pending','savedata list UI admission failed')
  end
  local function fail(reason)
    pcall(dialog,'cancel');current.status=-1;current.error=tostring(reason)
  end
  define(M.hashes.begin,function(vm,args)
    assert(#args==3,'savedata list begin signature')
    local keys,seen={},{}
    for _,n in ipairs(args)do
      assert(type(n)=='number'and n%1==0 and n>=-2147483648 and n<=2147483647,'savedata profile key')
      n=key(n);assert(not seen[n],'duplicate savedata profile key');seen[n]=true;keys[#keys+1]=n
    end
    assert(current.generation==0 or current.status~=0,'savedata list already pending')
    assert(generation<2147483647,'savedata list generation exhausted');generation=generation+1
    current={generation=generation,status=0,error='',result=0,deleted=0,round=0,keys=keys}
    local ok,why=pcall(refresh);if not ok then fail(why)end
    return generation
  end)
  define(M.hashes.receipt,function(vm,args)
    assert(#args==2 and integer(args[1])and integer(args[2])and args[2]<=3,'savedata list receipt signature')
    local id,field=args[1],args[2]
    if id~=current.generation or id==0 then return field==2 and'stale savedata list generation'or-2 end
    if field==0 and current.status==0 then
      local ok,why=pcall(function()
        local result=dialog('poll');if result=='pending'then return end
        local raw=type(result)=='string'and result:match('^data ([0-9a-f]+)$')
        assert(raw and #raw%2==0,'invalid savedata list UI response: '..tostring(result))
        local answer=json.decode((raw:gsub('..',function(hex)return string.char(tonumber(hex,16))end)))
        if answer.action=='close'then
          current.status=1;current.result=current.deleted>0 and 0 or current.empty and -2146368702 or 1
          return
        end
        assert(answer.action=='delete'and type(answer.id)=='string','invalid savedata list UI action')
        local selected=assert(current.byid[answer.id],'stale savedata selection')
        local keep,partitions={},json.array()
        for _,row in ipairs(current.rows)do if row.root==selected.root then
          partitions[#partitions+1]={name=row.index,fingerprint=row.fingerprint}
          if row~=selected then for name in pairs(row.refs)do keep[name]=true end end
        end end
        local collect=json.array();for name in pairs(selected.refs)do if not keep[name]then collect[#collect+1]=name end end
        table.sort(collect)
        local outcome=json.decode(text('psp_savedata_delete\n'..json.encode{id=selected.id,
          fingerprint=selected.fingerprint,indexes=partitions,collect=collect}))
        assert(type(outcome.removed)=='boolean'and type(outcome.error)=='string','invalid savedata deletion receipt')
        if outcome.removed then
          current.deleted=current.deleted+1
          if selected.active then
            saves.external_index_deleted()
            for _,hash in ipairs(current.keys)do vm.globals[0][hash]=nil end
          end
        end
        if outcome.error~=''then current.status=1;current.result=-2146368699;current.error=outcome.error;return end
        assert(outcome.removed,'savedata deletion did not remove selected index')
        refresh()
      end)
      if not ok then fail(why)end
    end
    if field==0 then return current.status end
    if field==1 then return current.result end
    if field==2 then return current.error end
    return current.deleted
  end)
end
return M
