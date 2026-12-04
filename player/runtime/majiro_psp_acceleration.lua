-- Explicit PSP rendering extensions; all coordinates are physical pixels.
local M={hashes={blitmod=0x50535001,glyph9=0x50535002,fadetablecopy=0x50535003,data=0x50535004,
  texture_cache=0x50535005,projquad=0x50535006,filltri=0x50535007,textrun=0x50535008,trig=0x50535009,clock=0x5053500A,
  history_prepare=0x5053500B,bytecopy=0x5053500C,bytepack=0x5053500D}}
local clock_fields={[0]=11,5,6,12}
local display_fields={[0]=14,15,17,18,16}
local history_hex={}
for n=0,255 do history_hex[n]=string.format('%02x',n)end
local history_punctuation={[0x41]=true,[0x42]=true,[0x76]=true,[0x78]=true,[0x6a]=true,[0x40]=true}
local function history_array(array,element,length)
  assert(type(array)=='table'and array.kind=='array'and array.element_type==element
    and #array.dims==1 and array.dims[1]==length and type(array.values)=='table','PSP history array signature')
  return array.values
end
local function history_byte(values,offset)
  local value=values[offset]or 0
  assert(type(value)=='number'and value%1==0 and value>=0 and value<=255,'PSP history byte value')
  return value
end
local function history_lines(bytes)
  local i,x,lines=1,0,1
  while i<=#bytes do
    local lead=bytes[i]
    if lead==37 then
      i=i+1
      if i>#bytes then break end
      if bytes[i]==78 then i=i+1;lines=lines+1;x=0 end
    else
      local width=((lead>=129 and lead<=159)or(lead>=224 and lead<=252))and 2 or 1
      local lookahead=width
      if i<#bytes and lead==129 and history_punctuation[bytes[i+1]]then width=2;lookahead=0 end
      if x+lookahead>=53 then lines=lines+1;x=0 end
      i=i+width;x=x+width
    end
  end
  return lines
end
local function history_prepare(args)
  assert(#args==4,'PSP history prepare signature')
  local bank=history_array(args[1],0,1196*1024)
  local head=args[2]
  assert(type(head)=='number'and head%1==0 and head>=0 and head<1024,'PSP history head')
  local rows=history_array(args[3],0,512*1024)
  local texts=history_array(args[4],2,1024)
  local staged={}
  local source=(head+1023)%1024
  local count,total=0,0
  -- Read and validate before committing output arrays. Original strcpy retains
  -- stale bytes after its terminator; chapter markers can spill into the next
  -- prepared row, so preserve the exact sequential writes rather than pad rows.
  while count<1024 and history_byte(bank,source*1196+8)~=0 do
    local offset=source*1196
    local bytes,hex={},{}
    for n=8,511 do
      local value=history_byte(bank,offset+n)
      if value==0 then break end
      bytes[#bytes+1]=value;hex[#hex+1]=history_hex[value]
      assert(n<511,'PSP history text lacks terminator')
    end
    local kind=history_byte(bank,offset)+history_byte(bank,offset+1)*256
      +history_byte(bank,offset+2)*65536+history_byte(bank,offset+3)*16777216
    local text=table.concat(hex)
    if kind==20 then
      local expanded={45,32}
      for _,value in ipairs(bytes)do expanded[#expanded+1]=value end
      for _,value in ipairs{32,115,116,97,114,116,32,45}do expanded[#expanded+1]=value end
      bytes=expanded;text='2d20'..text..'207374617274202d'
    end
    assert(count*512+4+#bytes<512*1024,'PSP history prepared overflow')
    local lines=history_lines(bytes)%256
    staged[count+1]={index=source,bytes=bytes,text=text,lines=lines}
    total=total+(lines>=128 and lines-256 or lines)
    count=count+1;source=(source+1023)%1024
  end
  for _,n in ipairs{0,1,2,3,4,511}do rows[n]=0 end
  for n,record in ipairs(staged)do
    local offset=(n-1)*512
    texts[n-1]=record.text
    for i,value in ipairs(record.bytes)do rows[offset+3+i]=value end
    rows[offset+4+#record.bytes]=0
    rows[offset+511]=record.lines
    local index=record.index
    for i=0,3 do rows[offset+i]=index%256;index=math.floor(index/256)end
  end
  args[3].revision=(args[3].revision or 0)+1
  args[4].revision=(args[4].revision or 0)+1
  return{kind='array',element_type=0,dims={2},values={[0]=count,[1]=total}}
end
local function bytepack(args)
  -- Explicit MJO values and descriptors; no source globals or game addresses.
  -- descriptor = byte offset + 65536 * width, width in {1,2,4}.
  assert(#args>=1 and #args%2==1,'PSP bytepack signature')
  local destination=args[1]
  assert(type(destination)=='table'and destination.kind=='array'and destination.element_type==0
    and #destination.dims==1 and type(destination.values)=='table','PSP bytepack array')
  local staged={}
  for index=2,#args,2 do
    local descriptor,value=args[index],args[index+1]
    assert(type(descriptor)=='number'and descriptor%1==0 and descriptor>=0,'PSP bytepack descriptor')
    local width,offset=math.floor(descriptor/65536),descriptor%65536
    assert((width==1 or width==2 or width==4)and offset+width<=destination.dims[1],'PSP bytepack bounds')
    assert(type(value)=='number'and value%1==0 and value>=-2147483648 and value<=4294967295,'PSP bytepack word')
    value=value%4294967296
    for byte=0,width-1 do
      staged[offset+byte]=value%256
      value=math.floor(value/256)
    end
  end
  -- All descriptors and values were checked before the first destination write.
  for offset,value in pairs(staged)do destination.values[offset]=value end
  if #args>1 then destination.revision=(destination.revision or 0)+1 end
  return 0
end
local function bytecopy(args)
  assert(#args==5,'PSP bytecopy signature')
  local source,source_at,destination,destination_at,count=args[1],args[2],args[3],args[4],args[5]
  local function array(a)
    assert(type(a)=='table'and a.kind=='array'and a.element_type==0 and #a.dims==1
      and type(a.values)=='table','PSP bytecopy array')
  end
  array(source);array(destination)
  for _,n in ipairs{source_at,destination_at,count}do
    assert(type(n)=='number'and n%1==0 and n>=0,'PSP bytecopy range')
  end
  assert(source_at+count<=source.dims[1]and destination_at+count<=destination.dims[1],'PSP bytecopy bounds')
  local staged={}
  for n=0,count-1 do staged[n]=history_byte(source.values,source_at+n)end
  -- ldelem materializes sparse integer-array defaults when reading. Preserve
  -- that source representation after validation, without a write revision.
  for n=0,count-1 do
    if source.values[source_at+n]==nil then source.values[source_at+n]=0 end
  end
  for n=0,count-1 do destination.values[destination_at+n]=staged[n]end
  if count>0 then destination.revision=(destination.revision or 0)+1 end
  return 0
end
function M.install(define,state,options)
  for name,hash in pairs(M.hashes)do
    local operation=name
    if operation=='bytepack'then
      define(hash,function(_,args)return bytepack(args)end)
    elseif operation=='bytecopy'then
      define(hash,function(_,args)return bytecopy(args)end)
    elseif operation=='history_prepare'then
      define(hash,function(_,args)return history_prepare(args)end)
    elseif operation=='clock'then
      define(hash,function(vm,args)
        assert(#args==6 and type(args[1])=='table','standard clock signature')
        -- These captures are immutable until a mutating kernel action. Read
        -- their few words directly, avoiding a native transition per field.
        local action,values=args[2],args[1].values
        if action==9 then
          local generation=args[3]
          if (values[10]or 0)==0 or generation~=(values[0]or 0)or generation~=(values[11]or 0)then return -1 end
          local index=clock_fields[args[4]]
          return index and(values[index]or 0)or -1
        elseif action==11 then
          if (values[14]or 0)==0 then return -1 end
          if args[3]==0 then return 1 end
          local index=display_fields[args[3]]
          return index and(values[index]or 0)or -1
        elseif action==12 then
          local value=(1060-(values[9]or 0))%4294967296
          if value>=2147483648 then value=value-4294967296 end
          return value<0 and math.ceil(value/60)or math.floor(value/60)
        end
        if not options.psp_raster then vm:fail('standard clock native provider unavailable')end
        return options.psp_raster('clock',args)
      end)
    elseif operation=='trig'then
      define(hash,function(_,args)
        local value,mode=args[1],args[2]
        assert(#args==2 and type(value)=='number'and(mode==0 or mode==1),'PSP trigonometry signature')
        if options.psp_trig then return options.psp_trig(value,mode) end
        return 2.0 -- Outside the range of sinf/cosf. The MJO calls its source fallback.
      end,1)
    elseif operation=='textrun'then
      define(hash,function(vm,args)
        assert(#args==8 and type(args[1])=='string','PSP text run signature')
        local words={'textrun'}
        for n=2,8 do assert(type(args[n])=='number'and args[n]%1==0,'text run integer');words[#words+1]=tostring(args[n])end
        local reply=options.graphics(table.concat(words,' ')..'\n'..args[1])
        assert(reply:sub(1,2)=='OK',reply);state.dirty=true
        return tonumber(reply:match('^OK (%d+)$'))
      end)
    elseif operation=='filltri'then
      define(hash,function(vm,args)
        if #args==4 then
          assert(type(args[1])=='table','PSP ellipse record array required')
          if not options.psp_raster then vm:fail('PSP native raster provider unavailable')end
          assert(options.psp_raster('ellipse',args)==0,'PSP ellipse rejected')
          state.dirty=true
          return 0
        end
        assert(#args==13,'PSP triangle signature')
        local words={'filltri',tostring(args[11]),tostring(args[13])}
        for n=1,9 do words[#words+1]=string.format('%.9g',args[n])end
        words[#words+1]=string.format('%.0f',args[10]%4294967296)
        words[#words+1]=tostring(args[12])
        local reply=options.graphics(table.concat(words,' '))
        assert(reply:sub(1,2)=='OK',reply);state.dirty=true;return 0
      end)
    elseif operation=='texture_cache'then
      define(hash,function(vm,args)
        assert(#args==3,'PSP texture cache signature')
        if not options.psp_raster then vm:fail('PSP native raster provider unavailable')end
        return options.psp_raster('cache',args[1],args[2],args[3])
      end)
    elseif operation=='projquad'then
      define(hash,function(vm,args)
        assert(#args==11,'PSP projected quad signature')
        if not options.psp_raster then vm:fail('PSP native raster provider unavailable')end
        local result=options.psp_raster('quad',args)
        state.dirty=true
        if result then
          local point=assert(vm.globals[1][0x50535401],'PSP quad point array missing')
          point.values[0],point.values[1]=result[1],result[2]
        end
        return 0
      end)
    elseif operation=='data'then
      define(hash,function(vm,args)
        assert(#args==2,'PSP runtime data signature')
        if not options.psp_data then vm:fail('PSP runtime data provider unavailable')end
        return options.psp_data(args[1],args[2])
      end)
    elseif operation=='glyph9'then
      define(hash,function(vm,args)
        if #args==10 then
          assert(type(args[1])=='table','PSP glyph batch array required')
          if not options.psp_raster then vm:fail('PSP native raster provider unavailable')end
          assert(options.psp_raster('glyph9_batch',args)==0,'PSP glyph batch rejected')
          if args[3]>0 then state.dirty=true end
          return 0
        end
        assert(#args==9,'PSP glyph signature')
        local values={'glyph9'}
        for n,value in ipairs(args)do
          assert(type(value)=='number'and value==value and value%1==0,'PSP glyph integer required')
          values[n+1]=string.format('%.0f',n==7 and value%4294967296 or value)
        end
        local reply=options.graphics(table.concat(values,' '))
        if type(reply)~='string'or reply:sub(1,2)~='OK'then vm:fail('PSP glyph raster failed: '..tostring(reply))end
        state.dirty=true
        return 0
      end)
    else
    define(hash,function(vm,args)
      local count=operation=='blitmod'and 7 or 13
      assert(#args==count,'PSP accelerated pixel signature')
      local values={operation}
      for _,value in ipairs(args)do
        assert(type(value)=='number'and value==value and value%1==0,'PSP pixel integer required')
        values[#values+1]=string.format('%.0f',value<0 and value%4294967296 or value)
      end
      -- Signed positions stay signed. Only the packed modulation/color word
      -- uses the unsigned transport accepted by the native pixel parser.
      for n,value in ipairs(args)do
        if not(operation=='blitmod'and n==7 or operation=='glyph9'and n==7)then
          values[n+1]=string.format('%.0f',value)
        end
      end
      local reply=options.graphics(table.concat(values,' '))
      if type(reply)~='string'or reply:sub(1,2)~='OK'then vm:fail('PSP raster failed: '..tostring(reply))end
      state.dirty=true
      return 0
    end)
    end
  end
end
return M
