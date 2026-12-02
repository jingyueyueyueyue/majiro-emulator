-- Optional PSP utility dialogue transport. Raw message bytes are UTF-8 from
-- the original executable, independent of the game's CP932 script encoding.
-- This supplies native UI/result ownership, not the PSP system UI artwork.
local M={hashes={submit=4152814362,receipt=1105651789}}
function M.install(define,state,options)
  local generation=0
  local current={generation=0,status=0,result=0,error='',rawhex=''}
  local function integer(value)
    return type(value)=='number'and value%1==0 and value>=0 and value<=2147483647
  end
  local function transport(action)
    local provider=options.psp_dialog or options.dialog
    if not provider then return false,'native dialogue transport is unavailable'end
    return pcall(provider,action,current.token,current.flags,current.message,'')
  end
  local function failed(reason)
    current.status=-1;current.error=tostring(reason)
  end
  define(M.hashes.submit,function(vm,args)
    assert(#args==2 and type(args[1])=='string'and integer(args[2]),'PSP dialogue submit signature')
    local rawhex,bits=args[1],args[2]
    assert(#rawhex%2==0 and #rawhex<=1022 and not rawhex:find('[^0-9a-f]'),'invalid PSP dialogue message bytes')
    assert(bits==0x90 or bits==0x190 or bits==0xa0,'unsupported PSP dialogue options')
    assert(current.generation==0 or current.status~=0,'PSP dialogue already pending')
    assert(generation<2147483647,'PSP dialogue generation exhausted')
    local message=rawhex:gsub('..',function(value)return string.char(tonumber(value,16))end)
    assert(not message:find('\0',1,true),'PSP dialogue message contains NUL')
    generation=generation+1
    current={generation=generation,status=0,result=0,error='',rawhex=rawhex,
      token='psp-dialog-'..generation,message=message,flags=bits==0xa0 and 0 or 4+(bits==0x190 and 256 or 0),options=bits}
    local ok,result=transport('begin')
    if not ok or result~='pending'then failed(result)end
    return generation
  end)
  define(M.hashes.receipt,function(vm,args)
    assert(#args==2 and integer(args[1])and integer(args[2]),'PSP dialogue receipt signature')
    local id,field=args[1],args[2]
    assert(field<=3,'unknown PSP dialogue receipt field')
    if id~=current.generation or id==0 then return(field==2 or field==3)and'stale dialogue generation'or-2 end
    -- Poll only field0, then expose all fields from the same receipt. A ready
    -- message or successful UI submission is never a completed utility result.
    if field==0 and current.status==0 then
      local ok,result=transport('poll')
      if not ok then failed(result)
      elseif result~='pending'then
        local answer=type(result)=='string'and result:match('^result ([0-9]+)$')
        answer=tonumber(answer)
        if current.options==0xa0 and answer==1 then current.result=1;current.status=1
        elseif current.options~=0xa0 and(answer==6 or answer==7)then current.result=answer==6 and 1 or 2;current.status=1
        else failed('native dialogue response: '..tostring(result))end
      end
    end
    if field==0 then return current.status end
    if field==1 then return current.result end
    if field==2 then return current.error end
    return current.rawhex
  end)
end
return M
