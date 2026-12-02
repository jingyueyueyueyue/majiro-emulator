-- Explicit PSP target-host extension. These numeric hashes are not stock
-- Majiro syscalls. All completion/frame evidence comes from options.psp_movie.
local M={}
M.hashes={generation=2503790053,receipt=3996881080,stop=4257726,
  acquire=2095785211,frame=3147473438,release=602220000,forget=2828391421}
function M.install(define,state,options)
  local leases={}
  local function integer(value,minimum)
    return type(value)=='number'and value%1==0 and value>=(minimum or 0)and value<=2147483647
  end
  local function host(vm,action,generation,argument,page)
    if not options.psp_movie then vm:fail('PSP movie evidence provider unavailable')end
    return options.psp_movie(action,generation,argument,page)
  end
  define(M.hashes.generation,function(vm,args)
    assert(#args==0,'PSP movie generation signature')
    local result=host(vm,'generation')
    if not integer(result)then vm:fail('invalid actual movie generation')end
    return result
  end)
  define(M.hashes.receipt,function(vm,args)
    assert(#args==2 and integer(args[1],1)and integer(args[2]),'PSP movie receipt signature')
    local result=host(vm,'receipt',args[1])
    if type(result)~='table'or result.generation~=args[1]then vm:fail('stale PSP movie receipt')end
    local fields={result.generation,result.ready,result.eof,result.stop_requested,
      result.released,result.failed,result.sequence,result.width,result.height,result.leases}
    if args[2]==10 then
      if type(result.error)~='string'then vm:fail('movie error evidence missing')end
      return result.error
    end
    if args[2]>9 then vm:fail('unknown PSP movie receipt field')end
    for n=1,10 do
      local value=fields[n]
      if not integer(value)or(n>=2 and n<=6 and value>1)then vm:fail('invalid movie receipt evidence')end
    end
    return fields[args[2]+1]
  end)
  define(M.hashes.stop,function(vm,args)
    assert(#args==1 and integer(args[1],1),'PSP movie stop signature')
    if host(vm,'request_stop',args[1])~=0 then vm:fail('PSP movie stop rejected')end
    -- Accepted request is not release/EOF. Poll the same generation receipt.
    return 0
  end)
  define(M.hashes.acquire,function(vm,args)
    assert(#args==2 and integer(args[1],1)and integer(args[2]),'PSP movie acquire signature')
    local result=host(vm,'acquire',args[1],args[2],state.next_page)
    if result==0 then return 0 end
    if type(result)~='table'or result.generation~=args[1]or not integer(result.token,1)
      or not integer(result.sequence,1)or result.sequence<=args[2]or not integer(result.page,1)
      or not integer(result.width,1)or not integer(result.height,1)then vm:fail('invalid acquired movie frame')end
    if leases[result.token]or state.pages[result.page]then vm:fail('movie frame token/page already owned')end
    leases[result.token]=result
    state.pages[result.page]={width=result.width,height=result.height,depth=32,psp_movie_lease=result.token}
    if result.page>=state.next_page then state.next_page=result.page+1 end
    return result.token
  end)
  define(M.hashes.frame,function(vm,args)
    assert(#args==2 and integer(args[1],1)and integer(args[2]),'PSP movie frame field signature')
    local lease=leases[args[1]]
    if not lease then vm:fail('unknown acquired movie frame token')end
    local fields={lease.generation,lease.sequence,lease.page,lease.width,lease.height}
    if args[2]>4 then vm:fail('unknown acquired movie frame field')end
    return fields[args[2]+1]
  end)
  define(M.hashes.release,function(vm,args)
    assert(#args==2 and integer(args[1],1)and integer(args[2],1),'PSP movie release signature')
    local lease=leases[args[2]]
    if not lease or lease.generation~=args[1]then vm:fail('stale movie frame release')end
    if host(vm,'release',args[1],args[2])~=0 then vm:fail('PSP movie frame release rejected')end
    state.pages[lease.page]=nil;leases[args[2]]=nil
    return 0
  end)
  define(M.hashes.forget,function(vm,args)
    assert(#args==1 and integer(args[1],1),'PSP movie forget signature')
    for _,lease in pairs(leases)do
      if lease.generation==args[1]then vm:fail('movie generation still has acquired frames')end
    end
    if host(vm,'forget',args[1])~=0 then vm:fail('PSP movie receipt forget rejected')end
    return 0
  end)
  return{leases=leases}
end
return M
