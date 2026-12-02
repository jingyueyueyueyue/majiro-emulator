-- Target allocation policy v1. Counts target filesystem allocation units and
-- formats REQUIRED space. These are not measured PSP firmware size outputs.
local M={hashes={sizes=1230063,receipt=191723773}}
local POLICY='target-profile-upper-bound-v1'
local function signed(value)return value>=2147483648 and value-4294967296 or value end
function M.install(define,state,options,saves)
  local codec=options.modules('runtime/majiro_codec.lua')
  local generation,current=0,{generation=0,status=0,error=''}
  local function integer(n)return type(n)=='number'and n%1==0 and n>=0 and n<=2147483647 end
  local function space(bytes)
    -- Pinned public PPSSPP GetSpaceText(roundUp=true) compatibility policy.
    local suffix={'B','KB','MB','GB','TB'};local i=1
    while bytes>=1024 and i<#suffix do bytes=math.floor((bytes+1023)/1024);i=i+1 end
    local text=tostring(bytes)..' '..suffix[i]
    assert(#text<=7,'required-space text exceeds original field')
    text=text..string.rep('\0',8-#text)
    return(text:gsub('.',function(ch)return string.format('%02x',string.byte(ch))end))
  end
  define(M.hashes.sizes,function(vm,args)
    assert(#args==5,'PSP target size signature')
    for _,value in ipairs(args)do assert(integer(value),'PSP target size argument')end
    assert(args[4]>0 and args[4]<=1024*1024 and args[5]>0,'PSP target profile bound')
    assert(generation<2147483647,'PSP target size generation exhausted')
    generation=generation+1
    current={generation=generation,status=0,error='',policy=POLICY}
    local ok,why=pcall(function()
      assert(options.store and options.storage,'target allocation provider unavailable')
      local persistent=codec.clone(vm.globals[0])
      local committed=options.store:load_index()
      local saved=committed.profile and committed.profile.persistent_globals or{}
      local version,length=saved[args[2]],saved[args[3]]
      local present=version==args[5]and length==args[4]
      local values={};for n=0,args[4]-1 do values[n]=255 end
      -- Every byte in the real original buffer is0..255. The same codec's
      -- dense255 array bounds its serialized length without changing source.
      persistent[args[1]]={kind='array',element_type=0,dims={args[4]},values=values}
      persistent[args[2]]=args[5];persistent[args[3]]=args[4]
      local lengths=saves.plan_profile(vm,persistent)
      local rows={'psp_allocation_probe'};local serialized=0
      for _,size in ipairs(lengths)do rows[#rows+1]=tostring(size);serialized=serialized+size end
      local reply=options.storage(table.concat(rows,'\n'))
      local outcome,unit,free,required,allocated
      if type(reply)=='string'then outcome,unit,free,required,allocated=reply:match('^OK (%a+) (%d+) (%d+) (%d+) (%d+)$')end
      unit,free,required,allocated=tonumber(unit),tonumber(free),tonumber(required),tonumber(allocated)
      assert((outcome=='allocated'or outcome=='insufficient')and unit and unit>0 and free and free<=4294967295
        and required and required>0 and required<=2147483647 and allocated,'invalid actual allocation receipt: '..tostring(reply))
      if outcome=='allocated'then assert(allocated>=required,'allocation receipt did not cover plan')end
      current.unit=unit;current.free=signed(free);current.required=required
      current.bytes=tostring(required*unit);current.serialized=tostring(serialized);current.allocated=tostring(allocated*unit)
      current.rawhex=space(required*unit)
      current.result=present and 0 or signed(0x801103c7)
      if outcome=='insufficient'then
        assert(free<required,'insufficient receipt lacks an actual allocation deficit')
        current.result=signed(0x801103c7)
      end
      current.status=1
    end)
    if not ok then current.status=-1;current.error=tostring(why)end
    return generation
  end)
  define(M.hashes.receipt,function(vm,args)
    assert(#args==2 and integer(args[1])and integer(args[2]),'PSP target size receipt signature')
    local id,field=args[1],args[2]
    assert(field<=10,'unknown target size receipt field')
    if id~=current.generation or id==0 then return(field>=4 and field~=7)and'stale target size generation'or-2 end
    if field==0 then return current.status end
    if field==5 then return current.error end
    if field==6 then return current.policy end
    assert(current.status==1,'target size fields are unavailable')
    return({current.result,current.required,current.free,current.rawhex,false,false,current.unit,
      current.bytes,current.serialized,current.allocated})[field]
  end)
end
return M
