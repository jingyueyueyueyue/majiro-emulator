-- Majiro save-slot metadata and UI access. Pixel resources remain shared.
local M={}
local replay_operations={create=true,load=true,load8=true,alpha=true,antidata=true,copy=true,
  extcopy=true,swap=true,fill=true,extfill=true,mulfill=true,set=true,sepia=true,alphatable=true,
  text=true,glyphs=true,paste=true,modify=true,thumbnail=true,release=true,drawmode=true,
  reverse=true,revmulcopy=true,mulcopy=true,overlayfill=true,mosaic=true,
  thumbrect=true,fuchidori=true,tablecopy=true,smoothframe=true,
  page_state=true,page_meta=true,page_pixels=true,blitmod=true,glyph9=true,fadetablecopy=true}
function M.validate_checkpoint(packet,commands)
  assert(type(packet)=='table'and packet.schema==1 and type(packet.state)=='table'
    and type(packet.vm)=='table'and type(commands)=='table','invalid checkpoint structure')
  local function finite(value)
    return type(value)=='number'and value==value and math.abs(value)<math.huge
  end
  assert(finite(packet.clock)and finite(packet.wall_clock or packet.clock),'invalid checkpoint clock')
  local saved=packet.state
  for _,key in ipairs{'console','settings','input','media','pages','progress','registry',
    'preference_bindings'}do
    assert(type(saved[key])=='table','checkpoint state missing '..key)
  end
  for _,key in ipairs{'pictures','read'}do
    assert(type(saved.progress[key])=='table','checkpoint progress missing '..key)
  end
  for _,key in ipairs{'lines','scripts'}do
    assert(saved.progress[key]==nil or type(saved.progress[key])=='table','invalid checkpoint progress '..key)
  end
  assert(type(saved.media.channels)=='table'and finite(saved.media.generation)
    and saved.media.generation>=0 and saved.media.generation%1==0,'invalid checkpoint media')
  for channel,spec in pairs(saved.media.channels)do
    assert(type(channel)=='string'and type(spec)=='table'and spec.id==channel
      and type(spec.file)=='string'and finite(spec.started)and finite(spec.duration_ms)
      and spec.duration_ms>=0 and finite(spec.generation),'invalid checkpoint audio channel')
  end
  for _,name in ipairs{'movie','movie_texture'}do
    local spec=saved.media[name]
    if spec then
      assert(type(spec)=='table'and type(spec.file)=='string'and finite(spec.started)
        and finite(spec.duration_ms)and spec.duration_ms>=0,'invalid checkpoint movie')
      assert(spec.position_ms==nil or(finite(spec.position_ms)and spec.position_ms>=0
        and spec.position_ms%1==0),'invalid checkpoint movie position')
    end
  end
  for _,command in ipairs(commands)do
    assert(type(command)=='string'and #command<60000 and
      replay_operations[command:match('^(%S+)')],'invalid checkpoint graphics operation')
  end
end
function M.install(define,state,options,providers,graphics)
  local codec=options.modules('runtime/majiro_codec.lua')
  local progress=options.modules('runtime/majiro_progress.lua')
  local progress_tracker=progress.track(state)
  local graphics_checkpoint=options.modules('runtime/majiro_graphics_checkpoint.lua')
  state.compact_graphics_journal=function()
    if state.pixel_checkpoint then
      state.graphics_journal=graphics_checkpoint.compact(state.graphics_journal,state.pages,true)
    else
      state.graphics_journal=graphics_checkpoint.compact(state.graphics_journal,state.pages)
    end
  end
  -- Compact only after the producer has finished updating the page map.
  state.maybe_compact_graphics_journal=function()
    if state.restoring or state.checking_recipe then return false end
    if not state.graphics_journal_needs_compact and
        #state.graphics_journal<(state.graphics_journal_limit or 20000)then return false end
    state.compact_graphics_journal()
    state.graphics_journal_needs_compact=nil
    state.graphics_journal_limit=#state.graphics_journal+20000
    return true
  end
  -- Installed immediately after the media, console, input and platform
  -- providers; these are their canonical empty-scene defaults.
  local initial={}
  for key,value in pairs(state)do
    if key~='names'and key~='calls'and key~='media_providers'then initial[key]=value end
  end
  options.native_initial_state=codec.clone(initial)
  local store=options.store
  local index=store and store:load_index()or{schema=1,identity=options.source_identity,slots={}}
  state.save_catalog=index.slots
  local function publish(candidate)
    if store then store:commit(candidate);index=store:load_index()else index=candidate end
    state.save_catalog=index.slots
  end
  -- Slot updates replace the profile and one catalog entry. Published
  -- descriptors are read-only, and commit takes its own private snapshot.
  local function with_profile(profile)
    local candidate={}
    for field,value in pairs(index)do candidate[field]=value end
    candidate.profile=profile
    return candidate
  end
  local checkpoint
  local function key(slot)
    assert(type(slot)=='number'and slot%1==0,'save slot must be integral')
    if slot<0 or slot==10001 then return 'quick'end
    if slot>=10000 then
      local head=tonumber(state.registry.quicknum)or 0
      return string.format('history_%d',(head+10011-slot)%8)
    end
    return string.format('slot_%05d',slot)
  end
  local function record(args)
    assert(#args==1)
    return state.save_catalog[key(args[1])]
  end
  define('$get_save_time$',function(vm,args)
    local value=record(args);return value and value.time or ''
  end)
  define('$get_save_info$',function(vm,args)
    local value=record(args);return value and value.info or ''
  end)
  define('$get_current_info$',function(vm,args)
    assert(#args==0);return state.savepoint and state.savepoint.label or ''
  end)
  define('$copy_thumbnail',function(vm,args)
    assert(#args==4)
    local value=record{args[1]}
    if not value then return -1 end
    if not store or not value.thumbnail then return -1 end
    local id=state.next_page;state.next_page=id+1
    local path=store.path(value.thumbnail)
    graphics(vm,string.format('load %d 0 %s',id,path))
    state.pages[id]={width=value.thumbnail_width,height=value.thumbnail_height,depth=32}
    providers['$grp_copy'](vm,{id,0,0,value.thumbnail_width,value.thumbnail_height,args[2],args[3],args[4]})
    providers['$page_release'](vm,{id})
    return 0
  end)
  define(0x9143dc9e,function(vm,args)
    assert(#args==2 or #args==3)
    if state.current_thumbnail then
      providers['$page_release'](vm,{state.current_thumbnail});state.current_thumbnail=nil
    end
    if args[1]==0 and args[2]==0 then return 0 end
    assert(args[1]>0 and args[2]>0 and args[1]<=4096 and args[2]<=4096)
    local source=args[3]or state.frontbuffer
    if not state.pages[source]then vm:fail('thumbnail source page missing')end
    local page=state.pages[source]
    local frozen=providers['$page_create'](vm,{page.width,page.height})
    providers['$grp_copy'](vm,{source,0,0,page.width,page.height,frozen,0,0})
    local result=providers['$page_create'](vm,{args[1],args[2]})
    graphics(vm,string.format('thumbnail %d %d',frozen,result))
    providers['$page_release'](vm,{frozen})
    state.current_thumbnail=result;return 0
  end)
  define(0x89ce8c53,function(vm,args)
    assert(#args==3)
    local id=state.current_thumbnail
    if not id then return -1 end
    local page=state.pages[id]
    providers['$grp_copy'](vm,{id,0,0,page.width,page.height,args[1],args[2],args[3]})
    return 0
  end)
  local excluded={names=true,calls=true,graphics_journal=true,graphics_journal_needs_compact=true,
    save_catalog=true,restoring=true,
    media_providers=true,tiles_actions=true,tiles_analysis=true,checking_recipe=true,save_recipe_stats=true,
    missing_picture_queries=true}
  -- Exactly the replayable mutations recorded by the independent syscall
  -- graphics journal. Transactions and host/platform operations are not data.
  local function resource_recipe(commands,pages)
    if not options.asset then return commands,0 end
    local result,replaced=nil,0
    local resources={}
    for i,command in ipairs(commands)do
      local id=tonumber(command:match('^page_state (%d+)'))
      local page=id and pages[id]
      if page and page.asset then
        local ok,asset=pcall(options.asset,page.asset.name or page.asset.file,page.alpha==true)
        if ok and asset and asset.file and asset.width==page.width and asset.height==page.height then
          if not result then
            result={}
            for j=1,i-1 do result[j]=commands[j]end
          end
          result[#result+1]=string.format('%s %d %d %s',page.depth==8 and'load8'or'load',id,page.alpha and 1 or 0,asset.file)
          command=command:gsub('^page_state ','page_meta ')
          resources[id]=true;replaced=replaced+1
        end
      end
      if result and not resources[tonumber(command:match('^page_pixels (%d+)'))]then
        result[#result+1]=command
      end
    end
    return result or commands,replaced
  end
  local function command_batches(commands,consume)
    local pieces={'batch\n'};local bytes=6
    local function flush()
      if bytes>6 then consume(table.concat(pieces))end
      pieces={'batch\n'};bytes=6
    end
    for _,command in ipairs(commands)do
      local item=#command..'\n'..command
      assert(#item<60000,'graphics command exceeds replay bound')
      if bytes+#item>55000 then flush()end
      pieces[#pieces+1]=item;bytes=bytes+#item
    end
    flush()
  end
  local function send_commands(commands)
    command_batches(commands,function(batch)
      assert(options.graphics(batch)=='OK','checkpoint replay failed')
    end)
  end
  local function graphics_fingerprint()
    local result={};local page,pixel=0,0
    repeat
      local data=assert(options.graphics('checkpoint_export '..page..' '..pixel),'pixel checkpoint provider missing')
      local next_page,next_pixel=data:match('^OK (%d+) (%d+)\n')
      assert(next_page and #data<55032,'pixel checkpoint fingerprint failed')
      next_page,next_pixel=tonumber(next_page),tonumber(next_pixel)
      assert(next_page==0 and next_pixel==0 or next_page>page or
        next_page==page and next_pixel>pixel,'pixel checkpoint cursor did not advance')
      result[#result+1]=store.digest(data)
      assert(#result<=1048576,'pixel checkpoint fingerprint exceeds bound')
      page,pixel=next_page,next_pixel
    until page==0
    return result
  end
  local function export_graphics(visit,saved)
    local operation=saved and'checkpoint_export_saved 'or'checkpoint_export '
    local page,pixel=0,0
    repeat
      local data=assert(options.graphics(operation..page..' '..pixel),'pixel checkpoint provider missing')
      local next_page,next_pixel,offset=data:match('^OK (%d+) (%d+)\n()')
      assert(next_page and #data<55032,'pixel checkpoint export failed: '..data:sub(1,256))
      next_page,next_pixel=tonumber(next_page),tonumber(next_pixel)
      assert(next_page==0 and next_pixel==0 or next_page>page or
        next_page==page and next_pixel>pixel,'pixel checkpoint cursor did not advance')
      while offset<=#data do
        local ending=assert(data:find('\n',offset,true),'pixel checkpoint length missing')
        local length=assert(tonumber(data:sub(offset,ending-1)),'pixel checkpoint length invalid')
        assert(length>0 and length%1==0 and length<55000 and ending+length<=#data,'pixel checkpoint truncated')
        if visit(data:sub(ending+1,ending+length))==false then return false end
        offset=ending+length+1
      end
      page,pixel=next_page,next_pixel
    until page==0
    return true
  end
  local function verify_recipe(commands,recipe,captured,saved)
    if options.graphics('checkpoint_begin')~='OK'then return false end
    state.checking_recipe=true
    local ok,equal=pcall(function()
      assert(options.graphics('reset_pages')=='OK')
      if saved then
        send_commands(recipe)
        return options.graphics('checkpoint_compare_saved')=='OK 1'
      end
      if captured and options.save_recipe_single_replay~=false then
        -- A fresh checkpoint already contains the canonical pixel stream.
        -- Compare its bytes with the candidate while the live pages are staged.
        send_commands(recipe)
        local index=0
        local matches=export_graphics(function(command)
          index=index+1;return command==commands[index]
        end)
        return matches and index==#commands
      end
      send_commands(commands)
      if options.deferred_save_pixels then
        -- Legacy recipes need both replays. Compare native page snapshots
        -- inside this rollback-only transaction, preserving the story point.
        assert(options.graphics('checkpoint_capture')=='OK','recipe capture failed')
        assert(options.graphics('reset_pages')=='OK')
        send_commands(recipe)
        return options.graphics('checkpoint_compare_saved')=='OK 1'
      end
      local expected=graphics_fingerprint()
      assert(options.graphics('reset_pages')=='OK')
      send_commands(recipe)
      local actual=graphics_fingerprint()
      if #expected~=#actual then return false end
      for i,value in ipairs(expected)do if actual[i]~=value then return false end end
      return true
    end)
    local rolled=options.graphics('checkpoint_rollback')
    state.checking_recipe=nil
    assert(rolled=='OK','save reconstruction rollback failed')
    state.dirty=true
    return ok and equal
  end
  local function record_recipe(reconstructed)
    state.save_recipe_stats=state.save_recipe_stats or{reconstructed=0,fallback=0}
    local field=reconstructed and'reconstructed'or'fallback'
    state.save_recipe_stats[field]=state.save_recipe_stats[field]+1
  end
  local function storage_recipe(commands,pages,candidate)
    if not state.pixel_checkpoint or state.restoring then return commands,false end
    local recipe,replaced
    if candidate then recipe,replaced=candidate,1
    else recipe,replaced=resource_recipe(graphics_checkpoint.compact(commands,pages,true),pages)end
    if not candidate and #recipe==#commands and replaced==0 or #recipe>20000 then return commands,false end
    local reconstructed=verify_recipe(commands,recipe,candidate~=nil)
    record_recipe(reconstructed)
    return reconstructed and recipe or commands,reconstructed
  end
  local recipe_cache=setmetatable({},{__mode='k'})
  local recipe_candidates=setmetatable({},{__mode='k'})
  local native_points=setmetatable({},{__mode='k'})
  local function storage_graphics(point)
    local cached=recipe_cache[point]
    if cached then return cached end
    local candidate=recipe_candidates[point]
    local commands=point.graphics
    if native_points[point]then
      -- Verify against the saved pixels directly. Serialize them only if
      -- the journal cannot reconstruct the exact scene.
      if candidate and verify_recipe(nil,candidate,false,true)then
        commands=candidate;record_recipe(true)
      else
        commands={}
        export_graphics(function(command)commands[#commands+1]=command end,true)
        if candidate then record_recipe(false)end
      end
    elseif candidate~=false then commands=storage_recipe(commands,point.state.pages,candidate)end
    recipe_cache[point]=commands
    return commands
  end
  local function snapshot(vm,compacted,defer_pixels,memo)
    local journal_started=options.phase_begin and options.phase_begin()
    local pre_compacted=not compacted and state.maybe_compact_graphics_journal and
      state.maybe_compact_graphics_journal()
    local exported,save_native
    if state.pixel_checkpoint and not state.restoring then
      local commands=pre_compacted and state.graphics_journal or
        graphics_checkpoint.compact(state.graphics_journal,state.pages,true)
      state.graphics_journal=resource_recipe(commands,state.pages)
      state.graphics_journal_needs_compact=nil
      state.graphics_journal_limit=#state.graphics_journal+20000
      save_native=defer_pixels and options.deferred_save_pixels
      if not save_native then
        exported={}
        export_graphics(function(command)exported[#exported+1]=command end)
      end
    elseif not state.pixel_checkpoint and not compacted then
      if not pre_compacted then
        state.graphics_journal=graphics_checkpoint.compact(state.graphics_journal,state.pages)
        state.graphics_journal_needs_compact=nil
        state.graphics_journal_limit=#state.graphics_journal+20000
      end
    end
    if options.phase_end then options.phase_end('journal_us',journal_started)end
    local saved={}
    for field,value in pairs(state)do
      if not excluded[field]and type(value)~='function'then saved[field]=value end
    end
    local packet=codec.clone({schema=1,identity=options.source_identity,clock=options.now(),
      wall_clock=(options.wall_now or options.now)(),
      vm=vm:export_state(),state=saved},memo)
    if options.archive_state then packet.archives=codec.clone(options.archive_state('snapshot'))end
    local movie=packet.state.media.movie_texture or packet.state.media.movie
    if movie then
      local position=options.movie_position and options.movie_position()
      if position~=nil then
        assert(type(position)=='number'and position>=0 and position%1==0,'invalid movie checkpoint position')
        movie.position_ms=position
      end
    end
    if exported or save_native then
      packet.graphics=exported
      -- The live journal keeps accepting commands while this checkpoint can
      -- still be saved. Freeze the candidate used by verification and later saves.
      if #state.graphics_journal<=20000 then
        local candidate={}
        for i,request in ipairs(state.graphics_journal)do candidate[i]=request end
        recipe_candidates[packet]=candidate
      else recipe_candidates[packet]=false end
    else
      packet.graphics={}
      for i,request in ipairs(state.graphics_journal)do packet.graphics[i]=request end
    end
    if save_native then
      assert(options.graphics('checkpoint_capture')=='OK','native save point capture failed')
      native_points[packet]=true
    end
    return packet
  end
  local function capture(vm,args,wants)
    assert(#args<=1)
    -- 0x45125C checks both source enable flags before capturing. UI scripts
    -- call save_point() while save-menu capture is disabled; that call must
    -- not replace the story checkpoint with an in-progress menu.
    if state.settings.save==false or state.settings.save_menu==false then
      if args[1]and state.savepoint then state.savepoint.label=args[1]end
      return 0
    end
    local frame=vm:frame();local row=frame.script.code[frame.index]
    state.savepoint={label=args[1]or(state.savepoint and state.savepoint.label)or'',
      script=frame.script.name,offset=row and row[1]or -1,thread=vm.thread_id,
      source_sha256=frame.script.source_sha256}
    if state.reading_wait then
      state.reading_context={thread=vm.thread_id,depth=#vm.frames}
    end
    if wants then vm:push(0)end
    local started=options.phase_begin and options.phase_begin()
    local memo
    if options.incremental_checkpoint_marks and not state.restoring then
      memo=progress_tracker.snapshot_memo(checkpoint and checkpoint.state.progress)
    end
    local point=snapshot(vm,nil,true,memo)
    if memo then progress_tracker.captured_point(point.state.progress)end
    checkpoint=point
    if options.phase_end then options.phase_end('checkpoint_us',started)end
    return nil,true
  end
  define('$save_point',capture)
  local function graphics_objects(commands,pause)
    local objects={}
    -- Keep useful page boundaries, but collect small pages into at least 4 KiB
    -- of commands. A separate filesystem file/hash descriptor for every tiny
    -- page costs more than the page itself on Android. Large pages retain the
    -- established boundaries and every slot remains independently readable.
    local segment={};local bytes=6
    local function flush()
      command_batches(segment,function(batch)objects[#objects+1]=store:put(batch)end)
      segment={};bytes=6
      if pause and #objects>0 then pause()end
    end
    for _,command in ipairs(commands)do
      local op=command:match('^(%S+)')
      local boundary=op=='create'or op=='load'or op=='load8'or op=='page_state'
      if #segment>0 and(boundary and bytes>=4096 or bytes+#command+16>28000)then flush()end
      segment[#segment+1]=command;bytes=bytes+#command+16
    end
    flush()
    return objects
  end
  local function read_graphics(objects,pause)
    local commands={}
    for _,object in ipairs(objects)do
      local data=store:get(object)
      local batch=data:sub(1,5)=='MJS1\n'and codec.decode(data)or data
      assert(batch:sub(1,6)=='batch\n','invalid graphics checkpoint')
      local offset=7
      while offset<=#batch do
        local ending=assert(batch:find('\n',offset,true))
        local length=assert(tonumber(batch:sub(offset,ending-1)))
        assert(length>0 and length%1==0 and ending+length<=#batch,'truncated graphics command')
        commands[#commands+1]=batch:sub(ending+1,ending+length)
        offset=ending+length+1
      end
      if pause then pause()end
    end
    return commands
  end
  local function profile(vm,changes)
    local tokens={}
    if not changes or changes.all or changes.persistent_globals or changes.preference_tokens then
      for at,binding in pairs(state.preference_bindings)do
        local value=vm.globals[0][binding.hash]
        if type(value)=='number'or type(value)=='string'then tokens[at]=value end
      end
      if changes then changes.preference_tokens=true end
    end
    if changes then return {registry=state.registry,settings=state.settings,
      progress=state.progress,preference_tokens=tokens,persistent_globals=vm.globals[0]}end
    return {registry=codec.clone(state.registry),settings=codec.clone(state.settings),
      progress=codec.clone(state.progress),preference_tokens=tokens,
      persistent_globals=codec.clone(vm.globals[0])}
  end
  local function storage_packet(point,system_profile)
    local data=codec.clone{schema=point.schema,identity=point.identity,clock=point.clock,
      wall_clock=point.wall_clock,vm=point.vm,state=point.state,archives=point.archives}
    -- Native story slots and system data have different owners. Restore always
    -- reinstalls the current registry and persistent globals, so their obsolete
    -- per-slot copies are never consumed. Replace only these graph edges: a
    -- local/frame alias to an old array still keeps its complete saved value.
    data.state.registry={};data.vm.globals[0]={}
    local saved=data.state.progress
    local current=system_profile and system_profile.progress
    -- Remove only marks already present in the atomically published system
    -- profile. Keep unknown fields and slot-only legacy marks; restore merges
    -- the current system marks after installing the slot, as before.
    for _,field in ipairs{'pictures','native_pictures','read','lines','scripts'}do
      local marks=current and current[field]
      if type(marks)=='table'and type(saved[field])=='table'then
        for name in pairs(saved[field])do if marks[name]~=nil then saved[field][name]=nil end end
      end
    end
    data.state.progress=progress.pack(saved);data.progress_format=1
    data.state.missing_picture_queries=nil
    return data
  end
  local function save(vm,args)
    assert(#args==1)
    if not checkpoint then vm:fail('no source save point is available')end
    if not store then vm:fail('persistent save storage is unavailable')end
    local slot=key(args[1])
    local system_profile=profile(vm)
    local data=storage_packet(checkpoint,system_profile)
    local object=store:put(codec.encode(data))
    local graphic_objects=graphics_objects(storage_graphics(checkpoint))
    local thumbnail_page=state.current_thumbnail
    local page=thumbnail_page and state.pages[thumbnail_page]
    local thumbnail
    if page then
      thumbnail='thumb_'..store:object_key(object)..'.png'
      if not store.exists(thumbnail)then
        graphics(vm,'png '..thumbnail_page..' '..store.path(thumbnail))
      end
    end
    local old=index.slots[slot]
    local time=options.wall_time and options.wall_time()or os.date('%Y/%m/%d %H:%M:%S')
    local candidate=with_profile(system_profile)
    candidate.slots={}
    for name,record in pairs(index.slots)do candidate.slots[name]=record end
    candidate.slots[slot]={time=time,info=checkpoint.state.savepoint.label,snapshot=object,
      storage_format=4,
      graphics=graphic_objects,thumbnail=thumbnail,
      thumbnail_width=page and page.width,thumbnail_height=page and page.height}
    publish(candidate);store:collect(old,index)
    progress_tracker.reset();state.last_saved_slot=slot
    if options.pc_save_slot then options.pc_save_slot(vm,checkpoint,state.progress,args[1])end
    return 0
  end
  define('$do_save',save)
  local function install_state(saved)
    -- Keep tables captured by installed provider closures (console, settings,
    -- input, media) alive while restoring their data and shared references.
    local memo={[saved]=state}
    for _,name in ipairs{'console','settings','input','media'}do
      if saved[name]and state[name]then memo[saved[name]]=state[name]end
    end
    local filled={}
    local function fill(value)
      if type(value)~='table'then return value end
      local target=memo[value]
      if filled[value]then return target end
      if not target then target={};memo[value]=target end
      filled[value]=true
      for k,v in pairs(target)do
        if type(v)~='function'and not(target==state and excluded[k])then target[k]=nil end
      end
      for k,v in pairs(value)do target[fill(k)]=fill(v)end
      return target
    end
    return fill(saved),memo,fill
  end
  local function replay_movie(spec,clock,position)
    local request={}
    for name,value in pairs(spec)do request[name]=value end
    local from=spec.range_from or 0
    local ending=(spec.range_to and spec.range_to>=0)and spec.range_to or spec.duration_ms
    position=position or spec.position_ms
    if position==nil then
      local elapsed=math.max(0,(spec.paused_at or clock)-spec.started)
      if spec.repeat_play and ending>from then elapsed=elapsed%(ending-from)end
      position=from+elapsed
    end
    if not spec.repeat_play and ending>from and position>=ending then return false end
    request.resume_position_ms=math.max(from,position)
    if spec.texture then request.page_hint=spec.page end
    local action=spec.texture and'texture_play'or spec.range_to and'play_fromto'or
      spec.repeat_play and'play_repeat'or'play'
    local value=options.movie(action,request)
    assert(value~=false and value~=0,'movie restart rejected')
    return true
  end
  local function restore(vm,packet,commands,validated,transaction,persistent,compacted)
    if not compacted then commands=graphics_checkpoint.compact(commands,packet.state.pages)end
    local saved_registry=state.registry;local saved_progress=state.progress
    local saved_persistent=vm.globals[0]
    local saved_preferences={}
    for _,binding in pairs(state.preference_bindings)do
      saved_preferences[binding.hash]=vm.globals[0][binding.hash]
    end
    local saved_settings={}
    for _,field in ipairs{'musicvolume','soundvolume','voicevolume','mojispeed','autospeed',
      'effectspeed','font_name','font_proportional','fullscreen','font_quality',
      'voice_setup_levels','voice_musicdown','voice_musicdown_vol','talk_male','talk_female',
      'nanido','game_speed'}do saved_settings[field]=codec.clone(state.settings[field])end
    local generation=state.media.generation
    for _,spec in pairs(state.media.channels)do
      transaction.stopped[#transaction.stopped+1]=spec
      assert(options.audio('stop',spec)~=false,'audio cleanup rejected during load')
    end
    if validated and options.movie and not transaction.movie then
      local previous=state.media.movie_texture or state.media.movie
      if previous then
        transaction.movie=previous
        -- Staged pages already own their new IDs. The old transport may
        -- forget its page, but must never release that ID in the new scene.
        assert(options.movie('checkpoint_detach',previous)~=false,'movie cleanup rejected during load')
      end
    end
    local _,memo,fill=install_state(packet.state)
    state.time_control=state.time_control or{scale=1,anchor=0,offset=0}
    local restored_vm=fill(packet.vm)
    local audio_generations={}
    state.media.generation=math.max(generation,state.media.generation)
    for channel,spec in pairs(state.media.channels)do
      state.media.generation=state.media.generation+1
      audio_generations[channel]={before=spec.generation,after=state.media.generation}
      spec.generation=state.media.generation
    end
    local movie=state.media.movie_texture or state.media.movie
    local movie_generation
    if movie then
      state.media.generation=state.media.generation+1
      movie_generation={before=movie.generation,after=state.media.generation}
      movie.generation=state.media.generation
    end
    -- Audio waits also live inside suspended event-return continuations.
    -- Rebind only waits that owned the saved transport; already-stale waits
    -- must remain stale instead of acquiring an unrelated restored stream.
    local visited={}
    local function rebind_audio(value)
      if type(value)~='table'or visited[value]then return end
      visited[value]=true
      local owner=value.kind=='audio'and audio_generations[value.channel]
      if value.kind=='movie'then owner=movie_generation end
      if owner and value.generation==owner.before then value.generation=owner.after end
      for _,child in pairs(value)do rebind_audio(child)end
    end
    if next(audio_generations)~=nil or movie_generation then rebind_audio(restored_vm)end
    -- Reinstall state entries which are process-wide rather than per-slot.
    state.registry=saved_registry;state.save_catalog=index.slots
    for name,value in pairs(saved_settings)do state.settings[name]=value end
    for name,value in pairs(saved_progress.pictures or{})do state.progress.pictures[name]=value end
    state.progress.native_pictures=state.progress.native_pictures or{}
    for hash,value in pairs(saved_progress.native_pictures or{})do state.progress.native_pictures[hash]=value end
    for position,value in pairs(saved_progress.read or{})do state.progress.read[position]=value end
    state.progress.lines=state.progress.lines or{}
    for position,value in pairs(saved_progress.lines or{})do state.progress.lines[position]=value end
    state.progress.scripts=state.progress.scripts or{}
    for name,value in pairs(saved_progress.scripts or{})do state.progress.scripts[name]=value end
    state.graphics_journal=commands
    state.graphics_journal_needs_compact=nil
    state.graphics_journal_limit=#commands+20000
    if validated then
      -- Consume the exact private script copies which passed staging. Do not
      -- reload a resource after the live state/graphics have been committed.
      local loader=vm.loader
      vm.loader=function(name)
        local script=validated.scripts[name]or(validated.script_aliases or{})[name]
        assert(script,'validated native script unavailable: '..name)
        return script
      end
      local ok,why=pcall(vm.import_state,vm,restored_vm)
      vm.loader=loader
      if not ok then error(why,0)end
      vm.hooks={};vm.modal_dialog=nil;vm.external_checker=nil
    else vm:import_state(restored_vm)end
    vm.globals[0]=persistent or saved_persistent
    if not persistent then
      for hash,value in pairs(saved_preferences)do vm.globals[0][hash]=value end
    end
    assert(options.set_clock,'checkpoint clock restore is unavailable')
    transaction.clock_changed=true;options.set_clock(packet.wall_clock or packet.clock)
    state.present_completed=state.present_requested
    state.input.buttons=0;state.input.held_buttons=0;state.input.pressed={};state.input.down={}
    state.input.cursor_override=nil
    for _,spec in pairs(state.media.channels)do
      local at=spec.paused_at or(packet.wall_clock or packet.clock)
      if spec.loop or at-spec.started<spec.duration_ms then
        transaction.restarted[#transaction.restarted+1]=spec
        if state.media.replay then state.media.replay(vm,spec)else options.audio('play',spec)end
      end
    end
    if movie then
      assert(options.movie,'checkpoint movie provider unavailable')
      transaction.new_movie=movie
      if not replay_movie(movie,packet.wall_clock or packet.clock)then
        state.media.movie=nil;state.media.movie_texture=nil
      end
    end
    state.dirty=true;state.load_generation=(state.load_generation or 0)+1
    if options.release_chapter_sheets then options.release_chapter_sheets(vm)end
    state.persist_changed()
    -- The saved frames replace the caller; a value must not enter their stack.
    checkpoint=snapshot(vm,compacted)
    return nil,true
  end
  local function undo_tables(...)
    -- Snapshot entries, retaining every original table identity and function.
    -- Codec clones would lose provider closures and aliases shared with frames.
    local tables={}
    local function remember(value)
      if type(value)~='table'or tables[value]then return end
      local entries={};tables[value]=entries
      for key,child in pairs(value)do
        entries[key]=child;remember(key);remember(child)
      end
    end
    for i=1,select('#',...)do remember(select(i,...))end
    return function()
      for target,entries in pairs(tables)do
        for key in pairs(target)do target[key]=nil end
        for key,value in pairs(entries)do target[key]=value end
      end
    end
  end
  local function rebuild_native(vm,rebuild,transaction)
    for _,request in ipairs(rebuild.audio)do
      local pending={id=request.channel,file='',generation=state.media.generation+1}
      transaction.restarted[#transaction.restarted+1]=pending
      providers['$'..request.channel..'_vol'](vm,{request.gain})
      if request.second~=''then providers['$ext'..request.channel](vm,{request.first,request.second})
      else providers['$'..request.channel](vm,{request.first,request.loop})end
    end
    local event=state.events.HOT_RESET
    assert(event and #event>0,'native scene reconstruction callback is unavailable')
    local calls={}
    for _,hook in ipairs(event)do
      local script=vm:load(hook.script)
      assert(script.positions[hook.offset],'native scene reconstruction callback source missing')
      calls[#calls+1]={script=script.name,offset=hook.offset,args={rebuild.text_first_render,'',1}}
    end
    local completed=false
    local depth=#vm.frames
    vm:resume{kind='sequence',calls=calls,done=function()completed=true end}
    local began=(options.wall_now or options.now)()
    for _=1,200000 do
      if completed then break end
      if vm.waiting and vm.waiting.kind=='yield'then vm:run(1)
      elseif vm.waiting then
        assert(options.native_rebuild_step,'native scene scheduler unavailable')
        if vm.waiting.kind=='present'then
          assert(options.native_present,'native scene presentation unavailable')
          options.native_present()
        end
        options.native_rebuild_step(vm)
        if vm.waiting then
          local deadline=vm:next_deadline()
          assert(deadline and deadline-began<=30000,
            'native scene requires unavailable interactive state: '..tostring(vm.waiting.kind)..
            ' deadline='..tostring(deadline)..' began='..tostring(began))
          options.set_clock(math.max((options.wall_now or options.now)()+1,deadline))
          options.native_rebuild_step(vm)
        end
      else vm:run(1)end
      assert(vm.status~='blocked'and vm.status~='finished','native scene reconstruction stopped')
    end
    assert(completed and #vm.frames==depth,'native scene reconstruction budget exhausted')
  end
  local function staged_restore(vm,packet,commands,persistent,native_rebuild,attempt)
    assert(not vm.modal_dialog and not vm.external_checker,'load owner request is pending')
    assert(options.set_clock,'checkpoint clock restore is unavailable')
    -- Slot, external and native callers all pass freshly decoded packets.
    -- Keep the separate staging VM copy below: import rewrites frame fields.
    if packet.progress_format==1 then
      packet.state.progress=progress.unpack(packet.state.progress)
      packet.progress_format=nil
    end
    M.validate_checkpoint(packet,commands)
    local compacted=graphics_checkpoint.compact(commands,packet.state.pages)
    -- Stage private script copies so the live loader cannot change or fail
    -- between validation and committing the graphics/state transaction.
    local script_aliases={}
    local vm_module=options.modules('runtime/majiro_vm.lua')
    local staging=vm_module.new{
      loader=function(name)
        local script=vm_module.stage_script(vm.loader(name),codec)
        script_aliases[name]=script
        return script
      end,
      opcodes=vm.opcodes,syscall=vm.syscall,numeric_profile=vm.numeric_profile,
      array_3d_legacy_stride=vm.array_3d_legacy_stride,
      string_ops=vm.string_ops,text_ops=vm.text_ops,case_string_relations=vm.case_string_relations}
    local undo=undo_tables(state,vm)
    local previous_checkpoint=checkpoint
    local previous_clock=(options.wall_now or options.now)()
    local transaction={stopped={},restarted={}}
    local begun=false
    -- A slot may return the normal load-failed result only before side effects
    -- or after every owner has restored its previous state.
    if attempt then attempt.recoverable=false;attempt.stage='resources' end
    local ok,problem=pcall(function()
      if packet.archives~=nil then
        assert(options.archive_state,'checkpoint resource-state provider unavailable')
        assert(options.archive_state('validate',packet.archives)==0,'checkpoint archive validation failed')
        transaction.archives=codec.clone(options.archive_state('snapshot'))
        assert(options.archive_state('restore',packet.archives)==0,'checkpoint archive restore failed')
      end
      if options.picture_key then
        transaction.picture_key=state.picture_key
        transaction.key_changed=true
        options.picture_key(packet.state.picture_key)
      end
      if attempt then attempt.stage='vm' end
      staging:import_state(codec.clone(packet.vm))
      -- Only the checked scripts are used at commit. Let the temporary frames
      -- and globals be collected before replay allocates the new scene.
      local validated={scripts=staging.scripts,script_aliases=script_aliases}
      staging=nil
      if attempt then attempt.stage='replay' end
      local previous=state.media.movie_texture or state.media.movie
      if previous and options.movie then
        transaction.movie=previous
        transaction.movie_position=options.movie_position and options.movie_position()
        assert(options.movie('checkpoint_detach',previous)~=false,'movie cleanup rejected during load')
      end
      assert(options.graphics('checkpoint_begin')=='OK','load requires transactional graphics staging')
      begun=true;state.restoring=true
      if previous_checkpoint and native_points[previous_checkpoint]then
        assert(options.graphics('checkpoint_drop_saved')=='OK','native save point reset failed')
      end
      assert(options.graphics('reset_pages')=='OK','load graphics staging reset failed')
      command_batches(commands,function(batch)
        assert(options.graphics(batch)=='OK','load graphics staging failed')
      end)
      if attempt then attempt.stage='restore' end
      restore(vm,packet,compacted,validated,transaction,persistent,true)
      if native_rebuild then
        rebuild_native(vm,native_rebuild,transaction)
        state.pixel_checkpoint=true
        local restoring=state.restoring;state.restoring=false
        checkpoint=snapshot(vm,nil,true);state.restoring=restoring
      end
      if attempt then attempt.stage='commit' end
      -- Commit only after every fallible state/VM/clock/media operation.
      assert(options.graphics('checkpoint_commit')=='OK','load graphics commit failed')
      begun=false;state.restoring=false
    end)
    if not ok then
      local failures={}
      local function recover(label,action)
        local success,why=pcall(action)
        if not success then failures[#failures+1]=label..': '..tostring(why)end
      end
      if transaction.new_movie then
        recover('new movie cleanup',function()
          assert(options.movie('checkpoint_detach',transaction.new_movie)~=false,'rejected')
        end)
      end
      if transaction.archives then
        recover('archive rollback',function()
          assert(options.archive_state('restore',transaction.archives)==0,'rejected')
        end)
      end
      if transaction.key_changed then
        recover('picture key rollback',function()options.picture_key(transaction.picture_key)end)
      end
      for _,spec in ipairs(transaction.restarted)do
        recover('new audio cleanup',function()
          assert(options.audio('stop',spec)~=false,'rejected')
        end)
      end
      undo();checkpoint=previous_checkpoint
      if transaction.clock_changed then
        recover('clock rollback',function()options.set_clock(previous_clock)end)
      end
      for _,spec in ipairs(transaction.stopped)do
        recover('audio rollback',function()
          local copy={};for key,value in pairs(spec)do copy[key]=value end
          if state.media.replay then state.media.replay(vm,copy)
          else assert(options.audio('play',copy)~=false,'rejected')end
        end)
      end
      if transaction.movie then
        recover('movie rollback',function()
          replay_movie(transaction.movie,previous_clock,transaction.movie_position)
        end)
      end
      -- Media recovery can write pixels. Restore the old page map last.
      if begun then recover('graphics rollback',function()
        assert(options.graphics('checkpoint_rollback')=='OK','rejected')
      end)end
      undo();checkpoint=previous_checkpoint
      if attempt then attempt.recoverable=#failures==0 end
      if #failures>0 then problem=tostring(problem)..'; rollback failed: '..table.concat(failures,'; ')end
      error(problem,0)
    end
    return nil,true
  end
  define('$do_load',function(vm,args)
    local saved=record(args)
    if not saved then return -1 end
    if not store then vm:fail('persistent load storage is unavailable')end
    local attempt={stage='snapshot',recoverable=true}
    local ok,value,deferred=pcall(function()
      local packet=codec.decode(store:get(saved.snapshot))
      assert(packet.schema==1 and store:accepts_identity(packet.identity),'save source identity changed')
      attempt.stage='graphics'
      local commands=read_graphics(saved.graphics)
      attempt.stage='validate'
      return staged_restore(vm,packet,commands,nil,nil,attempt)
    end)
    if ok then return value,deferred end
    if not options.on_slot_load_error or not attempt.recoverable then error(value,0) end
    pcall(options.on_slot_load_error,args[1],attempt.stage,value)
    return -1
  end)
  local function external(vm,action,data)
    if not options.external_save then vm:fail('external save document provider unavailable')end
    local result=options.external_save(action,data or'')
    assert(type(result)=='string','external save document result missing')
    if result=='CANCEL'then return nil end
    if action=='save'then assert(result=='OK','external save publication failed');return true end
    assert(result:sub(1,3)=='OK\n','external load read failed')
    return result:sub(4)
  end
  define('$do_extsave',function(vm,args)
    assert(#args==0,'external save signature')
    if not checkpoint then vm:fail('no source save point is available')end
    local packet={}
    for field,value in pairs(checkpoint)do
      if field~='graphics'then packet[field]=value end
    end
    local encoded=codec.encode{format='MajiroPlayerExternalSave',schema=2,
      identity=options.source_identity,packet=packet,graphics=storage_graphics(checkpoint)}
    return external(vm,'save',encoded)and 0 or -1
  end)
  define('$do_extload',function(vm,args)
    assert(#args==0,'external load signature')
    local encoded=external(vm,'load')
    if not encoded then return -1 end
    local exported=codec.decode(encoded)
    assert(exported.format=='MajiroPlayerExternalSave'and(exported.schema==1 or exported.schema==2),
      'external document is not a supported portable player save; native Windows import is separate')
    assert(exported.packet.identity==exported.identity and(exported.identity==options.source_identity
      or(options.compatible_save_identity and options.compatible_save_identity(exported.identity))),
      'external save script identity changed')
    local packet,commands=exported.packet,exported.graphics
    assert(packet.schema==1 and type(packet.state)=='table'and type(packet.state.pages)=='table'
      and type(packet.vm)=='table'and type(commands)=='table','invalid external checkpoint structure')
    assert(type(packet.clock)=='number'and type(packet.wall_clock or packet.clock)=='number',
      'external save clock missing')
    for _,command in ipairs(commands)do
      assert(type(command)=='string'and #command<60000,'invalid external graphics command')
      local op=command:match('^(%S+)')
      assert(op and op~='png'and op~='present'and op~='fontfile'and op~='font_dialog'
        and not op:match('^save_'),'external checkpoint contains a side effect')
      assert(not command:find('save://',1,true)and not command:find('..',1,true),
        'external checkpoint references an unsafe path')
    end
    packet.identity=options.source_identity
    return staged_restore(vm,packet,commands)
  end)
  define('$set_save_info',function(vm,args)
    assert(#args==2 and type(args[2])=='string')
    local candidate=codec.clone(index)
    local saved=candidate.slots[key(args[1])]
    if not saved then return -1 end
    saved.info=args[2];publish(candidate);return 0
  end)
  define('$delete_save',function(vm,args)
    assert(#args==1 and store)
    local slot=key(args[1]);local old=index.slots[slot]
    local candidate=codec.clone(index)
    candidate.slots[slot]=nil;publish(candidate);store:collect(old,index);return 0
  end)
  define('$copy_save',function(vm,args)
    assert(#args==2 and store)
    local source=index.slots[key(args[1])]
    if not source then return -1 end
    local target=key(args[2]);local old=index.slots[target]
    local candidate=codec.clone(index)
    candidate.slots[target]=codec.clone(source)
    publish(candidate);store:collect(old,index);return 0
  end)
  local native_importer
  local native_plans=setmetatable({},{__mode='k'})
  local upgrade_worker,upgrade_done,upgrade_error
  local upgraded_slots,retained_pixels=0,0
  local function upgrade()
    -- Rewrite only the selected identity. Every slot is published atomically
    -- after byte verification; GC retains old objects until that publication.
    if index.profile and not index.profile_objects then publish(codec.clone(index));coroutine.yield()end
    local names={};for name in pairs(index.slots)do names[#names+1]=name end
    table.sort(names)
    for _,name in ipairs(names)do
      local old=index.slots[name]
      if old and old.storage_format~=4 then
        -- Freeze only a slot that actually needs migration before yielding.
        old=codec.clone(old)
        local packet=codec.decode(store:get(old.snapshot))
        assert(packet.schema==1 and store:accepts_identity(packet.identity),'migration identity mismatch')
        assert(type(packet.state)=='table'and type(packet.state.pages)=='table','migration state is invalid')
        local commands=read_graphics(old.graphics,coroutine.yield)
        local optimized=commands
        if old.storage_format~=3 then
          local reconstructed
          optimized,reconstructed=storage_recipe(commands,packet.state.pages)
          if not reconstructed then retained_pixels=retained_pixels+1 end
        end
        local next_slot=codec.clone(old)
        next_slot.graphics=graphics_objects(optimized,coroutine.yield)
        -- Decode packed progress before projection. The original packet stays
        -- intact until the replacement objects and index have been verified.
        if packet.progress_format==1 then
          packet.state.progress=progress.unpack(packet.state.progress)
          packet.progress_format=nil
        end
        packet=storage_packet(packet,index.profile)
        local data=codec.encode(packet);next_slot.snapshot=store:put(data)
        assert(store:get(next_slot.snapshot)==data,'migration snapshot verification failed')
        next_slot.storage_format=4
        if codec.encode(index.slots[name])==codec.encode(old)then
          local candidate=codec.clone(index);candidate.slots[name]=next_slot;publish(candidate)
          upgraded_slots=upgraded_slots+1
        end
        coroutine.yield()
      end
    end
    upgrade_done=true
  end
  return {key=key,capture=capture,
    maintenance_step=function()
      if not store or upgrade_done or upgrade_error then return end
      if store.maintenance and store.maintenance.phase~='ready'then return end
      upgrade_worker=upgrade_worker or coroutine.create(upgrade)
      local ok,why=coroutine.resume(upgrade_worker)
      if not ok then upgrade_error=tostring(why)end
    end,
    external_index_deleted=function()
      assert(store and store.external_index_deleted,'external save deletion store is unavailable')
      if checkpoint and native_points[checkpoint]then
        assert(options.graphics('checkpoint_drop_saved')=='OK','native save point reset failed')
      end
      index=store:external_index_deleted();state.save_catalog=index.slots;checkpoint=nil
      progress_tracker.forget_point()
    end,
    plan_profile=function(vm,persistent)
      assert(store and store.plan_commit,'profile capacity store is unavailable')
      local candidate=with_profile(profile({globals={[0]=persistent}}))
      return store:plan_commit(candidate)
    end,
    plan_native_import=function(vm,native,manifest,system_native,readmarks_native)
      native_importer=native_importer or options.modules('runtime/majiro_native_import.lua').new(options)
      local plan=native_importer.plan(native,manifest,snapshot(vm),vm,system_native,readmarks_native)
      native_plans[plan]=codec.encode(plan)
      return plan
    end,
    import_native=function(vm,plan)
      assert(type(plan)=='table'and plan.schema==1 and plan.identity_verified==true,
        'native import requires a complete verified plan')
      local sealed=assert(native_plans[plan],'native import plan was not prepared by this save provider')
      assert(codec.encode(plan)==sealed,'native import plan changed after verification')
      plan=codec.decode(sealed)
      assert(plan.packet.identity==options.source_identity,'native import plan source changed')
      local saved_persistent=codec.clone(plan.persistent_globals)
      staged_restore(vm,plan.packet,plan.commands,saved_persistent,plan.native_rebuild)
      return 0
    end,
    flush=function(vm)
      if not store or not state.persist_dirty then return end
      local changes=progress_tracker.pending()
      -- Unclassified callers (native import, host profile restore) deliberately
      -- retain the conservative full snapshot path.
      if next(changes)==nil then changes.all=true end
      if store.commit_profile then
        index.profile=store:commit_profile(profile(vm,changes),changes)
        index.profile_objects=store.loaded_index.profile_objects
        index.profile_progress_format=store.loaded_index.profile_progress_format
        progress_tracker.reset();return
      end
      publish(with_profile(profile(vm)));progress_tracker.reset()
    end,
    stats=function()return {checkpoint=checkpoint~=nil,journal=#state.graphics_journal,
      upgrade_done=upgrade_done==true,upgrade_error=upgrade_error,
      upgraded_slots=upgraded_slots,retained_pixels=retained_pixels}end}
end
return M
