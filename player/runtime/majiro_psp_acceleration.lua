-- Explicit PSP rendering extensions; all coordinates are physical pixels.
local M={hashes={blitmod=0x50535001,glyph9=0x50535002,fadetablecopy=0x50535003,data=0x50535004,
  texture_cache=0x50535005,projquad=0x50535006,filltri=0x50535007,textrun=0x50535008,trig=0x50535009}}
function M.install(define,state,options)
  for name,hash in pairs(M.hashes)do
    local operation=name
    if operation=='trig'then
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
