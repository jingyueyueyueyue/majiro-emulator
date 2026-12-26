-- Shared Majiro VM inside the Android SDL owner thread.
-- Every host callback performs the requested operation or raises an error.
-- Android's fragmented address space can reject a second nearby 64 KiB JIT
-- area. That failure flushes every compiled trace and repeats each frame.
-- Reserve one bounded 8 MiB area before loading runtime modules; committed
-- machine code still grows on demand, with normal write/execute protection.
local jit_options_available,jit_options=pcall(require,'jit.opt')
if jit_options_available then
  jit_options.start('maxtrace=4096','maxmcode=8192','sizemcode=8192')
end
local module_chunks={}
local module_values={}
local cache_modules=not os.getenv or os.getenv('MAJIRO_MODULE_CACHE')~='0'
local function pack(...)return{n=select('#',...),...}end
local function module(path)
  local cached=module_values[path]
  if cached then return unpack(cached,1,cached.n)end
  local chunk=module_chunks[path]
  if not chunk then
    chunk=assert(loadstring(HOST.asset_text(path),path));module_chunks[path]=chunk
  end
  if cache_modules then
    cached=pack(chunk());module_values[path]=cached
    return unpack(cached,1,cached.n)
  end
  return chunk()
end
local function startup_phase(name)
  if HOST.startup_phase then HOST.startup_phase(name)end
end
local mode=HOST.text_mode and HOST.text_mode()or'original'
local patch_config={raw_metadata='',text_adapter={kind='',path=''}}
if mode=='local'then
  patch_config=module('runtime/majiro_json.lua').decode(assert(HOST.patch_configuration(),'patch manifest configuration missing'))
  -- An explicitly empty directory tells GameBridge to reject all loose
  -- image overrides. Avoid hashing filenames and probing JNI in that case.
  if HOST.set_image_patches then HOST.set_image_patches(patch_config.image_directory~='')end
end
local resources=module('runtime/majiro_text_resources.lua').new(mode,patch_config,HOST,module)
startup_phase('patch')
local raw_patch,text_patch=resources.raw,resources.text
PLAYER_PATCH_METADATA=resources.raw_data
PLAYER_DECODE_PATCH=raw_patch and raw_patch.decode or nil
PLAYER_VERIFY_TEXT_RESOURCE=resources.verify
resources.preflight()
startup_phase('preflight')
local configuration=module('runtime/player_configuration.lua').make()
local translation_wait_ms=1500
local configured_wait=configuration.environment.MAJIRO_TRANSLATION_WAIT_MS
if configured_wait=='legacy'then translation_wait_ms=15000
elseif configured_wait~=nil then
  translation_wait_ms=assert(tonumber(configured_wait),'invalid MAJIRO_TRANSLATION_WAIT_MS')
  translation_wait_ms=math.max(0,math.min(15000,math.floor(translation_wait_ms)))
end
-- The host selects the resident GPU backend when supported and falls back to
-- CPU composition; MAJIRO_RENDER_BACKEND remains an explicit override.
if HOST.render_backend then HOST.render_backend(configuration.environment.MAJIRO_RENDER_BACKEND or'auto')end
startup_phase('configuration')
local opcodes=module('scripts/opcodes.lua')
local names=module('scripts/syscall_names.lua')
local identity=resources.identity(configuration.identity)
local vm_encoding=patch_config.vm_encoding or'cp932'
HOST.set_text_identity(identity,vm_encoding)
local clock=0
-- The host clock is monotonic wall time, independent of Majiro's cached and
-- scaled game timer. Older hosts retain the CPU-time budget as a fallback.
local budget_clock=HOST.monotonic_seconds or os.clock
local tick_phases
local phase_name,phase_started
local function phase(name)
  if not tick_phases then return end
  local now=budget_clock()
  if phase_name then tick_phases[phase_name]=(tick_phases[phase_name]or 0)+(now-phase_started)*1000000 end
  phase_name,phase_started=name,now
end
function PLAYER_PHASE_TIMING(active)tick_phases=active and{}or nil;phase_name=nil end
function PLAYER_TICK_PHASES()return tick_phases end
local tick_budget_seconds=0.010
local tick_hard_budget_seconds=0.032
local last_flush,profile_error
local profile_flush_interval=30000
local section_cache_limit=12
local last_font_quality
local submitted_frames=0
local system
local pending_presents={}
local function complete_presents()
  if not HOST.present_receipt then return end
  local completed=HOST.present_receipt()
  while pending_presents[1]and pending_presents[1].sequence<=completed do
    local receipt=table.remove(pending_presents,1)
    system.presented(receipt.generation)
  end
end
local function record_present(generation)
  if HOST.present_receipt then
    pending_presents[#pending_presents+1]={sequence=submitted_frames,generation=generation}
  else system.presented(generation)end
end
local last_present_reply
local last_invalidation_state
local vm
local online
local codec=module('runtime/majiro_codec.lua')
local store=module('runtime/majiro_store.lua').new(codec,HOST.storage,identity,{},{partition_foreign=true,
  progress_codec=module('runtime/majiro_progress.lua'),
  chunk_dedup=configuration.environment.MAJIRO_SAVE_CHUNK_DEDUP~='0',
  index_dedup=configuration.environment.MAJIRO_SAVE_INDEX_DEDUP~='0'})
store.path=function(name)return 'save://'..name end
local compatibility_module=module('runtime/majiro_save_compatibility.lua')
compatibility_module.log=function(message)
  if HOST.debug_output then HOST.debug_output(message,'',0)end
end
local compatibility=compatibility_module.new(store,HOST.storage,module('runtime/majiro_json.lua'),
  resources,function(packet,commands)
    module('runtime/majiro_save.lua').validate_checkpoint(packet,commands)
    local staging=module('runtime/majiro_vm.lua').new{
      opcodes=opcodes,loader=function(name)return resources.apply(HOST.script(name))end,
      syscall=function()error('legacy validation cannot execute a syscall')end,
      numeric_profile=configuration.numeric_profile,
      array_3d_legacy_stride=configuration.array_3d_legacy_stride}
    staging:import_state(codec.clone(packet.vm))
  end)
local recovery=compatibility.recover()
startup_phase('save_recovery')
if HOST.debug_output and(recovery.recovered>0 or recovery.rejected>0 or recovery.conflicts>0)then
  HOST.debug_output('save recovery: '..module('runtime/majiro_json.lua').encode(recovery),'',0)
end
local persisted=store:load_profile()or{}
local save_maintenance=module('runtime/majiro_store_gc.lua').new(store,HOST.storage,function(message)
  if HOST.debug_output then HOST.debug_output(message,'',0)end
end)
store.maintenance=save_maintenance
if store.foreign_identity and HOST.debug_output then
  HOST.debug_output('Previous script-set save index preserved; using separate current index','',0)
end
local options={
  stats_enabled=false,
  names=names,width=configuration.width,height=configuration.height,
  minmax_arguments=configuration.minmax_arguments,
  string_case=configuration.string_case,
  string_search_case_sensitive=configuration.string_search_case_sensitive,
  integer_parse=configuration.integer_parse,empty_search_absent=configuration.empty_search_absent,
  ultra_disable_returns_previous=configuration.ultra_disable_returns_previous,
  ultra_fast_mode_available=configuration.ultra_fast_mode_available,
  text_controls=configuration.text_controls,
  voice_controls=configuration.voice_controls,
  screen_controls=configuration.screen_controls,
  platform_controls=configuration.platform_controls,
  external_controls=configuration.external_controls,
  event_controls=configuration.event_controls,
  audio_controls=configuration.audio_controls,
  license=HOST.license,
  platform=HOST.platform,
  graphics_controls=configuration.graphics_controls,pixel_checkpoint=true,
  dialog_controls=configuration.dialog_controls,
  config_files=configuration.config_files,config_lines=configuration.config_lines,
  environment=configuration.environment,resource_names=configuration.resource_names,
  image_metadata=configuration.image_metadata,movies=configuration.movies,
  modules=module,now=function()return clock end,
  asset=HOST.image_asset,media_asset=HOST.media_asset,
  graphics=HOST.graphics,graphics_typed=HOST.graphics_typed,audio=HOST.audio,movie=HOST.movie,dialog=HOST.dialog,
  psp_movie=HOST.psp_movie,psp_dialog=HOST.dialog,
  psp_display=HOST.psp_display,
  psp_vtimer=HOST.psp_vtimer,
  psp_data=HOST.psp_data,
  psp_raster=HOST.psp_raster,
  psp_trig=HOST.psp_trig,
  movie_position=HOST.movie_position,
  picture_key=HOST.picture_key,
  debug_output=HOST.debug_output,load_font=HOST.load_font,
  wallpaper=HOST.wallpaper,change_cursor=HOST.change_cursor,
  resize_window=HOST.resize_window,
  font_filter=HOST.font_filter,
  cp932=HOST.cp932,font_dialog=HOST.font_dialog,
  decode_bytes=HOST.decode_bytes,service=HOST.service,
  native_decode_bytes=HOST.decode_bytes,native_cp932=HOST.cp932,
  screen_mode=HOST.screen_mode,source_identity=identity,
  compatible_save_identity=compatibility.accepts,
  screen_fit=HOST.screen_fit,
  file_read=HOST.script_file_read,file_write=HOST.script_file_write,
  external_save=HOST.external_save,
  on_slot_load_error=function(slot,stage,why)
    -- Only emit known failure classes. A loader error can include paths or text.
    local reason='other'
    for _,label in ipairs{'save object missing','save object integrity failure','truncated save object',
        'save object size mismatch','save source identity changed','checkpoint script changed',
        'invalid graphics checkpoint','truncated graphics command','load graphics staging failed',
        'load graphics commit failed','memory'}do
      if tostring(why):find(label,1,true)then reason=label;break end
    end
    if HOST.debug_output then
      pcall(HOST.debug_output,'slot load failed: slot='..slot..' stage='..stage..' reason='..reason,'',0)
    end
    pcall(HOST.storage,'slot_load_failed')
  end,
  capture_syscall=configuration.environment.MAJIRO_SYSCALL_DIAGNOSTICS=='1',
  text_width_cache=configuration.environment.MAJIRO_TEXT_WIDTH_CACHE~='0',
  history_layout_cache=configuration.environment.MAJIRO_HISTORY_LAYOUT_CACHE~='0',
  registry_write_dedup=configuration.environment.MAJIRO_SAVE_WRITE_DEDUP~='0',
  deferred_save_pixels=HOST.deferred_save_pixels and configuration.environment.MAJIRO_DEFERRED_SAVE_PIXELS~='0',
  incremental_checkpoint_marks=configuration.environment.MAJIRO_INCREMENTAL_CHECKPOINT_MARKS~='0',
  event_driven_console=HOST.event_driven_console and configuration.environment.MAJIRO_EVENT_DRIVEN_CONSOLE~='0',
  display_animation_clock=HOST.display_animation_clock,
  save_recipe_single_replay=configuration.environment.MAJIRO_SAVE_RECIPE_SINGLE_REPLAY~='0',
  readmark_script=function(name)return resources.apply(HOST.script(name))end,
  reuse_empty_args=configuration.environment.MAJIRO_REUSE_EMPTY_ARGS~='0',
  lazy_tile_tables=configuration.environment.MAJIRO_LAZY_TILE_TABLES~='0',
  registry=persisted.registry,progress=persisted.progress,saved_settings=persisted.settings,
  preference_tokens=not persisted.persistent_globals and persisted.preference_tokens or nil,
  store=store,storage=HOST.storage,set_clock=function(value)clock=value;HOST.set_clock(value)end,
  wait_for_present=function()return true end,
}
options.cursor=function(visible)
  assert(HOST.platform('cursor_visible',{visible and 1 or 0})~=false,'cursor visibility rejected')
end
options.phase_begin=function()return tick_phases and budget_clock()or nil end
options.phase_end=function(name,began)
  if began and tick_phases then tick_phases[name]=(tick_phases[name]or 0)+(budget_clock()-began)*1000000 end
end
if text_patch then
  options.cp932=text_patch.bytes
  options.font_face=text_patch.font_face
  options.environment.TITLEBAR=text_patch.window_title or options.environment.TITLEBAR
  options.graphics=function(request)return HOST.graphics(text_patch.graphics(request))end
  options.dialog=function(action,token,flags,message,caption)
    return HOST.dialog(action,token,flags,text_patch.dialog(message),text_patch.window_title or caption)
  end
end
if vm_encoding~='cp932'and not text_patch and not raw_patch then
  options.cp932=function(text)return HOST.encode_text(text,vm_encoding)end
  options.decode_bytes=function(bytes)return HOST.decode_text(bytes,vm_encoding)end
end
local function refresh_archive_resources()
  local names={}
  for _,member in ipairs(HOST.member_names())do
    local key=member:lower();names[key]=true
  end
  options.resource_names=names
  options.image_metadata=module('runtime/player_configuration.lua').image_metadata(names)
  options.source_generation=(options.source_generation or 0)+1
end
options.archive=function(action,name)
  local result=HOST.archive_control(action,name)
  assert(result==0,'dynamic archive host operation failed')
  refresh_archive_resources()
  return result
end
if HOST.archive_state then
  options.archive_state=function(action,packet)
    local result=HOST.archive_state(action,packet)
    if action=='restore'then
      assert(result==0,'archive checkpoint restore failed')
      refresh_archive_resources()
    end
    return result
  end
end
if raw_patch then
  assert(not text_patch,'conflicting raw translation patch adapters')
  local localization=module('runtime/majiro_localization.lua').new(raw_patch.display,HOST.cp932)
  options.cp932=localization.cp932
  options.display_text=localization.display
end
local translation_tools=module('runtime/majiro_translation.lua')
options.display_bytes=function(text)return translation_tools.display_bytes(text,options.cp932)end
local function update_online()
  local selected=HOST.text_mode and HOST.text_mode()or mode
  if online and selected~='online'then
    options.online_translation=nil;online=nil
    if system then system.state.text_translation_ready=nil end
  end
  if selected~='online'or online then return end
  assert(mode~='local'and not raw_patch and not text_patch,'online translation requires original resources')
  online=translation_tools.new{
    host=HOST.translation,
    json=module('runtime/majiro_json.lua'),mode='online',game=identity,opcodes=opcodes,names=names,
    now=function()return clock end,wait_ms=translation_wait_ms,
    speaker_popup=tonumber(configuration.environment.NAMEPOPUP)==1,
    hash=function(value)return assert(HOST.storage('sha256\n'..value):match('^OK ([0-9a-f]+)$'))end,
  }
  options.online_translation=online
end
update_online()
system=module('runtime/majiro_syscalls.lua').new(options)
local mjo_profile
local function profile_instruction(owner,kind,row)
  if online and online.before_instruction(owner,kind,row) then return true end
  local frame=owner:frame()
  local script=frame.script
  local offset=frame.entry_offset
  if offset==nil then
    -- Older VM checkpoints do not store the function's entry offset.
    offset=owner:function_entry(script,row[1])or 0
    frame.entry_offset=offset
  end
  local counts=mjo_profile.functions[script.name]
  if not counts then counts={};mjo_profile.functions[script.name]=counts end
  local key=tostring(offset)
  if counts[key] then counts[key]=counts[key]+1
  elseif mjo_profile.entries<4096 then
    counts[key]=1;mjo_profile.entries=mjo_profile.entries+1
  else mjo_profile.overflow=mjo_profile.overflow+1 end
  return false
end
local function update_instruction_hook()
  vm.before_instruction=mjo_profile and profile_instruction or online and online.before_instruction or nil
end
vm=module('runtime/majiro_vm.lua').new{
  native_run=configuration.environment.MAJIRO_NATIVE_VM~='lua'and HOST.native_vm_run or nil,
  native_line=configuration.environment.MAJIRO_NATIVE_LINE~='0',
  capture_syscall=configuration.environment.MAJIRO_SYSCALL_DIAGNOSTICS=='1',
  transaction_active=function()return system.state.invalidate==false end,
  opcodes=opcodes,syscall=system.invoke,loader=function(name)
    return resources.apply(HOST.script(name))
  end,
  numeric_profile=configuration.numeric_profile,
  array_3d_legacy_stride=configuration.array_3d_legacy_stride,
  case_string_relations=configuration.case_string_relations,
  after_init=system.after_init,restart_on_return=true,
  persistent_globals=persisted.persistent_globals,persistent_changed=system.persistent_changed,
  script_loaded=system.script_loaded,resume_action=system.resume_action,
  wall_deadline=system.wall_deadline,string_ops=system.strings,text_ops=system.text,
  line_changed=system.line_changed,native_readmarks=system.native_readmarks,
  trace_limit=0,stats_enabled=false,
}
update_instruction_hook()
local tick_serial=0
local empty_args=configuration.environment.MAJIRO_REUSE_EMPTY_ARGS~='0'and{}or nil
local sprite_update_serial=-1
local sprite_update_clock
local function update_sprites_once()
  if sprite_update_serial~=tick_serial or sprite_update_clock~=clock then
    system.sprites.update();sprite_update_serial=tick_serial;sprite_update_clock=clock
  end
end
local function publish_present(frontbuffer,allow_initial,overlap)
  local state=system.state
  -- Every caller, including native save reconstruction, must preserve the
  -- last complete scene while a source picture transaction is still open.
  -- Only the very first input-ready bootstrap may explicitly publish once.
  if state.invalidate==false and not(allow_initial and submitted_frames==0 and state.ui_waiting)then
    state.dirty=true
    return
  end
  if vm and vm.host_budget_exhausted and
      (state.present_requested or 0)<=(state.present_completed or 0)and
      not(allow_initial and submitted_frames==0 and state.ui_waiting)then
    state.dirty=true
    return
  end
  update_sprites_once()
  local request=system.screen.present(frontbuffer,'screen',system.sprites.present_rows(frontbuffer))
  local reply
  if overlap and HOST.overlap_present then reply=HOST.graphics(request,true)
  else reply=HOST.graphics(request)end
  assert(type(reply)=='string'and reply:sub(1,2)=='OK','native scene composition failed')
  submitted_frames=submitted_frames+1
  record_present(system.state.present_requested)
  return reply
end
options.native_present=function()
  if not system.state.frontbuffer then return end
  return publish_present(system.state.frontbuffer)
end
vm:begin('start.mjo')
startup_phase('ready')
function PLAYER_SIZE()return configuration.width,configuration.height end
function PLAYER_TICK(now,event)
  if tick_phases then tick_phases={}end
  phase('poll_us')
  tick_serial=tick_serial+1
  complete_presents()
  clock=now
  update_online()
  update_instruction_hook()
  local pc_command=event and event.window_command
  if pc_command and pc_command>=50000 and pc_command<=60001 then
    event.window_command=0
    if pc_command==60001 and HOST.storage('pc_enabled')=='yes'then
      options.pc_save_slot=function(owner,point,progress,slot)
        local ok,why=pcall(function()
          module('runtime/majiro_pc_save.lua').save(options,owner,point,progress,slot)
        end)
        if not ok then
          if HOST.debug_output then pcall(HOST.debug_output,'PC write: '..tostring(why),'',0)end
          pcall(HOST.storage,'pc_write_failed')
        end
      end
    end
    local ok,result=pcall(function()
      return module('runtime/majiro_pc_save.lua').open(options,system,vm,pc_command)
    end)
    if not ok and pc_command==60001 then options.pc_save_slot=nil end
    system.state.window_menu_result=ok and result or 'pc-failed'
    if not ok and HOST.debug_output then pcall(HOST.debug_output,'PC save: '..tostring(result),'',0)end
  end
  system.poll(vm,event)
  sprite_update_serial=tick_serial;sprite_update_clock=clock
  local requested=system.state.settings.font_quality
  if requested~=nil then
    local quality=requested==2 and(system.providers['$is_fast_mode'](vm,empty_args or{})~=0 and 0 or 1)or requested
    if quality~=last_font_quality then HOST.service('font_quality',tostring(quality));last_font_quality=quality end
  end
  local run_result,tick_started
  if not system.dialogs.active()then
    phase('vm_us')
    tick_started=budget_clock()
    run_result=vm:run(30000,tick_started+tick_budget_seconds,budget_clock,
      tick_started+tick_hard_budget_seconds)
  end
  local state=system.state
  phase('present_us')
  if online then pcall(online.poll,vm,state)end
  -- Source initialization can reach an input menu while redraw is suspended.
  -- A fresh host has no previous frame to preserve in that case. Publish the
  -- first input-ready scene without changing the source's nested draw counter.
  local bootstrap_frame=submitted_frames==0 and state.ui_waiting
  local invalidation_enabled=last_invalidation_state==false and state.invalidate==true
  local source_present_pending=(state.present_requested or 0)>(state.present_completed or 0)
  -- A host time/instruction slice is not a source presentation boundary.
  -- Button/console rebuilds may leave invalidation enabled while replacing
  -- several sprites. Preserve their dirty state until a source wait/commit.
  local source_boundary=not vm.host_budget_exhausted or source_present_pending or bootstrap_frame
  -- A budget slice may stop inside a nested picture transaction. Retain its
  -- dirty flag and the previously presented scene until the source commits.
  if state.frontbuffer and source_boundary and(state.invalidate~=false or bootstrap_frame)and(state.dirty or invalidation_enabled or
      source_present_pending or bootstrap_frame)then
    last_present_reply=publish_present(state.frontbuffer,bootstrap_frame,not source_present_pending and not bootstrap_frame)
    state.dirty=false
  end
  last_invalidation_state=state.invalidate
  phase('profile_us')
  -- Persist actual changes at a settled input/reading boundary, at most once
  -- per 30 seconds. There is no save timer that wakes the VM during typing.
  -- Explicit saves/system_end/shutdown still publish immediately.
  -- run() reports whether the scheduler ran out of runnable threads.
  -- vm.status describes the lifetime of the entire script, including waits.
  local waiting=run_result=='waiting'and not vm.modal_dialog and not vm.external_checker and
    not vm.host_budget_exhausted
  local settled=waiting and not state.dirty and not state.animation_active and
    not source_present_pending and state.invalidate~=false and (state.reading_wait or state.ui_waiting)
  -- Restoring a slot rewinds the game clock. Reuse the monotonic budget
  -- sample so an older save cannot disable periodic writes for hours.
  local elapsed=HOST.monotonic_seconds and tick_started and tick_started*1000 or now
  if tick_started and (not last_flush or elapsed<last_flush)then last_flush=elapsed end
  if state.persist_dirty and settled and elapsed-last_flush>=profile_flush_interval then
    last_flush=elapsed
    local ok,why=pcall(system.saves.flush,vm)
    if ok then profile_error=nil
    else
      profile_error=tostring(why)
      if HOST.debug_output then pcall(HOST.debug_output,'Profile save pending: '..profile_error,'',0)end
    end
  end
  phase('maintenance_us')
  if settled then
    if system.progress_maintenance then system.progress_maintenance(vm)end
    save_maintenance:step()
    system.saves.maintenance_step()
  end
  if system.maybe_compact_graphics_journal then system.maybe_compact_graphics_journal()end
  if waiting and vm.section_script_count>section_cache_limit then
    vm:trim_scripts(section_cache_limit,os.clock()+0.002)
  end
  local delay,animating=1,false
  if system.next_wake then delay,animating=system.next_wake(vm)end
  phase(nil)
  return vm.status,vm.steps,state.reading_generation or 0,
    vm:frame()and vm:frame().script.name or '',delay,animating
end
function PLAYER_WINDOW_MENU_RESULT()return system.state.window_menu_result or''end
function PLAYER_SUSPEND()system.saves.flush(vm)end
function PLAYER_SHUTDOWN()
  if system.state.host_shutdown_done then return end
  system.state.host_shutdown_done=true
  local failures={}
  local function finish(action)
    local ok,why=pcall(action)
    if not ok then failures[#failures+1]=tostring(why)end
  end
  if not system.state.shutdown_requested then
    finish(function()system.saves.flush(vm)end)
  end
  for _,spec in pairs(system.state.media.channels)do
    finish(function()HOST.audio('stop',spec)end)
  end
  system.state.media.channels={}
  finish(function()HOST.movie('stop',{})end)
  if HOST.translation then finish(function()HOST.translation('clear','')end)end
  save_maintenance:close()
  options.online_translation=nil;online=nil
  system.state.shutdown_requested=true;vm.status='finished'
  if #failures>0 then error(table.concat(failures,'; '),0)end
end
function PLAYER_DEBUG()
  return codec.encode{status=vm.status,steps=vm.steps,problem=vm.problem,
    last_syscall=vm.last_syscall,trace=vm:trace_view(),opcode_counts=vm.opcode_counts,
    syscall_counts=vm.syscall_counts,mjo_calls=vm.call_count,syscalls=vm.syscall_count,
    reading_generation=system.state.reading_generation}
end
local runtime_jit_mode=jit_options_available and'area8192'or'default'
local runtime_trace
local runtime_trace_callback
local function runtime_compiler_status()
  -- Read diagnostics only on an explicit status request. In particular, do not
  -- attach JIT tracing hooks to the instruction loop or change compiler/GC state.
  local runtime={numeric_profile=vm.numeric_profile,compact_scripts=0,
    execution_cache_scripts=0,materialized_scripts=0,cached_rows=0}
  runtime.ffi_available=pcall(require,'ffi')
  runtime.bit_available=pcall(require,'bit')
  local jit_ok,jit_api=pcall(require,'jit')
  if jit_ok then
    runtime.jit_version=jit_api.version
    local flags={jit_api.status()}
    runtime.jit_enabled=table.remove(flags,1)
    runtime.jit_flags=flags
    local util_ok,util=pcall(require,'jit.util')
    if util_ok then
      runtime.jit_traces=0;runtime.jit_ir=0;runtime.jit_machine_bytes=0
      for id=1,8192 do
        local info=util.traceinfo(id)
        if info then
          runtime.jit_traces=runtime.jit_traces+1
          runtime.jit_ir=runtime.jit_ir+(info.nins or 0)
          local code=util.tracemc(id)
          runtime.jit_machine_bytes=runtime.jit_machine_bytes+(code and #code or 0)
        end
      end
    end
  end
  runtime.compiler_cache=runtime_jit_mode
  return runtime
end
-- These operations are reachable only through the Android debug bridge. Trace
-- instrumentation is detached by stop and is absent from ordinary gameplay.
function PLAYER_RUNTIME_TRACE(mode)
  assert(mode=='start'or mode=='stop','invalid trace diagnostic mode')
  local jit_api=require('jit')
  if runtime_trace_callback then jit_api.attach(runtime_trace_callback);runtime_trace_callback=nil end
  if mode=='start'then
    runtime_trace={start=0,stop=0,abort=0,flush=0,abort_sources={},abort_source_count=0,
      overflow=0,started_ms=clock}
    local util=require('jit.util')
    local reasons={'error or hook','trace too short','trace too long','trace too deep',
      'too many snapshots','blacklisted','retry recording','NYI bytecode',
      'leaving loop in root trace','inner loop in root trace','loop unroll limit',
      'bad argument type','JIT disabled for function','call unroll limit',
      'down recursion','NYI fast function','NYI return to lower frame','nil or NaN key',
      'missing metamethod','looping lookup','mixed sparse/dense table','symbol not cached',
      'unsupported C conversion','unsupported C call','guard always fails','too many PHIs',
      'persistent type instability','mcode allocation failed','machine code too long',
      'mcode limit','too many spill slots','register allocation','unsupported IR',
      'PHI shuffling','register coalescing'}
    runtime_trace_callback=function(event,trace,func,pc,reason,detail)
      if type(runtime_trace[event])=='number'then runtime_trace[event]=runtime_trace[event]+1 end
      if event~='abort'then return end
      local info=type(func)=='function'and util.funcinfo(func,pc)or{}
      local message=type(reason)=='number'and reasons[reason+1]or tostring(reason)
      local source=info.source or'?'
      local line=info.currentline or info.linedefined or 0
      local key=source..':'..line..' '..tostring(message)
      local record=runtime_trace.abort_sources[key]
      if record then record.count=record.count+1
      elseif runtime_trace.abort_source_count<128 then
        runtime_trace.abort_source_count=runtime_trace.abort_source_count+1
        runtime_trace.abort_sources[key]={count=1,source=source,line=line,reason=message,
          reason_id=type(reason)=='number'and reason or -1,detail=tostring(detail):sub(1,120)}
      else runtime_trace.overflow=runtime_trace.overflow+1 end
    end
    jit_api.attach(runtime_trace_callback,'trace')
  end
  local report=runtime_trace or{start=0,stop=0,abort=0,flush=0}
  report.active=runtime_trace_callback~=nil;report.elapsed_ms=clock-(report.started_ms or clock)
  report.runtime=runtime_compiler_status()
  return report
end
function PLAYER_RUNTIME_JIT(mode)
  assert(mode=='default'or mode=='4096'or mode=='8192'or mode=='area8192'or mode=='off',
    'invalid JIT diagnostic mode')
  assert(not runtime_trace_callback,'stop trace diagnostic before changing JIT policy')
  local jit_api=require('jit')
  local limits={default={1000,2048,64},['4096']={4096,8192,64},
    ['8192']={8192,16384,64},area8192={4096,8192,8192}}
  if mode=='off'then jit_api.off()
  else
    local limit=limits[mode]
    require('jit.opt').start('maxtrace='..limit[1],'maxmcode='..limit[2],
      'sizemcode='..limit[3]);jit_api.on()
  end
  jit_api.flush();runtime_jit_mode=mode
  return runtime_compiler_status()
end
local runtime_profile
function PLAYER_RUNTIME_PROFILE(mode)
  assert(mode=='start'or mode=='stop','invalid runtime profile mode')
  local profile=require('jit.profile')
  profile.stop()
  if mode=='start'then
    runtime_profile={samples=0,stacks={},stack_count=0,overflow=0,started_ms=clock}
    profile.start('li5',function(thread,samples,vmstate)
      runtime_profile.samples=runtime_profile.samples+samples
      local key=vmstate..' '..profile.dumpstack(thread,'pl;',32)
      if runtime_profile.stacks[key]then runtime_profile.stacks[key]=runtime_profile.stacks[key]+samples
      elseif runtime_profile.stack_count<256 then
        runtime_profile.stack_count=runtime_profile.stack_count+1
        runtime_profile.stacks[key]=samples
      else runtime_profile.overflow=runtime_profile.overflow+samples end
    end)
  end
  local report=runtime_profile or{samples=0,stacks={}}
  report.active=mode=='start';report.elapsed_ms=clock-(report.started_ms or clock)
  return report
end
function PLAYER_MJO_PROFILE(mode)
  assert(mode=='start'or mode=='stop','invalid MJO profile mode')
  if mode=='start'then
    mjo_profile={functions={},entries=0,overflow=0,started_steps=vm.steps,started_ms=clock}
  end
  local report=mjo_profile
  if mode=='stop'then mjo_profile=nil end
  update_instruction_hook()
  if mode=='start' or not report then return {active=mjo_profile~=nil} end
  report.active=false
  report.steps=vm.steps-report.started_steps
  report.elapsed_ms=clock-report.started_ms
  return report
end
function PLAYER_STATUS()
  vm.capture_syscall=true
  local state=system.state
  local runtime=runtime_compiler_status()
  for _,script in pairs(vm.scripts)do
    if type(script.code)=='userdata'then runtime.compact_scripts=runtime.compact_scripts+1
    else runtime.materialized_scripts=runtime.materialized_scripts+1 end
    if script.execution_code then
      runtime.execution_cache_scripts=runtime.execution_cache_scripts+1
      for _ in pairs(script.execution_code)do runtime.cached_rows=runtime.cached_rows+1 end
    end
  end
  local frames={}
  for i,frame in ipairs(vm.frames)do
    local row=frame.script.code[frame.index]
    frames[i]={script=frame.script.name,offset=row and row[1]or -1}
  end
  local areas={}
  for i,area in ipairs(state.ui_areas or{})do
    local a=area.args
    areas[i]={id=a[1],x=a[2],y=a[3],width=a[4],height=a[5],script=area.script}
  end
  local scripts={}
  for name in pairs(vm.scripts)do scripts[#scripts+1]=name end
  table.sort(scripts)
  local audio={}
  for id,spec in pairs(state.media.channels)do
    audio[id]={name=spec.name,resource=spec.resource,volume=spec.volume,
      channel_volume=spec.channel_volume,loop=spec.loop,paused=spec.pause_requested}
  end
  return{status=vm.status,steps=vm.steps,native_steps=vm.native_steps or 0,native_batches=vm.native_batches or 0,
    reading_wait=state.reading_wait or false,runtime=runtime,save_identity=identity,
    audio=audio,audio_settings={music=state.settings.musicvolume,voice=state.settings.voicevolume,sound=state.settings.soundvolume},
    ui_waiting=state.ui_waiting or false,reading_generation=state.reading_generation or 0,
    areas=areas,frames=frames,loaded_scripts=scripts,
    active_ui_script=state.active_ui_script,chapter_menu=state.chapter_menu_active or false,
    fast_mode=state.settings.fast_mode or false,auto_mode=state.settings.auto_mode or false,
    opcode_counts=vm.opcode_counts,syscall_counts=vm.syscall_counts,mjo_calls=vm.call_count,syscalls=vm.syscall_count,
    read_positions=state.progress.read,problem=vm.problem,
    translation=online and online.stats or nil,
    last_syscall=vm.last_syscall and{hash=vm.last_syscall.hash,opcode=vm.last_syscall.opcode}or nil,
    memory_kib=collectgarbage('count'),save_stats=system.saves.stats(),
    save_maintenance=save_maintenance:status(),profile_error=state.persist_dirty and profile_error or nil,
    frontbuffer=state.frontbuffer,invalidate_depth=state.invalidate_depth,
    invalidation_enabled=state.invalidate,submitted_frames=submitted_frames,last_present_reply=last_present_reply}
end
function PLAYER_VARIABLE(hash)
  local value=vm.globals[1][hash]
  return type(value)=='number'and value or nil
end
