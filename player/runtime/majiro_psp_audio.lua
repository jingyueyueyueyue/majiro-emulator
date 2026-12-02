-- Explicit PSP decoder gate ABI over the existing per-player audio transport.
-- Gates retain channel/decoder ownership and position; no stop/seek/replay.
local M={hashes={gate=582077790}}
function M.install(define,state,options)
  local media=state.media
  local channels={'voice','sound','sound2'}
  local gates={}
  media.psp_audio_gates=gates
  local now=options.wall_now or options.now
  local function host(vm,action,spec)
    if not options.audio then vm:fail('PSP audio gate provider unavailable')end
    return options.audio(action,spec)
  end
  media.psp_prepare_play=function(spec)
    if gates[spec.id]==1 then spec.paused_at=now()end
  end
  define(M.hashes.gate,function(vm,args)
    assert(#args==2 and type(args[1])=='number'and args[1]%1==0 and args[1]>=0 and args[1]<=2
      and(args[2]==0 or args[2]==1),'PSP audio gate signature')
    local channel,gate=channels[args[1]+1],args[2]
    local spec=media.channels[channel]
    if spec then
      local action=gate==1 and spec.paused_at==nil and'pause'
        or gate==0 and spec.paused_at~=nil and'resume'or nil
      if action and host(vm,'playing',spec)then
        if host(vm,action,spec)==false then
          -- A decoder completing during pause must never be resurrected.
          if host(vm,'playing',spec)then vm:fail('PSP audio '..action..' rejected by host')end
          media.channels[channel]=nil
        elseif action=='pause'then spec.paused_at=now()
        else spec.started=spec.started+now()-spec.paused_at;spec.paused_at=nil end
      elseif action then media.channels[channel]=nil end
    end
    gates[channel]=gate
    return 0
  end)
end
return M
