-- Optional PSP compatibility operations. These hashes are host extensions,
-- not recovered stock Majiro syscalls. A profile publication is acknowledged
-- only after the configured store's synchronous atomic commit has returned.
local M={}
M.hashes={commit=1253672187,capacity=1862927677,receipt=3516215086,manual=347477138,begin=3423196819,abort=1278867362}
function M.install(define,state,options,saves)
  local generation=0
  local receipt={generation=0,status=0,error=''}
  local manual,publishing=false,false
  local transaction
  local codec=options.modules('runtime/majiro_codec.lua')
  local flush=saves.flush
  saves.flush=function(vm)
    -- PSP scope0 publication spans VM budgets. Periodic/exit flushes must
    -- never publish an incomplete buffer or retry a failed native request.
    if manual and not publishing then return end
    return flush(vm)
  end
  local function integral(value)
    return type(value)=='number'and value%1==0 and value>=0 and value<=2147483647
  end
  define(M.hashes.manual,function(vm,args)
    assert(#args==0,'PSP explicit storage mode takes no arguments')
    manual=true
    return 0
  end)
  define(M.hashes.begin,function(vm,args)
    assert(manual and #args==3 and not transaction,'PSP profile transaction signature or overlap')
    local keys,seen={},{}
    for _,value in ipairs(args)do
      assert(type(value)=='number'and value%1==0 and value>=-2147483648 and value<=2147483647,
        'PSP profile transaction hash must be int32')
      local key=value<0 and value+4294967296 or value
      assert(not seen[key],'duplicate PSP profile transaction hash')
      seen[key]=true;keys[#keys+1]=key
    end
    local previous={}
    for _,key in ipairs(keys)do previous[key]=codec.clone(vm.globals[0][key])end
    transaction={keys=keys,previous=previous}
    return 0
  end)
  local function abort_profile(vm)
    if not transaction then return end
    -- load_index exposes only the last atomically published index. In
    -- particular a failed publication never replaces its committed cache.
    -- Preserve unrelated settings/progress and the live source buffer.
    local previous=transaction.previous
    if options.store then
      local ok,index=pcall(options.store.load_index,options.store)
      if ok then previous=index.profile and index.profile.persistent_globals or{}end
    end
    for _,key in ipairs(transaction.keys)do
      vm.globals[0][key]=codec.clone(previous[key])
    end
    transaction=nil
  end
  define(M.hashes.abort,function(vm,args)
    assert(#args==0,'PSP profile abort takes no arguments')
    abort_profile(vm)
    return 0
  end)
  define(M.hashes.commit,function(vm,args)
    assert(#args==0,'PSP storage commit takes no arguments')
    assert(generation<2147483647,'PSP storage generation exhausted')
    generation=generation+1
    receipt={generation=generation,status=0,error=''}
    if not options.store then
      receipt.status=-1;receipt.error='persistent save storage is unavailable'
      abort_profile(vm)
      return generation
    end
    -- Force publication even when a caller's profile writes were previously
    -- flushed. This receipt belongs to this invocation and store identity.
    state.persist_dirty=true
    publishing=true
    local ok,why=pcall(saves.flush,vm)
    publishing=false
    if not ok then receipt.status=-1;receipt.error=tostring(why)
    elseif state.persist_dirty then
      receipt.status=-1;receipt.error='profile remains dirty after commit'
    else receipt.status=1 end
    if receipt.status<0 then abort_profile(vm)else transaction=nil end
    return generation
  end)
  define(M.hashes.receipt,function(vm,args)
    assert(#args==2 and integral(args[1])and integral(args[2]),'PSP storage receipt signature')
    if args[1]~=receipt.generation or args[1]==0 then
      return args[2]==1 and 'stale storage generation'or -2
    end
    if args[2]==0 then return receipt.status end
    if args[2]==1 then return receipt.error end
    vm:fail('unknown PSP storage receipt field')
  end)
  define(M.hashes.capacity,function(vm,args)
    assert(#args==0,'PSP storage capacity takes no arguments')
    if not options.storage then vm:fail('PSP storage capacity provider unavailable')end
    local result=options.storage('save_capacity')
    local bytes=type(result)=='string'and result:match('^OK ([0-9]+)$')
    if not bytes then vm:fail('PSP storage capacity query failed: '..tostring(result))end
    -- Decimal ASCII retains the actual unsigned byte count without narrowing
    -- to a signed MJO int or inventing a PSP-native required-space value.
    return bytes
  end)
  options.modules('runtime/majiro_psp_capacity.lua').install(define,state,options,saves)
  options.modules('runtime/majiro_psp_savedata.lua').install(define,state,options,saves)
  return{generation=function()return generation end}
end
return M
