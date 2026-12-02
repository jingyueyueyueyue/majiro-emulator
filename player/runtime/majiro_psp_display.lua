-- Explicit target-host display evidence, not a stock Majiro/PSP clock syscall.
local M={}
M.hashes={capture=1557916375,field=3348183648,owner=1392810308,present=714727973}
function M.install(define,state,options)
  local captured
  local function integer(value,minimum)
    return type(value)=='number'and value%1==0 and value>=(minimum or -2147483648)and value<=2147483647
  end
  local function host(vm,action,argument)
    if not options.psp_display then vm:fail('PSP display evidence provider unavailable')end
    return options.psp_display(action,argument)
  end
  define(M.hashes.capture,function(vm,args)
    assert(#args==0,'PSP display capture signature')
    local result=host(vm,'capture')
    if type(result)~='table'then vm:fail('display callback snapshot missing')end
    local values={result.ready,result.vcount,result.clock_low,result.clock_high,result.epoch}
    for n=1,5 do if not integer(values[n])then vm:fail('invalid display callback word')end end
    if values[1]~=0 and values[1]~=1 then vm:fail('invalid display callback readiness')end
    if values[1]==0 and(values[3]~=0 or values[4]~=0)then vm:fail('unready display timestamp was not cleared')end
    captured=values
    return captured[1]
  end)
  define(M.hashes.field,function(vm,args)
    assert(#args==1 and integer(args[1],0)and args[1]<=4,'PSP display field signature')
    if not captured then vm:fail('display callback snapshot has not been captured')end
    return captured[args[1]+1]
  end)
  define(M.hashes.owner,function(vm,args)
    assert(#args==1 and(args[1]==0 or args[1]==1),'PSP display owner signature')
    if host(vm,'owner',args[1])~=0 then vm:fail('PSP display owner rejected')end
    -- Share only an accepted owner change with media playback. Each movie
    -- captures its skip policy when started, before the provider sees it.
    state.psp_display_owner=args[1]==1
    return 0
  end)
  define(M.hashes.present,function(vm,args)
    assert(#args==1 and integer(args[1],1),'PSP present page signature')
    if not state.pages[args[1]]then vm:fail('PSP present source page missing')end
    local result=host(vm,'present',args[1])
    if result~=args[1]then vm:fail('PSP page presentation did not complete')end
    return result
  end)
end
return M
