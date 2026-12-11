-- Explicit syscall providers. Missing behavior is never treated as successful.
local M={}
function M.new(options)
  local state={files={},next_file=1,events={},settings={},calls={},names=options.names,
    stats_enabled=options.stats_enabled~=false,
    pages={},next_page=1,invalidate_depth=0,invalidate=true,present_requested=0,present_completed=0,
    graphics_journal={},graphics_journal_limit=20000,preference_bindings={},
    pixel_checkpoint=options.pixel_checkpoint==true}
  -- Majiro caches a virtual timer per tick. time_accera scales that
  -- timer for ending credits; audio transport continues on wall time.
  local wall_now=options.now
  options.wall_now=wall_now
  state.time_control={scale=1,anchor=0,offset=0}
  options.now=function()
    local timer=state.time_control
    local raw=wall_now()
    if timer.scale==1 then return raw+timer.offset end
    local elapsed=raw-timer.anchor
    local scaled=elapsed*timer.scale
    return timer.anchor+timer.offset+(scaled<0 and math.ceil(scaled)or math.floor(scaled))
  end
  local function wall_deadline(value)
    local timer=state.time_control
    if timer.scale==1 then return value-timer.offset end
    if timer.scale<=0 then return nil end
    return timer.anchor+math.ceil((value-timer.anchor-timer.offset)/timer.scale)
  end
  -- SUMIRE's console sleeps briefly between area/voice-status polls. Pin the
  -- continuation to reviewed bytecode, since other $wait(5) calls can animate.
  local console_poll_offsets={
    ['1ce312f5bd1c69e18b919192b698682cfc703866f415b630fc5a05f56d2bdcee']=0xa8d0,
    ['e290f67b14efedd339ed33cad6dcb6a6c9a62efe880b70ff8afd42ad5f6ed48d']=0xa8d0,
    ['e50cdbfc8093127d63e3897c44d819a66e9bcac952f2faa533f3364fa7d66484']=0xa7e3,
  }
  local polled_event,idle_wait,idle_until
  local function idle_console(vm,wait)
    if not(options.event_driven_console and wait and wait.kind=='time'and wait.fast_interrupt and
        state.reading_wait and not state.dirty and not state.animation_active and
        not state.settings.auto_mode and not state.settings.fast_mode and
        not state.settings.fast_read_mode and not state.settings.ultra_fast_mode and
        not state.input.down[17] and
        (state.present_requested or 0)<=(state.present_completed or 0))then return false end
    local frame=vm:frame()
    if not frame or frame.script.name~='console.mjo'then return false end
    local offset=console_poll_offsets[frame.script.source_sha256]
    if not offset then return false end
    local row=frame.script.code[frame.index]
    return row and row[1]==offset
  end
  local function next_wake(vm)
    local wait=vm.waiting
    local delay
    local idle=idle_console(vm,wait)
    if idle then
      if idle_wait~=wait then idle_wait,idle_until=wait,wall_now()+50 end
      delay=math.max(1,idle_until-wall_now())
    elseif wait then
      if wait.until_ms then
        local deadline=wait.until_ms
        if wait.kind=='time'then deadline=wall_deadline(deadline)end
        delay=deadline and math.max(1,math.min(250,deadline-wall_now()))or 100
      elseif wait.kind=='yield'then
        -- The VM has already yielded to its other source threads. Let the
        -- host poll events and resume within its bounded scheduler slice.
        delay=0
      elseif wait.kind=='present'or wait.kind=='context'then
        delay=1
      else delay=100
      end
    else
      delay=(state.ui_waiting or state.reading_wait)and 100 or 1
    end
    if state.animation_active and not options.display_animation_clock then delay=math.min(delay,16)end
    -- The main context can be waiting for input while a source background
    -- context animates or has a much earlier timer. Sleep for all contexts.
    if vm.next_deadline then
      local deadline=vm:next_deadline(idle and vm.thread_id or nil)
      if deadline then delay=math.min(delay,math.max(1,deadline-wall_now()))end
    end
    local active=vm.active_thread_ids and vm:active_thread_ids()
    for key,value in pairs(active or vm.threads or{})do
      local id=active and value or key
      local thread=vm.threads[id]
      if not thread.finished and #thread.frames>0 then
        local pending=thread.waiting
        if id==vm.thread_id then pending=vm.waiting end
        if not pending or thread.terminate_requested or thread.pending_input or
            pending.kind=='present'or pending.kind=='yield'or pending.kind=='context'then
          delay=math.min(delay,pending and pending.kind=='yield'and 0 or 1)
        end
      end
    end
    return delay,state.animation_active and true or false
  end
  local raw_graphics=options.graphics
  local pixel_mutations={create=true,load=true,load8=true,alpha=true,antidata=true,copy=true,
    extcopy=true,swap=true,fill=true,extfill=true,mulfill=true,set=true,sepia=true,alphatable=true,
    text=true,glyphs=true,paste=true,modify=true,thumbnail=true,release=true,drawmode=true,
    reverse=true,revmulcopy=true,mulcopy=true,overlayfill=true,mosaic=true,
    thumbrect=true,fuchidori=true,tablecopy=true,smoothframe=true,
    page_state=true,page_pixels=true,blitmod=true,glyph9=true,fadetablecopy=true}
  local function remember_graphics(request,reply)
    if not state.restoring and not state.checking_recipe and type(reply)=='string'and reply:sub(1,2)=='OK'and
       pixel_mutations[request:match('^(%w+)')]then
      state.graphics_journal[#state.graphics_journal+1]=request
      local journal_limit=state.graphics_journal_limit or 20000
      state.graphics_journal_limit=journal_limit
      if not state.pixel_checkpoint and #state.graphics_journal>=journal_limit and state.compact_graphics_journal then
        state.compact_graphics_journal()
        state.graphics_journal_limit=#state.graphics_journal+20000
      end
    end
  end
  if raw_graphics then options.graphics=function(request)
    local reply=raw_graphics(request);remember_graphics(request,reply);return reply
  end end
  local providers={}
  local empty_args=options.reuse_empty_args~=false and{}or nil
  local result_types={}
  -- Keep immutable labels and result types together; unnamed native
  -- extensions must not format their hash again on every call. Providers
  -- remain live so diagnostics and host hooks can replace or install one.
  local resolved_calls={}
  local sprites,strings
  local function release_screen_snapshot(vm)
    if state.screen_snapshot then
      options.graphics('release '..state.screen_snapshot)
      state.pages[state.screen_snapshot]=nil;state.screen_snapshot=nil
    end
  end
  local function define(name,fn,result_type)
    providers[name],result_types[name]=fn,result_type
  end
  define('$time_accera',function(vm,args)
    assert(#args==1 and type(args[1])=='number'and args[1]==args[1])
    local timer=state.time_control
    local cached=options.now()
    local raw=wall_now()
    if args[1]==1 then timer.anchor=0;timer.offset=cached-raw
    else timer.anchor=raw~=0 and raw or 1 end
    timer.scale=args[1];return 0
  end)
  define('$rand',function(vm,args)
    assert(#args==1 and type(args[1])=='number'and args[1]%1==0)
    -- Original 0x42FF60 uses MSVCRT rand() % divisor. Keep its stream in
    -- the snapshot rather than relying on process-global Lua random state.
    if args[1]==0 then return 0 end
    state.random_seed=((state.random_seed or 1)*214013+2531011)%4294967296
    return math.floor(state.random_seed/65536)%32768%math.abs(args[1])
  end)
  define('$rand!',function(vm,args)
    assert(#args==0,'rand! takes no arguments')
    local value
    repeat
      state.random_seed=((state.random_seed or 1)*214013+2531011)%4294967296
      value=math.floor(state.random_seed/65536)%32768
    until value~=32767
    return vm:float(value==0 and math.huge or 32767/value)
  end)
  local function event_key(name)
    name=name:match('^[^%z]*')
    if state.events[name]then return name end
    local hash=strings.hash(name)
    for key in pairs(state.events)do
      if strings.hash(key)==hash then return key end
    end
    return name
  end
  local function register_hook(vm,args,after)
    assert(#args==2 and type(args[1])=='string' and type(args[2])=='number','event hook signature')
    local hash=args[2]%4294967296
    local fn=vm:resolve(hash)
    if not fn then vm:fail('event function missing')end
    local hook={hash=hash,after=after,script=fn.script.name,offset=fn.offset,owner=vm.thread_id}
    local key=event_key(args[1])
    local list=state.events[key] or {};state.events[key]=list
    if after then list[#list+1]=hook else table.insert(list,1,hook) end
    return 0
  end
  local function emit(vm,name,args,done)
    local calls={}
    local groups={}
    if type(name)=='number'then
      for key,hooks in pairs(state.events)do
        if strings.hash(key)==name then groups[#groups+1]=hooks end
      end
    else groups[1]=state.events[event_key(name)]or{}end
    for _,hooks in ipairs(groups)do
      for _,hook in ipairs(hooks)do
        calls[#calls+1]={script=hook.script,offset=hook.offset,args=args}
      end
    end
    vm:resume{kind='sequence',calls=calls,done=done}
  end
  local function dispatch_event(vm,name,args,target,wants)
    -- Reserve the native zero result in the sender before pushing callback
    -- frames. Ordinary events push head-to-tail on their registered owners;
    -- explicit-target events push tail-to-head on the requested context.
    if wants then vm:push(0)end
    local hooks=state.events[event_key(name)]or{}
    local function inject(hook,owner)
      vm:inject_event(owner,{{script=hook.script,offset=hook.offset,args=args}})
    end
    if target then
      for i=#hooks,1,-1 do inject(hooks[i],target)end
    else
      for _,hook in ipairs(hooks)do inject(hook,hook.owner or 1)end
    end
    return nil,true
  end
  local function display_depends_on(target)
    local front=state.frontbuffer
    if not front then return false end
    local target_page=state.pages[target]
    local written_mask=target_page and target_page.antidata
    local function matches(id)
      local page=state.pages[id]
      local mask=page and page.antidata
      return target==id or target==mask or written_mask and(written_mask==id or written_mask==mask)
    end
    if matches(front)then return true end
    for _,sprite in pairs(state.sprites or{})do
      if sprite.destination==front and(sprite.hidden or 0)==0 and sprite.anti<255
        and matches(sprite.page)then return true end
    end
    return false
  end
  local function graphics(vm,request)
    if not options.graphics then vm:fail('page pixel provider missing') end
    local result=options.graphics(request)
    if type(result)~='string' or result:sub(1,2)~='OK' then
      vm:fail('page operation failed: '..tostring(result))
    end
    local op=request:match('^(%S+)')
    if op=='pixel'or op=='get'or op=='stats'or op=='perf'or op=='png'or op=='checkpoint_export'then return result end
    local target
    if op=='copy'or op=='extcopy'then
      target=tonumber(request:match('^%S+%s+%S+%s+%S+%s+%S+%s+%S+%s+%S+%s+(%S+)'))
    elseif op=='create'or op=='load'or op=='load8'or op=='release'or op=='paste'then
      target=tonumber(request:match('^%S+%s+(%S+)'))
    end
    -- Capturing a displayed frame into a private history/effect page changes
    -- no displayed pixels. Unknown operations still invalidate conservatively.
    if not target or display_depends_on(target)then state.dirty=true end
    return result
  end
  local function graphics_numbers(vm,operation,values)
    if state.pixel_checkpoint and options.graphics_typed then
      local result=options.graphics_typed(operation,unpack(values))
      if type(result)~='string'or result:sub(1,2)~='OK'then
        vm:fail('page operation failed: '..tostring(result))
      end
      local request={operation}
      for _,value in ipairs(values)do request[#request+1]=string.format('%.0f',value)end
      remember_graphics(table.concat(request,' '),result)
      local target=(operation=='copy'or operation=='extcopy')and values[6]or nil
      if not target or display_depends_on(target)then state.dirty=true end
      return result
    end
    -- Tools and legacy save journals retain the established text protocol.
    local request={operation}
    for _,value in ipairs(values)do request[#request+1]=string.format('%.0f',value)end
    return graphics(vm,table.concat(request,' '))
  end
  define('$load_library',function(vm,args,wants)
    assert(#args==1,'load_library signature')
    vm:load_library(args[1],wants); return nil,true
  end)
  define('$pic_key_set',function(vm,args)
    assert(#args==1 and type(args[1])=='string','pic_key_set signature')
    if options.picture_key then options.picture_key(args[1])end
    state.picture_key=args[1];return 0
  end)
  for _,entry in ipairs{{'$regist_arcfile','register'},{'$release_arcfile','release'}}do
    local name,action=entry[1],entry[2]
    define(name,function(vm,args)
      assert(#args==1 and type(args[1])=='string','archive control signature')
      if not options.archive then vm:fail('dynamic archive host provider unavailable')end
      -- Original wrappers pass _splitpath's filename stem to the archive
      -- registry, which appends .arc. Directory and supplied extension are
      -- discarded before opening or finding the registered source.
      local filename=args[1]:match('^[^%z]*'):gsub('^%a:',''):gsub('\\','/'):match('([^/]*)$')
      filename=filename:gsub('%.[^%.]*$','')
      assert(filename~='','archive filename stem is empty')
      local result=options.archive(action,filename..'.arc')
      assert(result==0,'dynamic archive operation failed')
      return 0
    end)
  end
  define('$set_font_cache',function(vm,args)
    assert(#args==3 and type(args[1])=='string' and args[2]>0 and args[3]>0,
      'set_font_cache signature')
    -- Retain the requested cache identity; actual glyph caching is owned by
    -- Artemis when this font is rendered. It has no Majiro-visible handle.
    state.font_cache={face=args[1],height=args[2],width=args[3]}
    return 0
  end)
  define('$event_hook',function(vm,args)
    return register_hook(vm,args,false)
  end)
  define('$event_hook_after',function(vm,args)
    return register_hook(vm,args,true)
  end)
  define('$event_release',function(vm,args)
    assert(#args==2 and type(args[1])=='string'and type(args[2])=='number','event release signature')
    if options.event_controls and options.event_controls.release_registers_hook then
      return register_hook(vm,args,false)
    end
    local fn=vm:resolve(args[2]%4294967296)
    if not fn then vm:fail('event function missing')end
    local key=event_key(args[1])
    local hooks=state.events[key]
    if hooks and not state.event_release_locked then
      for index=#hooks,1,-1 do
        local hook=hooks[index]
        if(hook.owner or 1)==vm.thread_id and not hook.protected and
          hook.script==fn.script.name and hook.offset==fn.offset then table.remove(hooks,index)end
      end
      if #hooks==0 then state.events[key]=nil end
    end
    return 0
  end)
  define('$do_event',function(vm,args,wants)
    assert(#args>=1 and type(args[1])=='string','do_event signature')
    local parameters=vm:argument_slice(args,2)
    return dispatch_event(vm,args[1],parameters,nil,wants)
  end)
  define('$do_event_single',function(vm,args,wants)
    assert(#args>=2 and type(args[1])=='number' and type(args[2])=='string')
    local target=args[1]==-1 and vm.thread_id or args[1]
    local parameters=vm:argument_slice(args,3)
    if target~=vm.thread_id then
      dispatch_event(vm,args[2],parameters,target,false)
      return 0
    end
    return dispatch_event(vm,args[2],parameters,target,wants)
  end)
  define('$file_open',function(vm,args)
    assert(#args==1,'file_open signature')
    local tokens=options.config_files[args[1]]
    local generation=options.source_generation or 0
    options.config_generations=options.config_generations or{}
    local cached_generation=options.config_generations[args[1]]or 0
    if(not tokens or cached_generation~=generation)and options.file_read then
      local text=options.file_read(args[1])
      if text then
        local parse=options.config_parse or options.modules('runtime/player_configuration.lua').tokens
        local lines
        tokens,lines=parse(text)
        options.config_files[args[1]]=tokens;options.config_lines[args[1]]=lines
        options.config_generations[args[1]]=generation
      else
        tokens=nil;options.config_files[args[1]]=nil;options.config_lines[args[1]]=nil
      end
    end
    if not tokens then vm:fail('configuration file not indexed: '..tostring(args[1])) end
    local handle=state.next_file;state.next_file=handle+1
    -- CONFIG stores user preferences after the third "check" marker.
    -- Earlier tokens describe immutable layout and must never be overridden.
    local preferences=args[1]=='config.cfg'
    state.files[handle]={tokens=tokens,lines=options.config_lines[args[1]],
      cursor=1,name=args[1],preferences=preferences}
    return handle
  end)
  local function readfile(vm,args,numeric)
    assert(#args==1,'file_read signature')
    local file=state.files[args[1]]
    if not file then vm:fail('invalid file handle') end
    local at=file.cursor
    local value=file.tokens[at]
    if numeric and value~=nil then
      -- String reads remove paired quotes, but native numeric reads call
      -- atoi on the original comma field (so "73" converts to zero).
      local remainder=(file.lines or options.config_lines[file.name]or{})[at]
      if remainder then value=remainder.text:match('^[^,]*')end
    end
    if file.preferences and value=='check'then
      file.preference_checks=(file.preference_checks or 0)+1
    end
    if file.preferences and(file.preference_checks or 0)>=3 then
      local frame=vm:frame()
      local row=frame.script.code[frame.index]
      local opcode=row and vm.opcodes[row[2]]
      if opcode and opcode[1]:match('^stp?%.')and
         math.floor(row[3]/32)%8==0 then
        state.preference_bindings[at]={hash=row[4],numeric=numeric}
        if file.apply_preferences==nil then
          file.apply_preferences=not state.preference_loaded
          state.preference_loaded=true
        end
        local saved
        if file.apply_preferences and options.preference_tokens then saved=options.preference_tokens[at]end
        if saved~=nil then value=tostring(saved)end
      end
    end
    if value==nil then value='' end
    file.cursor=file.cursor+1
    if numeric then
      -- Original $file_read passes the token to decimal atoi. Markers and
      -- actual EOF therefore convert to zero, rather than raising an error.
      return providers['$atoi'](vm,{value})
    end
    return value
  end
  define('$file_read',function(vm,args) return readfile(vm,args,true) end)
  define('$file_read$',function(vm,args) return readfile(vm,args,false) end)
  define('$file_read_line$',function(vm,args)
    assert(#args==1)
    local file=state.files[args[1]]
    if not file then vm:fail('invalid file handle') end
    local remainder=(file.lines or options.config_lines[file.name])[file.cursor]
    if not remainder then return '' end
    file.cursor=remainder.next
    local value=remainder.text
    if value:sub(1,1)=='"' and value:sub(-1)=='"' then value=value:sub(2,-2) end
    return value
  end)
  define('$file_read_line_raw$',function(vm,args)
    assert(#args==1)
    local file=assert(state.files[args[1]],'invalid raw line handle')
    local lines=assert(file.lines or options.config_lines[file.name],'raw file content missing')
    while true do
      local row=lines[file.cursor]
      if not row then return''end
      file.cursor=row.next
      local value=row.text:match('^[^;]*'):gsub('//.*$',''):match('^[%z\1-\32]*(.-)[%z\1-\32]*$')
      if value~=''then return value end
    end
  end)
  define('$file_write_open',function(vm,args)
    assert(#args==1 and type(args[1])=='string','file_write_open signature')
    if not options.file_write then vm:fail('script file writer unavailable')end
    local handle=state.next_file;state.next_file=handle+1
    options.file_write(args[1],'')
    options.config_files[args[1]]=nil;options.config_lines[args[1]]=nil
    state.files[handle]={name=args[1],writer=true,text=''}
    return handle
  end)
  define('$file_puts',function(vm,args)
    assert(#args==2 and type(args[2])=='string','file_puts signature')
    local file=assert(state.files[args[1]],'invalid output file handle')
    assert(file.writer,'file_puts requires output handle')
    local text=file.text..args[2]:match('^[^%z]*')..'\n'
    assert(#text<=64*1024*1024,'script output file exceeds memory limit')
    options.file_write(file.name,text)
    options.config_files[file.name]=nil;options.config_lines[file.name]=nil
    file.text=text
    return args[1]
  end)
  define('$file_close',function(vm,args)
    assert(#args==1,'file_close signature')
    if not state.files[args[1]] then vm:fail('invalid close handle') end
    state.files[args[1]]=nil;return 0
  end)
  define('$strupr$',function(vm,args)
    assert(#args==1,'strupr signature');return string.upper(args[1])
  end)
  define('$strlwr$',function(vm,args)
    assert(#args==1,'strlwr signature');return string.lower(args[1])
  end)
  define('$dim_create#',function(vm,args)
    if #args<1 or #args>3 then vm:fail('dim_create dimension count') end
    local dims={}
    for i,n in ipairs(args) do
      if type(n)~='number' or n%1~=0 or n<=0 then vm:fail('invalid integer array dimension') end
      dims[i]=n
    end
    return {kind='array',element_type=0,dims=dims,values={}}
  end)
  define('$dim_create$#',function(vm,args)
    if #args<1 or #args>3 then vm:fail('dim_create dimension count')end
    local dims={}
    for i,n in ipairs(args)do
      if type(n)~='number'or n%1~=0 or n<0 then vm:fail('invalid array dimension')end
      dims[i]=n
    end
    return{kind='array',element_type=2,dims=dims,values={}}
  end)
  define('$dim_create%#',function(vm,args)
    local array=providers['$dim_create$#'](vm,args)
    array.element_type=1;return array
  end)
  for _,entry in ipairs{{'$dim_copy#',0},{'$dim_copy%#',1},{'$dim_copy$#',2}}do
    local element=entry[2]
    define(entry[1],function(vm,args)
      assert(#args==1 and type(args[1])=='table'and args[1].kind=='array'
        and args[1].element_type==element,'dim_copy array signature')
      local source=args[1];local result={kind='array',element_type=element,dims={},values={},
        native_dimensions=source.native_dimensions}
      for i,value in ipairs(source.dims)do result.dims[i]=value end
      for i,value in pairs(source.values)do result.values[i]=value end
      return result
    end)
  end
  for _,entry in ipairs{{'$dim_release#',0},{'$dim_release%#',1},{'$dim_release$#',2}}do
    local element=entry[2]
    define(entry[1],function(vm,args)
      -- 0x42F190..0x42F21C returns a new default array. Assigning that
      -- result releases the previous reference; aliases remain valid.
      assert(#args==0)
      return {kind='array',element_type=element,dims={1},values={}}
    end)
  end
  define('$client_width',function(vm,args)
    assert(#args==0,'client_width signature');return options.width
  end)
  define('$client_height',function(vm,args)
    assert(#args==0,'client_height signature');return options.height
  end)
  define('$min',function(vm,args)
    assert(#args>=2,'min signature')
    if options.minmax_arguments==2 then return math.min(args[1],args[2])end
    return math.min(unpack(args))
  end)
  define('$max',function(vm,args)
    assert(#args>=2,'max signature')
    if options.minmax_arguments==2 then return math.max(args[1],args[2])end
    return math.max(unpack(args))
  end)
  define('$abs',function(vm,args)
    assert(#args==1)
    local value=math.abs(args[1])
    return value==2147483648 and -2147483648 or value
  end)
  for _,operation in ipairs{'sin','cos','tan'}do
    local name=operation
    define('$'..name..'%',function(vm,args)
      assert(#args==1 and type(args[1])=='number')
      -- Original 0x4305B0/0x42E270/0x430D50 takes degrees and rounds
      -- the result to binary32; its stored pi constant is 3.1415926535.
      return vm:float(math[name](vm:float(args[1])*3.1415926535/180))
    end)
  end
  define('$timer',function(vm,args)
    assert(#args==0,'timer signature');return math.floor(options.now())
  end)
  local function create_page(vm,args,alpha)
    assert(#args==1 and type(args[1])=='string','page_create_file signature')
    if not options.asset then vm:fail('image resource provider missing') end
    local asset=options.asset(args[1],alpha)
    if not asset then vm:fail('image resource unavailable: '..args[1]) end
    local id=state.next_page;state.next_page=id+1
    local depth=asset.source_depth or 32
    graphics(vm,string.format('%s %d %d %s',depth==8 and 'load8' or 'load',id,alpha and 1 or 0,asset.file))
    state.pages[id]={asset=asset,width=asset.width,height=asset.height,alpha=alpha,depth=depth}
    if alpha and depth==32 then
      local mask=state.next_page;state.next_page=mask+1
      graphics(vm,string.format('alpha %d %d 1',id,mask))
      state.pages[id].antidata=mask;state.pages[id].owns_alpha=true
      state.pages[mask]={width=asset.width,height=asset.height,depth=8}
    end
    return id
  end
  define('$page_create_file',function(vm,args) return create_page(vm,args,false) end)
  define('$page_create_file_withalfa',function(vm,args) return create_page(vm,args,true) end)
  local function blank_page(vm,args,alpha)
    assert(#args==2 or #args==3,'page_create signature')
    for i=1,2 do
      local n=args[i]
      if type(n)~='number' or n%1~=0 or n< -2147483648 or n>32768 then
        vm:fail('invalid page dimensions')
      end
    end
    -- Original SUMIRE 0x44ABA0/0x44ADF0 diagnoses nonpositive dimensions,
    -- then allocates max(1,width) by max(1,height). Its hidden save-menu
    -- navigation controls request 0x0 pages during highlight callbacks.
    local width,height=math.max(1,args[1]),math.max(1,args[2])
    if width*height>16*1024*1024 then vm:fail('page allocation budget exceeded') end
    local id=state.next_page;state.next_page=id+1
    local depth=(args[3]==0) and 8 or 32
    graphics(vm,string.format('create %d %d %d 0 %d',id,width,height,depth))
    state.pages[id]={width=width,height=height,alpha=alpha,depth=depth,operations={}}
    if alpha then
      if depth~=32 then vm:fail('indexed page with alpha needs palette semantics') end
      local mask=state.next_page;state.next_page=mask+1
      graphics(vm,string.format('alpha %d %d 0',id,mask))
      state.pages[id].antidata=mask;state.pages[id].owns_alpha=true
      state.pages[mask]={width=width,height=height,depth=8}
    end
    return id
  end
  define('$page_create',function(vm,args) return blank_page(vm,args,false) end)
  define('$page_create_withalfa',function(vm,args) return blank_page(vm,args,true) end)
  define('$page_drawmode',function(vm,args)
    assert(#args==2)
    local page=state.pages[args[1]]
    if not page or page.depth~=32 then vm:fail('drawmode requires a 32-bit page')end
    graphics(vm,string.format('drawmode %d %d',args[1],args[2]))
    page.drawmode=args[2];return 0
  end)
  define('$page_len_x',function(vm,args)
    assert(#args==1,'page_len_x signature')
    local page=state.pages[args[1]]
    if not page then vm:fail('page not found') end
    return page.width
  end)
  define('$page_len_y',function(vm,args)
    assert(#args==1,'page_len_y signature')
    local page=state.pages[args[1]]
    if not page then vm:fail('page not found') end
    return page.height
  end)
  define('$page_is_exist',function(vm,args)
    assert(#args==1,'page_is_exist signature')
    return state.pages[args[1]] and 1 or 0
  end)
  local function copy(vm,args,extended)
    assert(#args>=6 and #args<=(extended and 9 or 8),'grp_copy signature')
    if not state.pages[args[1]] or not state.pages[args[6]] then
      state.expired_copy_calls=(state.expired_copy_calls or 0)+1
      return 0
    end
    local request={}
    local snapshot
    if args[1]==state.frontbuffer and state.screen_snapshot then
      snapshot=state.screen_snapshot
    elseif args[1]==state.frontbuffer and sprites then
      local page=state.pages[args[1]]
      snapshot=state.next_page;state.next_page=snapshot+1
      graphics(vm,string.format('create %d %d %d 0',snapshot,page.width,page.height))
      graphics(vm,string.format('copy %d 0 0 %d %d %d 0 0',args[1],page.width,page.height,snapshot))
      state.pages[snapshot]={width=page.width,height=page.height,depth=32}
      sprites.capture(vm,snapshot,args[1])
    end
    for index=1,(extended and 9 or 8) do
      local value=index==1 and(snapshot or args[index])or args[index]
      if value==nil then value=(index==7 and args[2]) or (index==8 and args[3]) or 0 end
      if type(value)~='number' or value%1~=0 then vm:fail('nonintegral grp_copy argument') end
      request[#request+1]=value
    end
    if extended then
      local controls=options.graphics_controls or{}
      request[#request+1]=controls.color_bytes or 4
      request[#request+1]=controls.indexed_extcopy==false and 0 or 1
    end
    graphics_numbers(vm,extended and 'extcopy'or'copy',request)
    if snapshot and snapshot~=state.screen_snapshot then
      graphics(vm,'release '..snapshot);state.pages[snapshot]=nil
    end
    return 0
  end
  define('$grp_copy',function(vm,args) return copy(vm,args,false) end)
  define('$grp_extcopy',function(vm,args) return copy(vm,args,true) end)
  define('$grp_reverse',function(vm,args)
    assert(#args==5)
    if not state.pages[args[1]]then return 0 end
    graphics(vm,string.format('reverse %d %d %d %d %d',unpack(args)));return 0
  end)
  define('$grp_revmulcopy',function(vm,args)
    assert(#args>=6 and #args<=8)
    if not state.pages[args[1]]or not state.pages[args[6]]then return 0 end
    graphics(vm,string.format('revmulcopy %d %d %d %d %d %d %d %d',
      args[1],args[2],args[3],args[4],args[5],args[6],args[7]or args[2],args[8]or args[3]))
    return 0
  end)
  define('$grp_mulcopy',function(vm,args)
    assert(#args==8 or((options.graphics_controls or{}).optional_mulcopy_coordinates~=false
      and #args>=6 and #args<=8),'grp_mulcopy signature')
    if not state.pages[args[1]]or not state.pages[args[6]]then return 0 end
    graphics(vm,string.format('mulcopy %d %d %d %d %d %d %d %d',
      args[1],args[2],args[3],args[4],args[5],args[6],args[7]or args[2],args[8]or args[3]))
    return 0
  end)
  define('$grp_overlayboxfill',function(vm,args)
    assert(#args==6,'grp_overlayboxfill signature')
    if not state.pages[args[1]]then return 0 end
    graphics(vm,string.format('overlayfill %d %d %d %d %d %d',unpack(args)));return 0
  end)
  define('$make_mosaic',function(vm,args)
    assert(#args==9,'make_mosaic signature')
    if not state.pages[args[1]]or not state.pages[args[6]]then return 0 end
    -- Mosaic and rand() share Majiro's single-thread CRT stream. The seed is
    -- part of the command, so graphics checkpoint replay is deterministic.
    local request={'mosaic'}
    for _,value in ipairs(args)do
      assert(type(value)=='number'and value%1==0,'make_mosaic requires integers')
      request[#request+1]=string.format('%.0f',value)
    end
    request[#request+1]=string.format('%.0f',state.random_seed or 1)
    local reply=graphics(vm,table.concat(request,' '))
    state.random_seed=assert(tonumber(reply:match('^OK (%d+)$')),'mosaic random result missing')
    return 0
  end)
  define('$grp_swap',function(vm,args)
    assert(#args>=6 and #args<=8)
    if not state.pages[args[1]]or not state.pages[args[6]]then return 0 end
    local values={'swap'}
    for i=1,8 do values[#values+1]=string.format('%.0f',args[i]or(i==7 and args[2]or args[3]))end
    graphics(vm,table.concat(values,' '));return 0
  end)
  define('$grp_modify_copy',function(vm,args)
    assert(#args==13,'grp_modify_copy signature')
    if not state.pages[args[1]]or not state.pages[args[6]]then vm:fail('transform page missing')end
    local request={'modify'}
    for _,value in ipairs(args)do request[#request+1]=string.format('%.9g',value)end
    graphics(vm,table.concat(request,' '));return 0
  end)
  define('$grp_modcopy',function(vm,args)
    assert(#args==10,'grp_modcopy signature')
    if args[4]<=0 or args[5]<=0 or args[9]<=0 or args[10]<=0 then return 0 end
    local transform={}
    for i=1,10 do transform[i]=args[i]end
    transform[11],transform[12],transform[13]=0,args[9]/args[4],args[10]/args[5]
    return providers['$grp_modify_copy'](vm,transform)
  end)
  local function fill(vm,args,extended)
    assert(#args==(extended and 7 or 6),'grp_boxfill signature')
    if not state.pages[args[1]] then vm:fail('fill page missing') end
    for _,value in ipairs(args) do
      if type(value)~='number' or value%1~=0 then vm:fail('nonintegral fill argument') end
    end
    graphics_numbers(vm,extended and 'extfill'or'fill',args);return 0
  end
  define('$grp_boxfill',function(vm,args)return fill(vm,args,false)end)
  define('$grp_extboxfill',function(vm,args)return fill(vm,args,true)end)
  define('$grp_mulboxfill',function(vm,args)
    assert(#args==6)
    local request={'mulfill'}
    for _,n in ipairs(args)do request[#request+1]=string.format('%.0f',n)end
    graphics(vm,table.concat(request,' '));return 0
  end)
  define('$grp_point_set',function(vm,args)
    assert(#args==4)
    graphics(vm,string.format('set %d %d %d %d',args[1],args[2],args[3],args[4]))
    return 0
  end)
  define('$grp_point_get',function(vm,args)
    assert(#args==3)
    local reply=graphics(vm,string.format('get %d %d %d',args[1],args[2],args[3]))
    local value=assert(tonumber(reply:match('^OK ([-%d]+)')),'point query invalid result')
    return value
  end)
  define('$grp_sepia',function(vm,args)
    assert(#args==7 or #args==8,'grp_sepia signature')
    local request={'sepia'}
    for _,n in ipairs(args)do request[#request+1]=string.format('%.0f',n)end
    graphics(vm,table.concat(request,' '));return 0
  end)
  define('$make_alfa_table',function(vm,args)
    assert(#args==3 and type(args[3])=='table','alpha lookup signature')
    local array=args[3]
    if array.kind~='array' or array.dims[1]<256 then vm:fail('alpha lookup length')end
    local request={'alphatable',tostring(args[1]),tostring(args[2])}
    for i=0,255 do request[#request+1]=tostring(array.values[i]or 0)end
    graphics(vm,table.concat(request,' '));return 0
  end)
  local function lookup_values(vm,array)
    if type(array)~='table'or array.kind~='array'or array.element_type~=0 then
      vm:fail('pixel lookup requires an integer array')
    end
    local count=1
    for _,value in ipairs(array.dims)do count=count*value end
    if count<256 then vm:fail('pixel lookup requires 256 values')end
    local values={}
    for i=0,255 do values[#values+1]=string.format('%.0f',(array.values[i]or 0)%4294967296)end
    return table.concat(values,' ')
  end
  define('$fuchidori_copy',function(vm,args)
    assert(#args==6,'fuchidori_copy signature')
    for i=1,3 do if not state.pages[args[i]]then return 0 end end
    graphics(vm,string.format('fuchidori %d %d %d %d %d ',unpack(args,1,5))..
      lookup_values(vm,args[6]));return 0
  end)
  define('$grp_alfa_tabled_copy',function(vm,args)
    assert(#args==10,'grp_alfa_tabled_copy signature')
    for _,i in ipairs{1,6,9}do if not state.pages[args[i]]then return 0 end end
    local values={'tablecopy'}
    for i=1,9 do values[#values+1]=string.format('%.0f',args[i])end
    values[#values+1]=lookup_values(vm,args[10])
    graphics(vm,table.concat(values,' '));return 0
  end)
  define('$make_thumbnail',function(vm,args)
    assert(#args==10,'make_thumbnail signature')
    if not state.pages[args[1]]or not state.pages[args[6]]then return 0 end
    local values={'thumbrect'}
    for _,value in ipairs(args)do values[#values+1]=string.format('%.0f',value)end
    graphics(vm,table.concat(values,' '));return 0
  end)
  define('$write_pic_cache',function(vm,args)
    assert(#args==2 and type(args[2])=='string','write_pic_cache signature')
    local page=state.pages[args[1]]
    if not page or page.depth~=32 then return 0 end
    if not options.file_write then vm:fail('picture cache storage provider missing')end
    local reply=graphics(vm,'cachebmp '..args[1])
    local hex=assert(reply:match('^OK data ([0-9a-f]+)$'),'picture cache encoder failed')
    local bytes=hex:gsub('..',function(value)return string.char(tonumber(value,16))end)
    local folder=(options.environment or{}).CACHEFOLDER or''
    local name=(folder~=''and(folder..'/')or'')..args[2]
    local result=options.file_write(name,bytes)
    if result==false then vm:fail('picture cache storage write failed')end
    return 0
  end)
  define('$change_cursor',function(vm,args)
    assert(#args==1 and type(args[1])=='string','change_cursor signature')
    if not options.change_cursor then vm:fail('cursor host provider missing')end
    options.change_cursor(args[1]);return 0
  end)
  define('$set_wallpaper',function(vm,args)
    assert(#args==2 and type(args[1])=='string'and type(args[2])=='number','set_wallpaper signature')
    if not options.wallpaper then vm:fail('wallpaper host provider missing')end
    return options.wallpaper(args[1],args[2])
  end)
  local function dispose_page(vm,id)
    if not state.pages[id]then return 0 end
    local page=state.pages[id]
    graphics(vm,string.format('release %d',id))
    if page.owns_alpha then state.pages[page.antidata]=nil end
    state.pages[id]=nil;return 0
  end
  define('$page_release',function(vm,args)
    assert(#args==1,'page_release signature')
    -- Original 0x44B510 -> 0x46F260 refuses deletion while a sprite
    -- references the source. Internal sprite auto-release bypasses this
    -- script-level guard and calls the page destructor directly.
    for _,sprite in pairs(state.sprites or{})do
      if sprite.page==args[1]or sprite.animation_source==args[1]then return 0 end
    end
    return dispose_page(vm,args[1])
  end)
  define('$page_set_antidata',function(vm,args)
    assert(#args==2,'page_set_antidata signature')
    local page,mask=state.pages[args[1]],state.pages[args[2]]
    -- Original 0x41AAB0 diagnoses incompatible pages and returns zero
    -- without changing the existing association. Shipped UI resources
    -- include a 150x300 color page beside a 150x200 optional mask.
    if not page or page.depth~=32 or(args[2]~=0 and not mask)then return 0 end
    if mask and(mask.depth~=8 or page.width~=mask.width or page.height~=mask.height)then return 0 end
    graphics(vm,string.format('antidata %d %d',args[1],args[2]))
    if page.owns_alpha then state.pages[page.antidata]=nil end
    page.antidata=args[2];page.owns_alpha=false;return 0
  end)
  define('$get_alfapage',function(vm,args)
    assert(#args==1,'get_alfapage signature')
    local page=state.pages[args[1]]
    if not page then vm:fail('alpha owner missing') end
    return page.antidata or 0
  end)
  local image_key=options.modules('runtime/majiro_strings.lua').resource_key
  local function picture(name)
    local key=image_key(name)
    local stem,extension=key:match('^(.*)%.([^%.]+)$')
    if stem and({png=true,bmp=true,rct=true,rc8=true})[extension]then key=stem end
    local meta=options.image_metadata
    return meta[key..'.png'] or meta[key..'.bmp'] or meta[key..'.rct'] or meta[key..'.rc8'] or meta[key]
  end
  local function picture_dimensions(vm,name)
    local meta=picture(name)
    if meta then return meta end
    local key=image_key(name)
    local stem,extension=key:match('^(.*)%.([^%.]+)$')
    if stem and({png=true,bmp=true,rct=true,rc8=true})[extension]then key=stem end
    for _,suffix in ipairs{'.png','.bmp','.rct','.rc8',''}do
      if(options.resource_names or{})[key..suffix]then
        vm:fail('picture dimensions missing for an existing resource: '..name)
      end
    end
    -- The native missing-image/cancel path returns a 1x1 dimension, just
    -- like page_create_file's empty optional page.
    return{width=1,height=1}
  end
  define('$pic_len_x',function(vm,args)
    assert(#args==1);local meta=picture_dimensions(vm,args[1])
    return meta.width
  end)
  define('$pic_len_y',function(vm,args)
    assert(#args==1);local meta=picture_dimensions(vm,args[1])
    return meta.height
  end)
  define('$pic_is_exist',function(vm,args)
    assert(#args==1)
    local found=picture(args[1])
    if not found then
      state.missing_picture_queries=state.missing_picture_queries or{}
      local log=state.missing_picture_queries
      if #log<1000 then
        local frame=vm:frame()
        log[#log+1]={name=args[1],script=frame and frame.script.name,offset=vm.current_offset}
      end
    end
    return found and 1 or 0
  end)
  define('$pic_unpack',function(vm,args)
    assert(#args==2 or #args==4,'pic_unpack signature')
    if not state.pages[args[1]] then vm:fail('picture destination missing') end
    -- Original 0x44BA32 attaches filename_.rc8 and uses the masked blitter.
    -- UI overlays contain black RGB outside their mask; raw copying erases
    -- the background already present on the destination page.
    local temporary=create_page(vm,{args[2]},true)
    local page=state.pages[temporary]
    providers['$grp_extcopy'](vm,{temporary,0,0,page.width,page.height,args[1],args[3] or 0,args[4] or 0,0})
    providers['$page_release'](vm,{temporary})
    return 0
  end)
  define('$rgb',function(vm,args)
    assert(#args==3,'rgb signature')
    local result=0
    for i,n in ipairs(args)do result=result+math.max(0,math.min(255,math.floor(n)))*256^(i-1)end
    return result
  end)
  define('$rgba',function(vm,args)
    assert(#args==4,'rgba signature')
    local result=0
    for i,n in ipairs(args)do result=result+math.max(0,math.min(255,math.floor(n)))*256^(i-1)end
    return result>=2147483648 and result-4294967296 or result
  end)
  sprites=options.modules('runtime/majiro_sprites.lua').install(define,state,options,graphics,providers,dispose_page)
  state.before_hide=function(vm)
    if not state.frontbuffer then return end
    release_screen_snapshot(vm)
    local page=state.pages[state.frontbuffer]
    local id=state.next_page;state.next_page=id+1
    graphics(vm,string.format('create %d %d %d 0',id,page.width,page.height))
    graphics(vm,string.format('copy %d 0 0 %d %d %d 0 0',state.frontbuffer,page.width,page.height,id))
    state.pages[id]={width=page.width,height=page.height,depth=32}
    local frame=vm:frame()
    local target=frame and frame.script.name
    -- The pause menu leaves its exit animations running on other threads.
    -- Keep those transient buttons out of the next modal's frozen backdrop.
    local leaving_menu=state.active_ui_script=='menu.mjo'and target~='menu.mjo'
    local console_owner=state.console and state.console.owner_script
    local modal_backdrop=console_owner and target~=console_owner
    sprites.capture(vm,id,state.frontbuffer,function(s)
      return s and((leaving_menu and s.source_script=='menu.mjo')
        or(modal_backdrop and s.source_script==console_owner))
    end)
    state.screen_snapshot=id
  end
  state.after_show=release_screen_snapshot
  local text_module=options.modules('runtime/majiro_text.lua')
  options.text_width=text_module.width_cache(options)
  local console,console_actions=options.modules('runtime/majiro_console.lua').install(define,state,options,emit)
  options.modules('runtime/majiro_settings.lua').install(define,state,options)
  state.media_providers=providers
  options.modules('runtime/majiro_media.lua').install(define,state,options)
  options.modules('runtime/majiro_fontout.lua').install(define,state,options,graphics)
  strings=options.modules('runtime/majiro_strings.lua').install(define,state,options)
  options.fast_mode=function(vm)return providers['$is_fast_mode'](vm,empty_args or{})~=0 end
  local screen=options.modules('runtime/majiro_screen.lua').install(define,state,options)
  local input=options.modules('runtime/majiro_input.lua').install(define,state,options,screen)
  options.modules('runtime/majiro_capture.lua').install(define,state,options)
  options.modules('runtime/majiro_platform.lua').install(define,state,options,screen)
  local text=text_module.install(state,options,emit,providers)
  local saves=options.modules('runtime/majiro_save.lua').install(define,state,options,providers,graphics)
  options.modules('runtime/majiro_psp_storage.lua').install(define,state,options,saves)
  options.modules('runtime/majiro_psp_dialog.lua').install(define,state,options)
  options.modules('runtime/majiro_psp_movie.lua').install(define,state,options)
  options.modules('runtime/majiro_psp_display.lua').install(define,state,options)
  options.modules('runtime/majiro_psp_vtimer.lua').install(define,state,options)
  options.modules('runtime/majiro_psp_acceleration.lua').install(define,state,options)
  local dialogs=options.modules('runtime/majiro_dialogs.lua').install(define,state,options,saves)
  local external=options.modules('runtime/majiro_external.lua').install(define,state,options)
  define('$call',function(vm,args,wants)
    -- Original 0x438620 preserves the caller frame and enters the named
    -- script at its main offset. Unlike exec, the script returns here.
    assert(#args>=1 and type(args[1])=='string')
    local script=vm:load(args[1])
    local parameters=vm:argument_slice(args,2)
    state.ui_waiting=false
    vm:enter(script,script.main,parameters,wants)
    return nil,true
  end)
  define('$call_sub_str',function(vm,args,wants)
    -- Original 0x4387A0 hashes the function string as CP932, loads the
    -- named file, then resolves that function in the target file first.
    assert(#args>=2 and type(args[1])=='string'and type(args[2])=='string')
    local script=vm:load(args[1]);local hash=strings.hash(args[2])
    local fn=script.function_map[hash];local offset=fn and fn.offset
    if not offset then
      local fn=vm.functions[hash]
      if fn then script,offset=fn.script,fn.offset end
    end
    if not offset then vm:fail('named script function missing: '..args[1]..' '..args[2])end
    local parameters=vm:argument_slice(args,3)
    state.ui_waiting=false
    vm:enter(script,offset,parameters,wants)
    return nil,true
  end)
  define('$call_sub',function(vm,args,wants)
    assert(#args>=2 and type(args[1])=='string'and type(args[2])=='number'
      and args[2]%1==0,'call_sub signature')
    local script=vm:load(args[1]);local hash=args[2]%4294967296
    local fn=script.function_map[hash];local offset=fn and fn.offset
    if not offset then
      local fn=vm.functions[hash]
      if fn then script,offset=fn.script,fn.offset end
    end
    if not offset then vm:fail('script function missing: '..args[1])end
    local parameters=vm:argument_slice(args,3)
    state.ui_waiting=false
    vm:enter(script,offset,parameters,wants)
    return nil,true
  end)
  define('$system_end',function(vm,args)
    -- Dispatcher 0x44063A persists engine state, tears down, then exits.
    assert(#args==0)
    saves.flush(vm)
    for _,spec in pairs(state.media.channels)do options.audio('stop',spec)end
    state.media.channels={};state.shutdown_requested=true;vm.status='finished'
    return 0
  end)
  define('$exec',function(vm,args)
    assert(#args>=1 and type(args[1])=='string')
    local script=vm:load(args[1])
    local parameters=vm:argument_slice(args,2)
    vm:exec(script,parameters)
    state.ui_waiting=false;state.reading_wait=false;state.reading_context=nil
    return nil,true
  end)
  define('$exec_func',function(vm,args)
    assert(#args>=1 and type(args[1])=='number'and args[1]%1==0,'exec_func signature')
    vm:exec_function(args[1],vm:argument_slice(args,2))
    state.ui_waiting=false;state.reading_wait=false;state.reading_context=nil
    return nil,true
  end)
  define('$reset_exec',function(vm,args)
    assert(#args==1 and type(args[1])=='string','reset_exec signature')
    local script=vm:load(args[1])
    assert(script.positions[script.main],'reset_exec target has no main entry')
    vm.entry_script=script.name
    vm:exit_context(4)
    state.ui_waiting=false;state.reading_wait=false;state.reading_context=nil
    return 0
  end)
  define('$thread_atend',function(vm,args)
    assert(#args==1 and type(args[1])=='number'and args[1]%1==0,'thread_atend signature')
    local target=vm:resolve(args[1])
    if not target then vm:fail('thread_atend function missing')end
    vm.threads[vm.thread_id].at_end={script=target.script.name,offset=target.offset}
    return 0
  end)
  define(0x0542e1b7,function(vm,args)
    assert(#args==0)
    state.console.skip_initial_newline=true
    return 0
  end)
  define(0x5131e234,function(vm,args)
    assert(#args==0)
    local c=state.console
    return((c.x-(c.configuration and c.configuration[2]or 0)+2147483648)%4294967296)-2147483648
  end)
  define(0xcc3e0342,function(vm,args)
    assert(#args==0)
    local c=state.console
    return((c.y-(c.configuration and c.configuration[3]or 0)+2147483648)%4294967296)-2147483648
  end)
  define(0xc46925cf,function(vm,args)
    assert(#args==0)
    -- The source activates its own window and drains queued window events.
    -- Yield at the host service boundary instead of recursively pumping JNI.
    if not options.platform then vm:fail('platform host provider missing: service_events')end
    local result=options.platform('service_events',{})
    if result==nil or result==false then vm:fail('platform event service failed')end
    vm.waiting={kind='yield'};return 0
  end)
  define(0x7547c477,function(vm,args)
    assert(#args==1 and type(args[1])=='string')
    state.execution_label=strings.uppercase(args[1]);return 0
  end)
  define(0x3dbd5408,function(vm,args)
    assert(#args==1 and type(args[1])=='string')
    local script=vm:load(args[1])
    assert(script.positions[script.main],'reset_exec target has no main entry')
    for name,spec in pairs(state.media.channels)do
      if name:sub(1,5)=='voice'then options.audio('stop',spec);state.media.channels[name]=nil end
    end
    state.voice_for_history=nil;state.text_buffer=''
    vm.entry_script=script.name;vm:exit_context(6)
    state.ui_waiting=false;state.reading_wait=false;state.reading_context=nil
    return 0
  end)
  define(0x321717d1,function(vm,args)
    assert(#args==1 and type(args[1])=='string')
    local bytes=options.cp932 and options.cp932(args[1])or args[1]
    assert(#bytes<=31,'voice selection label exceeds native field')
    state.voice_selection_labels=state.voice_selection_labels or{}
    assert(#state.voice_selection_labels<16,'voice selection table capacity exceeded')
    state.voice_selection_labels[#state.voice_selection_labels+1]=args[1]
    return 0
  end)
  define(0x2cd009af,function(vm,args)
    assert(#args<=3,'float array dimension count')
    local dims={}
    if #args==0 then dims={0,0,0}
    else
      for i,n in ipairs(args)do
        assert(type(n)=='number'and n%1==0 and n>=0,'invalid float array dimension')
        dims[i]=n
      end
    end
    return{kind='array',element_type=1,dims=dims,values={}}
  end)
  define(0x7d8b2c41,function(vm,args)
    assert(#args==1 and type(args[1])=='number'and args[1]%1==0,'font quality signature')
    local value=((args[1]+2147483648)%4294967296)-2147483648
    if not options.service then vm:fail('font quality host provider missing')end
    assert(options.service('font_quality',tostring(value))=='OK','font quality request failed')
    state.settings.font_quality=value;return 0
  end)
  define(0xdca7da63,function(vm,args)
    assert(#args<=1 and(args[1]==nil or type(args[1])=='string'),'source media check signature')
    -- Original builds search removable drives for the running executable.
    -- The portable host has already mounted the selected game directory:
    -- validate that mounted source instead of probing unrelated device paths.
    local names=assert(options.resource_names,'game source catalogue unavailable')
    if not names['start.mjo']then vm:fail('selected game source is unavailable: start.mjo missing')end
    state.source_media_check={requested_subdirectory=args[1]or'',mounted=true}
    return 0
  end)
  define(0x42f6fddf,function(vm,args)
    assert(#args==0)
    local now=(options.wall_now or options.now)()
    local elapsed=now-(state.last_poll_wall or now)
    elapsed=((elapsed+2147483648)%4294967296)-2147483648
    elapsed=math.max(0,math.min(1000,elapsed))
    state.time_control.offset=state.time_control.offset-elapsed
    return 0
  end)
  define(0x8cfc4573,function(vm,args)
    assert(#args==0);return state.console.page_message or''
  end)
  define('$exit',function(vm,args,wants)
    assert(#args<=1)
    if args[1]and args[1]~=0 then
      -- 0x44199E requests a voice/text stop even when negative suppresses
      -- the script-context exit.
      for name,spec in pairs(state.media.channels)do
        if name:sub(1,5)=='voice'then options.audio('stop',spec);state.media.channels[name]=nil end
      end
    end
    if not args[1]or args[1]>=0 then
      vm:exit_context();state.reading_wait=false;state.reading_context=nil
      state.ui_waiting=false;state.ui_areas={}
    end
    return 0
  end)
  state.progress=options.progress or{pictures={},read={}}
  state.progress.lines=state.progress.lines or{}
  -- Keep the on-disk readmark keys unchanged. Loaded script objects own a
  -- transient integer-line lookup so repeated line opcodes do not rebuild a
  -- SHA-256-prefixed string. Weak keys release this cache with trimmed scripts.
  local line_keys=setmetatable({},{__mode='k'})
  local function line_changed(vm,frame)
    -- Original line handlers update read marks only for context ID zero.
    -- Portable context IDs start at one; independent and child threads alike
    -- must not overwrite the main story's current-read state.
    if vm.thread_id~=1 then return end
    local script=frame.script
    local count=script.line_count or 0
    if count==0 then
      if #vm.frames<=1 then state.current_line_read=false end
      return
    end
    local keys=line_keys[script]
    if not keys then keys={};line_keys[script]=keys end
    local key=keys[frame.line]
    if not key then
      key=(script.source_sha256 or script.name)..':'..frame.line
      keys[frame.line]=key
    end
    -- Always consult the current persisted table: loading a checkpoint can
    -- replace progress and merge readmarks while the script remains loaded.
    local was_read=state.progress.lines[key]or false
    frame.native_line_read=was_read
    state.current_line_read=was_read
    if not was_read then state.progress_changed('lines',key,true)end
  end
  define(0xf6416e87,function(vm,args)assert(#args==0);return state.current_line_read and 1 or 0 end)
  state.progress.scripts=state.progress.scripts or{}
  local function script_key(name)
    local base=name:gsub('\\','/'):match('[^/]+$')or''
    return base:gsub('%.[^%.]*$',''):lower()..'.mjo'
  end
  local legacy_text_marks={}
  for position,flag in pairs(state.progress.read)do
    local name,offset=position:match('^(.-):(%d+)$')
    if name then
      name=script_key(name);state.progress.scripts[name]=true
      if flag==true then
        legacy_text_marks[name]=legacy_text_marks[name]or{}
        legacy_text_marks[name][position]=tonumber(offset)
      end
    end
  end
  local function migrate_text_marks(name,script,pause)
    local legacy=legacy_text_marks[script_key(name)]
    if not legacy or not script or(script.line_count or 0)<=0 or not script.source_sha256 then return end
    local offsets,maximum={},0
    for position,offset in pairs(legacy)do offsets[offset]=position;maximum=math.max(maximum,offset)end
    local line
    for i=1,#script.code do
      local row=script.code[i]
      if row[1]>maximum then break end
      if row[2]==0x83a then line=row[3]>=32768 and row[3]-65536 or row[3]end
      local position=offsets[row[1]]
      if position and row[2]==0x840 and line~=nil and
          state.progress.lines[script.source_sha256..':'..line]then
        state.progress_changed('read',position,nil)
      end
      if pause and i%128==0 then pause()end
    end
    legacy_text_marks[script_key(name)]=nil
  end
  local progress_worker,progress_migrated,progress_error
  local function progress_maintenance(vm)
    if progress_migrated or progress_error or not options.readmark_script then return end
    progress_worker=progress_worker or coroutine.create(function()
      local names={};for name in pairs(legacy_text_marks)do names[#names+1]=name end
      for _,name in ipairs(names)do
        if legacy_text_marks[name]then
          local ok,script=pcall(options.readmark_script,name)
          if ok then migrate_text_marks(name,script,coroutine.yield)end
          legacy_text_marks[name]=nil
          coroutine.yield()
        end
      end
      progress_migrated=true
    end)
    local ok,why=coroutine.resume(progress_worker)
    if not ok then progress_error=tostring(why)end
  end
  define('$is_read',function(vm,args)
    -- 0x441AF0 checks the read-record list, created at script load by
    -- 0x440EB4 -> 0x43A370, even before its first text instruction.
    assert(#args==1 and type(args[1])=='string')
    return state.progress.scripts[script_key(args[1])]and 1 or 0
  end)
  define(0x99a5de25,function(vm,args)
    -- Original 0x450CA0 looks up the same normalized ID as 0x451330.
    assert(#args==1 and type(args[1])=='string')
    local key=args[1]:match('^[^.]*'):lower()
    return(state.progress.pictures[key]or
      (state.progress.native_pictures or{})[strings.hash(key)])and 1 or 0
  end)
  define(0xeb5cc468,function(vm,args)
    -- Original handler 0x451330 records normalized picture IDs in a bounded
    -- global viewed-picture table. It does not create or display the picture.
    assert(#args==1 and type(args[1])=='string')
    local key=args[1]:match('^[^.]*'):lower()
    if not state.progress.pictures[key] then
      local count=0;for _ in pairs(state.progress.pictures)do count=count+1 end
      if count>=10000 then return -1 end
      state.progress_changed('pictures',key,true)
    end
    return 0
  end)
  define('$wait',function(vm,args)
    assert(#args>=1 and #args<=2)
    local reader=state.reading_context
    if reader and reader.thread==vm.thread_id then
      state.reading_wait=#vm.frames<=reader.depth and state.console.visible
    end
    -- Original 0x442589 stores now-10 for wait(-2), requesting a scheduler
    -- yield without waiting for a new display frame. wait(0) also has an
    -- already-reached deadline. Positive waits still use real time.
    if args[1]==-2 or args[1]==0 then vm.waiting={kind='yield'}
    elseif args[1]<0 then vm.waiting={kind='context',fast_interrupt=true}
    else vm.waiting={kind='time',until_ms=options.now()+args[1],fast_interrupt=true}end
    return 0
  end)
  define('$timer_progress',function(vm,args)
    assert(#args==3)
    if args[2]<=0 then return args[3]end
    local elapsed=math.min(math.abs(options.now()-args[1]),args[2])
    local value=elapsed*args[3]/args[2]
    return value<0 and math.ceil(value)or math.floor(value)
  end)
  define('$timer_sync',function(vm,args,wants)
    assert(#args==2)
    local start=args[1]
    if math.abs(options.now()-start)>=args[2]*10 then start=options.now()end
    local until_ms=start+args[2]
    vm.waiting={kind='time',until_ms=until_ms,wants_result=wants,resume_value=until_ms}
    return nil,true
  end)
  define('$invalidate_disable',function(vm,args)
    assert(#args==0);state.invalidate_depth=state.invalidate_depth+1
    state.invalidate=state.invalidate_depth==0;return 0
  end)
  define('$invalidate_enable',function(vm,args)
    assert(#args==0);state.invalidate_depth=state.invalidate_depth-1
    state.invalidate=state.invalidate_depth==0;state.dirty=true;return 0
  end)
  define('$invalidate_rect',function(vm,args)
    assert(#args==1 or #args==5,'invalidate_rect signature')
    if not state.pages[args[1]] then vm:fail('invalidate page missing') end
    state.dirty=true;return 0
  end)
  define('$draw_wait',function(vm,args)
    assert(#args<=1)
    -- Original 0x4418F1/0x471220 returns immediately while invalidation is
    -- suspended. Otherwise real playback waits for the finished frame.
    if state.invalidate_depth~=0 then return 0 end
    local real=options.wait_for_present
    if type(real)=='function'then real=real()end
    if real then
      state.present_requested=state.present_requested+1
      vm.waiting={kind='present',generation=state.present_requested}
    else vm.waiting={kind='time',until_ms=options.now()+1}end
    state.dirty=true;return 0
  end)
  define('$thread_begin',function(vm,args)
    assert(#args>=1)
    local parameters=vm:argument_slice(args,2)
    return vm:spawn(args[1],parameters,false)
  end)
  define('$thread_begin_child',function(vm,args)
    assert(#args>=1)
    local parameters=vm:argument_slice(args,2)
    return vm:spawn(args[1],parameters,true)
  end)
  define('$thread_end',function(vm,args)
    assert(#args<=1)
    local target=args[1]or vm.thread_id
    -- The original refuses to end its primary context (native ID zero).
    -- Internal VM IDs start at one; exit/reset use terminate directly.
    if target==0 or target==1 then return 0 end
    vm:terminate(target);return 0
  end)
  define('$thread_is_exist',function(vm,args)
    assert(#args==1);local t=vm.threads[args[1]]
    return t and not t.finished and 1 or 0
  end)
  define(0xc438ba98,function(vm,args)
    assert(#args==0)
    local thread=vm.threads[vm.thread_id]
    state.modal_stack=state.modal_stack or {}
    state.modal_stack[#state.modal_stack+1]={thread=vm.thread_id,areas=thread.areas,
      defaults=thread.area_defaults,save=state.settings.save,save_menu=state.settings.save_menu}
    thread.areas={};thread.area_defaults={}
    state.settings.save=false;state.settings.save_menu=false
    state.ui_waiting=false;return 0
  end)
  define(0x3378635d,function(vm,args)
    -- Original 0x450DD0 pairs with 0x450B40 and restores suspended areas.
    assert(#args==0)
    local saved=state.modal_stack and table.remove(state.modal_stack)
    if not saved then vm:fail('modal context stack underflow')end
    local thread=vm.threads[saved.thread]
    if not thread then vm:fail('modal owner thread missing')end
    thread.areas,thread.area_defaults=saved.areas,saved.defaults
    state.settings.save,state.settings.save_menu=saved.save,saved.save_menu
    state.ui_areas=thread.areas;state.ui_waiting=false;return 0
  end)
  local window_menus=options.modules('runtime/majiro_window_menus.lua').new(state,dispatch_event)
  local function poll(vm,event)
    polled_event=event and(event.host_wake or (event.input_activity or 0)>0 or
      (event.buttons or 0)~=0 or next(event.pressed or {})~=nil or
      event.x~=nil and (event.x~=state.input.physical_x or event.y~=state.input.physical_y))
    if event and event.window_command and event.window_command~=0 then
      state.window_menu_result=window_menus.request(vm,event.window_command)
    end
    if external.poll(vm)then return false end
    state.last_poll_wall=(options.wall_now or options.now)()
    if dialogs.poll(vm)then return not dialogs.active()end
    window_menus.poll(vm)
    input.sample(event or {})
    if state.media.update_pending then state.media.update_pending(vm)end
    if not event or event.sample_animation~=false or not state.animation_active then sprites.update()end
    vm:each_thread(function()
      if state.media.poll_movie_wait and state.media.poll_movie_wait(vm)then return end
      -- A host instruction-budget slice can end inside a source function.
      -- Keep a click pending until that thread yields to its source scheduler;
      -- otherwise unwinding an ancestor hook can skip half of a picture
      -- transaction, including its matching invalidate_enable.
      local input_boundary=vm.waiting~=nil
      -- Original scheduler 0x439277 -> 0x439286 activates a forward
      -- left-selection handler in the main context while fast mode is on.
      -- This also releases a PAUSE entered before CTRL/the skip button.
      if input_boundary and vm.thread_id==1 and providers['$is_fast_mode'](vm,empty_args or{})~=0 then
        vm:signal('left',true)
      end
      -- An active source button area owns the left click. A stale text
      -- advance handler must not consume the same tap before areaevent_check.
      if input_boundary and not state.ui_waiting and
          state.input.buttons%2==1 and vm:signal('left') then
        state.input.buttons=state.input.buttons-1
      end
      if input_boundary and math.floor(state.input.buttons/2)%2==1 and vm:signal('right') then
        state.input.buttons=state.input.buttons-2
      end
      local wait=vm.waiting
      if not wait then return end
      -- Original 0x4424F8 cancels the main context's existing $wait as
      -- soon as source fast mode is active; background timers keep running.
      if wait.fast_interrupt and vm.thread_id==1 and providers['$is_fast_mode'](vm,empty_args or{})~=0 then
        vm.waiting=nil
        if wait.wants_result then vm:push(wait.resume_value or 0)end
        return
      end
      if wait.kind=='movie'and(not state.media.movie or
         options.movie('status',state.media.movie)==0)then vm.waiting=nil;return end
      local console_idle=rawequal(wait,idle_wait) and idle_console(vm,wait)
      if console_idle and not polled_event and wall_now()<idle_until then return end
      if wait.kind=='time' and (options.now()>=wait.until_ms or console_idle and polled_event) then
        vm.waiting=nil
        if wait.wants_result then vm:push(wait.resume_value or 0)end
        return
      end
      if wait.kind=='audio'then
        if wait.channel then
          local spec=state.media.channels[wait.channel]
          if not spec or spec.generation~=wait.generation or not options.audio('playing',spec)then
            vm.waiting=nil;return
          end
          wait.until_ms=not spec.loop and spec.paused_at==nil and
            math.max(wall_now()+10,spec.started+spec.duration_ms)or nil
        elseif wait.until_ms and wall_now()>=wait.until_ms then vm.waiting=nil;return end
      end
      if wait.kind=='present' and state.present_completed>=wait.generation then
        vm.waiting=nil;return
      end
      input.resume_wait(vm,wait)
    end)
    return not vm.waiting
  end
  local aliases=options.modules('runtime/majiro_syscall_aliases.lua')
  options.modules('runtime/majiro_tiles.lua').install(define,state,options)
  for hash,name in pairs(aliases)do
    if not providers[hash]and providers[name]then providers[hash]=providers[name]end
  end
  for hash,rule in pairs(options.modules('runtime/majiro_native_constants.lua'))do
    if not providers[hash]then
      local argc=rule.argc
      define(hash,function(vm,args)assert(#args==argc,'native constant signature');return 0 end)
    end
  end
  local function invoke(vm,hash,args,wants_result)
    local call=resolved_calls[hash]
    if not call then
      local name=state.names[hash]
      local label=name or string.format('%08x',hash)
      local kind=result_types[hash] or ((label:sub(-1)=='%'or label=='$rand!')and 1 or false)
      call={name=name or false,label=label,result_type=kind}
      resolved_calls[hash]=call
    end
    local provider=providers[hash] or(call.name and providers[call.name])
    if not provider then
      vm:fail(string.format('unimplemented syscall %08x %s argc=%d',hash,call.name or '?',#args))
    end
    local name=call.label
    if state.stats_enabled then state.calls[name]=(state.calls[name] or 0)+1 end
    local ok,value,deferred=pcall(provider,vm,args,wants_result)
    if not ok then
      if vm.status=='blocked' then error(value,0) end
      vm:fail('syscall '..name..': '..tostring(value))
    end
    return value,deferred==true or nil,call.result_type or nil
  end
  options.native_rebuild_step=function(vm)return poll(vm,{buttons=0,held_buttons=0})end
  return {invoke=invoke,state=state,providers=providers,sprites=sprites,emit=emit,
    dispatch_event=dispatch_event,window_menus=window_menus,saves=saves,dialogs=dialogs,
    wall_deadline=wall_deadline,next_wake=next_wake,
    resume_action=function(vm,action)
      if action.name=='console_redraw'then
        console_actions.redraw(vm,action)
        return
      end
      if action.name=='chapter_menu_return'then
        local outgoing={}
        for id,sprite in pairs(state.sprites)do
          if id>=action.first_sprite and sprite.source_script=='menu.mjo'then
            outgoing[#outgoing+1]=id
          end
        end
        for _,id in ipairs(outgoing)do providers['$sprite_release'](vm,{id})end
        local thread=assert(vm.threads[action.thread],'chapter menu owner missing')
        thread.areas,thread.area_defaults,thread.area_focus=action.areas,action.defaults,action.focus
        state.settings.save,state.settings.save_menu=action.save,action.save_menu
        state.ui_areas=thread.areas;state.active_ui_script=action.script
        state.chapter_menu_active=nil;state.ui_waiting=false
        return
      end
      assert(action.name=='input_return','unknown host continuation')
      if action.reading then state.reading_wait=true end
    end,
    presented=function(generation)
      state.present_completed=math.max(state.present_completed,generation or 0)
      local page=state.fast_page
      if page and not page.started and state.present_completed>=page.generation then
        page.started=wall_now()
      end
    end,
    strings=strings,
    line_changed=line_changed,
    persistent_changed=function()state.persist_changed('persistent_globals')end,
    script_loaded=function(name,script)
      local key=script_key(name)
      -- Retire only old offsets covered by this exact source's native bitmap.
      if not options.readmark_script then migrate_text_marks(name,script)end
      if not state.progress.scripts[key]then
        state.progress_changed('scripts',key,true)
      end
    end,
    progress_maintenance=progress_maintenance,
    text=text,screen=screen,
    input=input,
    poll=poll,
    after_init=function(vm,done,reason)
      if reason~=nil then
        sprites.reset()
        release_screen_snapshot(vm)
        state.ui_waiting=false;state.ui_areas={};state.active_ui_script=nil
        state.reading_wait=false;state.reading_context=nil;state.fast_page=nil
        state.modal_stack={}
        state.chapter_menu_active=nil
        state.input.buttons=0;state.input.held_buttons=0;state.input.pressed={};state.input.down={}
        providers['$reset_fast_mode'](vm,{})
      end
      -- Host result 5 selects restart; 0x45AC70 then clears ESI before
      -- invoking HOT_RESET. Passing 5 would restore the previous scene's
      -- picture/filter state over the new title.
      emit(vm,'HOT_RESET',{0,'',0},done)
    end}
end
return M
