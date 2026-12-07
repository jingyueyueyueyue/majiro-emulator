-- Majiro sprite identities and geometry. Pages and sprite lifetimes are separate.
local M={}
local function active(s)
  return s.move or s.fade or s.alpha_sequence or s.animation
    or s.tweens and next(s.tweens) or s.transform_sequences and next(s.transform_sequences)
end

local function move_curve(flags,progress,slow_start,slow_end)
  if math.floor(flags/slow_start)%2==1 then return 1-math.cos(progress*math.pi/2) end
  if math.floor(flags/slow_end)%2==1 then return math.sin(progress*math.pi/2) end
  return progress
end

local function trunc(x)
  return x<0 and math.ceil(x) or math.floor(x)
end

local function sequence_value(sequence,integer,now)
  local elapsed=math.abs(now-sequence.began)
  local from=sequence.from
  local cycle,terminal=0,false
  for _,point in ipairs(sequence.points)do
    if point.duration<0 then terminal=true;break end
    cycle=cycle+point.duration
  end
  if not terminal and cycle>0 and elapsed>=cycle then
    elapsed=elapsed%cycle;from=sequence.points[#sequence.points].value
  end
  for _,point in ipairs(sequence.points)do
    if point.duration<0 then return point.value,true end
    if point.duration>0 and elapsed<point.duration then
      local value=from+(point.value-from)*elapsed/point.duration
      if integer then value=math.max(0,math.min(255,trunc(value)))end
      return value,false
    end
    elapsed=elapsed-point.duration;from=point.value
  end
  return from,false
end

function M.present_rows(state,frontbuffer,cache)
  local order=state.sprite_order
  local collection_changed=cache.frontbuffer~=frontbuffer or cache.order_count~=#order
  local changed=collection_changed
  for index,id in ipairs(order)do
    if cache.ids[index]~=id then cache.ids[index]=id;changed=true end
    local sprite=state.sprites[id]
    local entry=cache.entries[id]
    if not entry then entry={};cache.entries[id]=entry;changed=true end
    local visible=sprite~=nil and sprite.destination==frontbuffer and sprite.anti<255
      and(sprite.hidden or 0)==0
    local page=sprite and sprite.page
    local sx=sprite and sprite.sx
    local sy=sprite and sprite.sy
    local width=sprite and sprite.width
    local height=sprite and sprite.height
    local x=sprite and sprite.x
    local y=sprite and sprite.y
    local xscale=sprite and sprite.xscale
    local yscale=sprite and sprite.yscale
    local rotate=sprite and sprite.rotate
    local anti=sprite and sprite.anti
    local extended=sprite and sprite.extended and 1 or 0
    if entry.visible~=visible or entry.page~=page or entry.sx~=sx or entry.sy~=sy
      or entry.width~=width or entry.height~=height or entry.x~=x or entry.y~=y
      or entry.xscale~=xscale or entry.yscale~=yscale or entry.rotate~=rotate
      or entry.anti~=anti or entry.extended~=extended then
      entry.visible=visible;entry.page=page;entry.sx=sx;entry.sy=sy
      entry.width=width;entry.height=height;entry.x=x;entry.y=y
      entry.xscale=xscale;entry.yscale=yscale;entry.rotate=rotate
      entry.anti=anti;entry.extended=extended
      entry.row=visible and string.format('%d %d %d %d %d %.8g %.8g %.8g %.8g %.8g %d %d',
        page,sx,sy,width,height,x,y,xscale,yscale,rotate,anti,extended)or nil
      changed=true
    end
  end
  for index=#order+1,#cache.ids do cache.ids[index]=nil end
  cache.frontbuffer=frontbuffer;cache.order_count=#order
  if collection_changed then
    for id in pairs(cache.entries)do
      if not state.sprites[id]then cache.entries[id]=nil end
    end
  end
  if changed or not cache.rows then
    local rows={}
    for _,id in ipairs(order)do
      local entry=cache.entries[id]
      if entry and entry.visible then rows[#rows+1]=entry.row end
    end
    cache.rows=table.concat(rows,'\n')
  end
  return cache.rows
end

function M.install(define,state,options,graphics,providers,dispose_page)
  state.sprites={};state.sprite_order={};state.next_sprite=268435456
  local present_cache={ids={},entries={}}
  local register=define
  define=function(name,provider)
    if type(name)=='string'and name:match('^%$sprite_')and
       not name:match('^%$sprite_create')and name~='$sprite_is_exist'then
      register(name,function(vm,args,...)
        -- Original wrappers search the live sprite list and return zero
        -- after reporting an expired handle. Background transitions can
        -- reach this path after the owning scene releases its sprite.
        if #args>0 and not state.sprites[args[1]]then
          state.expired_sprite_calls=state.expired_sprite_calls or{}
          state.expired_sprite_calls[name]=(state.expired_sprite_calls[name]or 0)+1
          return 0
        end
        return provider(vm,args,...)
      end)
    else register(name,provider)end
  end
  local function front(vm)
    if state.frontbuffer then return state.frontbuffer end
    local id=1000000
    graphics(vm,string.format('create %d %d %d 0',id,options.width,options.height))
    state.pages[id]={width=options.width,height=options.height,depth=32}
    state.frontbuffer=id
    return id
  end
  local function sprite(vm,id)
    local value=state.sprites[id]
    if not value then vm:fail('sprite not found: '..tostring(id)) end
    return value
  end
  local function update(s)
    if not active(s) then return false end
    local old_page,old_sx,old_sy=s.page,s.sx,s.sy
    local old_x,old_y=s.x,s.y
    local old_anti=s.anti
    local old_xscale,old_yscale,old_rotate=s.xscale,s.yscale,s.rotate
    if s.transform_sequences then
      for key,sequence in pairs(s.transform_sequences)do
        local complete;s[key],complete=sequence_value(sequence,false,options.now())
        if complete then s.transform_sequences[key]=nil end
      end
    end
    if s.alpha_sequence then
      local complete;s.anti,complete=sequence_value(s.alpha_sequence,true,options.now())
      if complete then s.alpha_sequence=nil end
    end
    if s.tweens then
      for key,tween in pairs(s.tweens)do
        local p=tween.duration==0 and 1 or(tween.continuous
          and math.abs(options.now()-tween.began)/tween.duration
          or math.min(1,math.max(0,(options.now()-tween.began)/tween.duration)))
        s[key]=tween.from+(tween.to-tween.from)*p
        if p==1 and not tween.continuous then s.tweens[key]=nil end
      end
    end
    if s.animation then
      local a=s.animation
      local elapsed=options.now()-a.began
      local cycle=0;local repeating=true
      for _,frame in ipairs(a.frames)do
        if frame.duration<0 then repeating=false;break end
        cycle=cycle+frame.duration
      end
      if repeating and cycle>0 then elapsed=elapsed%cycle end
      local consumed=0;local active,active_index
      for i,frame in ipairs(a.frames)do
        if frame.duration<0 or elapsed<consumed+frame.duration then active=frame;active_index=i;break end
        consumed=consumed+frame.duration
      end
      if not active then active=a.frames[#a.frames];s.animation=nil end
      if active then
        local source=s.animation_source or s.page
        local page=state.pages[source]
        local columns=math.max(1,math.floor(page.width/s.width))
        if active.frame==-2 then s.sx,s.sy=s.base_sx,s.base_sy
        else
          if active.frame<0 then error('unknown negative animation frame')end
          s.sx=s.base_sx+(active.frame%columns)*s.width
          s.sy=s.base_sy+math.floor(active.frame/columns)*s.height
        end
        if s.smooth_page then
          local now=options.now()
          if not s.smooth_updated or now-s.smooth_updated>=50 or s.smooth_frame~=active_index then
            local following=a.frames[(active_index or#a.frames)%#a.frames+1]
            local next_frame=following.frame
            local nx,ny=s.base_sx,s.base_sy
            if next_frame>=0 then nx=s.base_sx+(next_frame%columns)*s.width
              ny=s.base_sy+math.floor(next_frame/columns)*s.height end
            local progress=active.duration>0 and math.min(1,math.abs(elapsed-consumed)/active.duration)or 0
            local anti=255-math.floor(progress*255)
            graphics(nil,string.format('smoothframe %d %d %d %d %d %d %d %d %d',
              source,s.sx,s.sy,nx,ny,s.width,s.height,s.smooth_page,anti))
            s.smooth_updated=now;s.smooth_frame=active_index
          end
          s.page=s.smooth_page;s.sx,s.sy=0,0
        end
      end
    end
    if s.fade then
      local fade=s.fade
      local progress=fade.duration==0 and 1 or math.min(1,math.max(0,(options.now()-fade.began)/fade.duration))
      s.anti=math.floor(fade.from+(fade.to-fade.from)*progress)
      if progress==1 then s.fade=nil end
    end
    if s.move then
      local move=s.move
      local progress=move.duration==0 and 1 or math.min(1,math.max(0,(options.now()-move.began)/move.duration))
      local flag=move.flags or 0
      s.x=trunc(move.x+(move.tx-move.x)*move_curve(flag,progress,0x40000000,0x20000000))
      s.y=trunc(move.y+(move.ty-move.y)*move_curve(flag,progress,0x10000000,0x08000000))
      if progress==1 then s.move=nil end
    end
    return old_page~=s.page or old_sx~=s.sx or old_sy~=s.sy or old_x~=s.x or old_y~=s.y
      or old_anti~=s.anti or old_xscale~=s.xscale or old_yscale~=s.yscale or old_rotate~=s.rotate
  end
  local function create(vm,args,extended)
    assert(#args>=1 and #args<=6,'sprite_create signature')
    local page=state.pages[args[1]]
    if not page then vm:fail('sprite source page missing') end
    local id=state.next_sprite;state.next_sprite=id+1
    local clipped=#args>=5
    local destination=args[6] or front(vm)
    if not state.pages[destination] then vm:fail('sprite destination page missing') end
    local s={id=id,page=args[1],sx=clipped and args[2]or 0,sy=clipped and args[3]or 0,
      width=clipped and args[4]or page.width,height=clipped and args[5]or page.height,
      destination=destination,x=100000,y=100000,anti=0,extended=extended,
      xscale=1,yscale=1,rotate=0,tweens={},priority_group=id}
    local frame=vm:frame()
    s.source_script=frame and frame.script.name
    s.base_sx,s.base_sy=s.sx,s.sy
    state.sprites[id]=s;state.sprite_order[#state.sprite_order+1]=id
    return id
  end
  define('$sprite_create',function(vm,args) return create(vm,args,false) end)
  define('$sprite_create_ext',function(vm,args) return create(vm,args,true) end)
  define('$sprite_create_file',function(vm,args)
    local page=providers['$page_create_file_withalfa'](vm,{args[1]})
    local input={page};for i=2,#args do input[i]=args[i] end
    local id=create(vm,input,false);state.sprites[id].auto_release=true;return id
  end)
  define('$sprite_create_file_ext',function(vm,args)
    local page=providers['$page_create_file_withalfa'](vm,{args[1]})
    local input={page};for i=2,#args do input[i]=args[i] end
    local id=create(vm,input,true);state.sprites[id].auto_release=true;return id
  end)
  define('$get_frontbuffer',function(vm,args) assert(#args==0);return front(vm) end)
  define('$set_frontbuffer',function(vm,args)
    assert(#args==1 and state.pages[args[1]],'set_frontbuffer page')
    state.frontbuffer=args[1];state.dirty=true;return 0
  end)
  define('$sprite_move',function(vm,args)
    assert(#args>=3 and #args<=4,'sprite_move signature')
    local s=sprite(vm,args[1]);update(s)
    local packed=args[4] or 0
    local duration=packed%0x1000000
    s.move={x=s.x,y=s.y,tx=args[2],ty=args[3],duration=duration,began=options.now(),flags=packed%4294967296}
    update(s);state.dirty=true;return 0
  end)
  define('$sprite_move_wait',function(vm,args)
    assert(#args==1);local s=sprite(vm,args[1]);update(s)
    if s.move then vm.waiting={kind='time',until_ms=s.move.began+s.move.duration} end
    return 0
  end)
  define('$sprite_alfa_set',function(vm,args)
    assert(#args==2 or #args==3,'sprite_alfa_set signature')
    local s=sprite(vm,args[1]);update(s)
    assert(args[2]>=0 and args[2]<=255,'sprite alpha range')
    s.fade={from=s.anti,to=args[2],duration=args[3] or 0,began=options.now()}
    s.alpha_sequence=nil
    update(s);state.dirty=true;return 0
  end)
  define('$sprite_alfa_define',function(vm,args)
    assert(#args>=2)
    local s=sprite(vm,args[1]);update(s);s.fade=nil
    local points={}
    for i=2,#args,2 do points[#points+1]={value=args[i],duration=args[i+1] or -1}end
    s.alpha_sequence={from=s.anti,points=points,began=options.now()}
    update(s);state.dirty=true;return 0
  end)
  define('$sprite_alfa_define_abs',function(vm,args)
    assert(#args>=2)
    providers['$sprite_alfa_define'](vm,args)
    local s=sprite(vm,args[1]);local duration=0
    for i=3,#args,2 do duration=duration+args[i]end
    duration=((duration+2147483648)%4294967296)-2147483648
    if duration==0 then duration=1 end
    local ratio=options.now()/duration
    if s.alpha_sequence then
      s.alpha_sequence.began=(ratio<0 and math.ceil(ratio)or math.floor(ratio))*duration
    end
    update(s);return 0
  end)
  define('$sprite_tl_set',function(vm,args)
    assert(#args==2)
    local s=sprite(vm,args[1]);s.fade=nil;s.alpha_sequence=nil
    s.anti=args[2];state.dirty=true;return 0
  end)
  define('$sprite_set_smooth_animation',function(vm,args)
    assert(#args==1)
    local s=sprite(vm,args[1])
    if s.smooth_page then return 0 end
    s.animation_source=s.page
    local original=state.pages[s.page]
    s.smooth_page=providers[original.antidata and'$page_create_withalfa'or'$page_create'](
      vm,{s.width,s.height})
    if original.antidata then
      graphics(vm,string.format('fill %d 0 0 %d %d 255',
        state.pages[s.smooth_page].antidata,s.width,s.height))
    end
    s.smooth_updated=nil;update(s);state.dirty=true;return 0
  end)
  define('$sprite_alfa_wait',function(vm,args)
    assert(#args==1);local s=sprite(vm,args[1]);update(s)
    if s.fade then vm.waiting={kind='time',until_ms=s.fade.began+s.fade.duration} end
    if s.alpha_sequence then
      local duration=0
      for _,point in ipairs(s.alpha_sequence.points)do
        if point.duration<0 then break end
        duration=duration+point.duration
      end
      local until_ms=s.alpha_sequence.began+duration
      if options.now()<until_ms then vm.waiting={kind='time',until_ms=until_ms}end
    end
    return 0
  end)
  local function transform(vm,args,key)
    assert(#args==2 or #args==3 or(key=='rotate'and #args==4))
    local s=sprite(vm,args[1]);update(s)
    s.extended=true
    if s.transform_sequences then s.transform_sequences[key]=nil end
    s.tweens[key]={from=s[key],to=args[2],duration=args[3] or 0,began=options.now(),
      continuous=key=='rotate'and(args[4]or 0)~=0 and(args[3]or 0)~=0}
    update(s);state.dirty=true;return 0
  end
  define('$sprite_xmodify_set',function(vm,args)return transform(vm,args,'xscale')end)
  define('$sprite_ymodify_set',function(vm,args)return transform(vm,args,'yscale')end)
  for _,entry in ipairs{{'x','xscale'},{'y','yscale'}}do
    local axis,field=entry[1],entry[2]
    register('$sprite_'..axis..'modify_get%',function(vm,args)
      assert(#args==1)
      local value=state.sprites[args[1]]
      if not value then
        state.expired_sprite_calls=state.expired_sprite_calls or{}
        local name='$sprite_'..axis..'modify_get%'
        state.expired_sprite_calls[name]=(state.expired_sprite_calls[name]or 0)+1
        return 1
      end
      update(value);return value[field]
    end)
  end
  define('$sprite_rotate',function(vm,args)return transform(vm,args,'rotate')end)
  local function transform_sequence(vm,args,key)
    assert(#args>=2)
    local s=sprite(vm,args[1]);update(s)
    local points={}
    for i=2,#args,2 do points[#points+1]={value=args[i],duration=args[i+1]or -1}end
    s.transform_sequences=s.transform_sequences or {}
    s.tweens[key]=nil
    s.transform_sequences[key]={from=s[key],points=points,began=options.now()}
    s.extended=true;update(s);state.dirty=true;return 0
  end
  define('$sprite_xmodify_define',function(vm,args)return transform_sequence(vm,args,'xscale')end)
  define('$sprite_ymodify_define',function(vm,args)return transform_sequence(vm,args,'yscale')end)
  define('$sprite_is_move',function(vm,args)
    assert(#args==1);local s=sprite(vm,args[1]);update(s);return s.move and 1 or 0
  end)
  define('$sprite_get_pos_x',function(vm,args)
    assert(#args==1);local s=sprite(vm,args[1]);update(s);return s.x
  end)
  define('$sprite_get_pos_y',function(vm,args)
    assert(#args==1);local s=sprite(vm,args[1]);update(s);return s.y
  end)
  define('$sprite_get_page',function(vm,args)
    assert(#args==1);local s=sprite(vm,args[1]);return s.animation_source or s.page
  end)
  define('$sprite_len_x',function(vm,args) assert(#args==1);return sprite(vm,args[1]).width end)
  define('$sprite_len_y',function(vm,args) assert(#args==1);return sprite(vm,args[1]).height end)
  define('$sprite_is_exist',function(vm,args) assert(#args==1);return state.sprites[args[1]] and 1 or 0 end)
  define('$sprite_clip',function(vm,args)
    assert(#args==5);local s=sprite(vm,args[1])
    s.sx,s.sy,s.width,s.height=args[2],args[3],args[4],args[5]
    s.base_sx,s.base_sy=s.sx,s.sy;state.dirty=true;return 0
  end)
  local function animation(vm,args,append,absolute)
    assert(#args>=1)
    local s=sprite(vm,args[1])
    if #args==1 then s.animation=nil;return 0 end
    local frames=append and s.animation and s.animation.frames or {}
    for i=2,#args,2 do
      if #frames>=64 then vm:fail('animation frame limit exceeded') end
      frames[#frames+1]={frame=args[i],duration=args[i+1] or -1}
    end
    local began=append and s.animation and s.animation.began or options.now()
    if absolute then
      local duration=0
      for i=3,#args,2 do duration=duration+args[i]end
      duration=((duration+2147483648)%4294967296)-2147483648
      if duration==0 then duration=1 end
      local ratio=options.now()/duration
      began=(ratio<0 and math.ceil(ratio)or math.floor(ratio))*duration
    end
    s.animation={frames=frames,began=began,absolute=absolute};update(s)
    state.dirty=true;return 0
  end
  define('$sprite_animate_add',function(vm,args)return animation(vm,args,true,false)end)
  define('$sprite_animate_define',function(vm,args)return animation(vm,args,false,false)end)
  define('$sprite_animate_define_abs',function(vm,args)return animation(vm,args,false,true)end)
  define('$sprite_animate_wait',function(vm,args)
    assert(#args==1);local s=sprite(vm,args[1]);update(s)
    if s.animation then
      local duration=0
      for _,frame in ipairs(s.animation.frames)do
        if frame.duration<0 then vm:fail('waiting on unbounded animation') end
        duration=duration+frame.duration
      end
      vm.waiting={kind='time',until_ms=s.animation.began+duration}
    end
    return 0
  end)
  define('$sprite_page_auto_release',function(vm,args)
    assert(#args==1);sprite(vm,args[1]).auto_release=true;return 0
  end)
  define('$sprite_release',function(vm,args)
    assert(#args==1);local s=sprite(vm,args[1])
    local function dispose(id)
      if dispose_page then dispose_page(vm,id)else providers['$page_release'](vm,{id})end
    end
    if s.smooth_page then dispose(s.smooth_page)end
    if s.auto_release then
      local source=s.animation_source or s.page
      local page=state.pages[source]
      -- Original sprite disposal releases any attached alpha page,
      -- including a separately created mask installed by set_antidata.
      if page and not page.owns_alpha and page.antidata and page.antidata~=0 then
        dispose(page.antidata)
      end
      dispose(source)
    end
    state.sprites[args[1]]=nil
    for i,id in ipairs(state.sprite_order) do if id==args[1] then table.remove(state.sprite_order,i);break end end
    state.dirty=true;return 0
  end)
  local function priority(vm,args,high,single)
    assert(#args==1 or #args==2)
    local moved=sprite(vm,args[1]);local at
    for i,id in ipairs(state.sprite_order) do if id==args[1] then at=i end end
    table.remove(state.sprite_order,at)
    local target=high and #state.sprite_order+1 or 1
    if args[2] then
      local reference=sprite(vm,args[2])
      local group=reference.priority_group or reference.id
      for i,id in ipairs(state.sprite_order) do
        if id==args[2] then
          local edge=i
          if not single then
            local direction=high and 1 or -1
            while state.sprite_order[edge+direction] do
              local adjacent=state.sprites[state.sprite_order[edge+direction]]
              if (adjacent.priority_group or adjacent.id)~=group then break end
              edge=edge+direction
            end
          end
          target=high and edge+1 or edge
          break
        end
      end
      moved.priority_group=group
    end
    table.insert(state.sprite_order,target,args[1]);state.dirty=true;return 0
  end
  define('$sprite_priority_high',function(vm,args)return priority(vm,args,true,false)end)
  define('$sprite_priority_low',function(vm,args)return priority(vm,args,false,false)end)
  define('$sprite_priority_high_single',function(vm,args)return priority(vm,args,true,true)end)
  define('$sprite_priority_low_single',function(vm,args)return priority(vm,args,false,true)end)
  define('$sprite_paste',function(vm,args)
    assert(#args==2 or #args==4,'sprite_paste signature')
    local s=sprite(vm,args[1])
    -- Original 0x472640 checks the live page list before drawing. Chapter
    -- teardown can still invoke its last hover callback after disposal.
    if not state.pages[args[2]]then return 0 end
    update(s)
    if (s.hidden or 0)~=0 or s.anti>=255 then return 0 end
    if s.extended then
      -- Like the original 0x4726F0/0x47271C, transformed sprites are
      -- positioned by their center, including when pasted into a page.
      graphics(vm,string.format('paste %d %d %d %d %d %d %.8g %.8g %.8g %.8g %.8g %d 1',
        args[2],s.page,s.sx,s.sy,s.width,s.height,args[3] or s.x,args[4] or s.y,
        s.xscale,s.yscale,s.rotate,s.anti))
      return 0
    end
    graphics(vm,string.format('paste %d %d %d %d %d %d %.8g %.8g 1 1 0 %d 0',
      args[2],s.page,s.sx,s.sy,s.width,s.height,args[3]or s.x,args[4]or s.y,s.anti))
    return 0
  end)
  define('$sprite_push',function(vm,args)
    assert(#args<=1)
    if #args==0 and state.before_hide then state.before_hide(vm)end
    if #args==1 then
      local s=sprite(vm,args[1]);s.hidden=(s.hidden or 0)-1
    else for _,s in pairs(state.sprites)do s.hidden=(s.hidden or 0)-1 end end
    state.dirty=true;return 0
  end)
  define('$sprite_pop',function(vm,args)
    assert(#args<=1)
    if #args==1 then
      local s=sprite(vm,args[1]);s.hidden=math.min(0,(s.hidden or 0)+1)
    else for _,s in pairs(state.sprites)do s.hidden=math.min(0,(s.hidden or 0)+1)end end
    if #args==0 and state.after_show then state.after_show(vm)end
    state.dirty=true;return 0
  end)
  return {reset=function()
    -- Original 0x470070 runs before HOT_RESET: retained sprites move off
    -- screen and their pending animations stop before script handles reset.
    for _,s in pairs(state.sprites)do
      s.x,s.y=100000,100000
      s.move=nil;s.fade=nil;s.animation=nil;s.alpha_sequence=nil
      s.transform_sequences=nil;s.tweens={};s.hidden=0
    end
    state.dirty=true
  end,update=function()
    local changed=false
    local animating=false
    for _,s in pairs(state.sprites) do
      if update(s) then changed=true end
      if not animating and active(s) then animating=true end
    end
    state.animation_active=animating
    if changed then state.dirty=true end
    return changed
  end,
  present_rows=function(frontbuffer)return M.present_rows(state,frontbuffer,present_cache)end,
  capture=function(vm,destination,source,exclude_script)
    -- Majiro's frontbuffer contains the composed scene, including sprites.
    -- Our retained page is only its base; materialize the visible layers
    -- before a source script reads the screen into a menu/transition page.
    for _,id in ipairs(state.sprite_order)do
      local s=state.sprites[id]
      local excluded=type(exclude_script)=='function'and exclude_script(s)
        or type(exclude_script)=='string'and s and s.source_script==exclude_script
      if s and s.destination==source and (s.hidden or 0)==0 and
         not excluded then
        providers['$sprite_paste'](vm,{id,destination})
      end
    end
  end}
end
return M
