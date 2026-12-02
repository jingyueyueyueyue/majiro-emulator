-- Explicit target compatibility extension for the original resettable VTimer.
-- It is separate from display callback samples and stock Majiro's clock.
local M={}
M.hashes={create=4126767243,start=3669724420,stop=2765285531,capture=3682728001,
  field=506961363,set=3589958860,delete=1077798135,rtc_capture=2868306825,rtc_field=2360306665}
function M.install(define,state,options)
  local captured,rtc
  local function integer(value,minimum)
    return type(value)=='number'and value%1==0 and value>=(minimum or -2147483648)and value<=2147483647
  end
  local function host(vm,...)
    if not options.psp_vtimer then vm:fail('PSP virtual timer provider unavailable')end
    return options.psp_vtimer(...)
  end
  define(M.hashes.create,function(vm,args)
    assert(#args==0,'PSP virtual timer create signature')
    local generation=host(vm,'create')
    if not integer(generation,1)then vm:fail('invalid PSP virtual timer generation')end
    captured=nil
    return generation
  end)
  for _,name in ipairs({'start','stop','delete','set'})do
    local operation=name
    define(M.hashes[operation],function(vm,args)
      assert(#args==(operation=='set'and 3 or 1)and integer(args[1],1),'PSP virtual timer mutation signature')
      if operation=='set'then assert(integer(args[2])and integer(args[3]),'PSP virtual timer words')end
      if host(vm,operation,args[1],args[2],args[3])~=0 then vm:fail('PSP virtual timer mutation rejected')end
      captured=nil
      return 0
    end)
  end
  define(M.hashes.capture,function(vm,args)
    assert(#args==1 and integer(args[1],1),'PSP virtual timer capture signature')
    local snapshot=host(vm,'capture',args[1])
    if type(snapshot)~='table'then vm:fail('PSP virtual timer snapshot missing')end
    local values={snapshot.generation,snapshot.low,snapshot.high,snapshot.running}
    for n=1,4 do if not integer(values[n])then vm:fail('invalid PSP virtual timer word')end end
    if values[1]~=args[1]or(values[4]~=0 and values[4]~=1)then vm:fail('invalid PSP virtual timer snapshot')end
    captured=values
    return 0
  end)
  define(M.hashes.field,function(vm,args)
    assert(#args==2 and integer(args[1],1)and integer(args[2],0)and args[2]<=3,'PSP virtual timer field signature')
    if not captured or captured[1]~=args[1]then vm:fail('PSP virtual timer snapshot missing or stale')end
    return captured[args[2]+1]
  end)
  define(M.hashes.rtc_capture,function(vm,args)
    assert(#args==0,'PSP local clock capture signature')
    local value=host(vm,'rtc')
    if type(value)~='table'then vm:fail('PSP local clock snapshot missing')end
    local values={value.year,value.month,value.day,value.hour,value.minute,value.second,value.microsecond}
    local limits={{1,65535},{1,12},{1,31},{0,23},{0,59},{0,60},{0,999999}}
    for n=1,7 do
      if not integer(values[n],limits[n][1])or values[n]>limits[n][2]then vm:fail('invalid PSP local clock field')end
    end
    rtc=values
    return 0
  end)
  define(M.hashes.rtc_field,function(vm,args)
    assert(#args==1 and integer(args[1],0)and args[1]<=6,'PSP local clock field signature')
    if not rtc then vm:fail('PSP local clock has not been captured')end
    return rtc[args[1]+1]
  end)
end
return M
