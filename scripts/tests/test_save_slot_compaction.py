"""Cold slot/system ownership, tiny-page batching and atomic v3 migration."""
from pathlib import Path
import argparse
import json
import sys

from native_pixels import Pixels
from test_pixel_checkpoint_stream import fixture, stored_commands, stream
from test_host_load_atomicity import captured_options
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'convert'))
from port_common import ROOT, archive_dir, timestamp, write_json


def checkpoint_marks(kind, runtime):
    native = Pixels(initialize_font=False)
    lua, system, vm, call, store = fixture(kind, native, {}, runtime=runtime, deferred=True)
    options = captured_options(lua, system.providers['$do_save'])
    options.incremental_checkpoint_marks = True
    state = system.state
    document = {}
    def export(action, data):
        assert action == 'save'
        document['packet'] = store.codec.decode(data).packet
        return 'OK'
    options.external_save = export
    def marks():
        assert call('$do_extsave') == 0
        return document['packet'].state.progress

    state.progress_changed('read', 'legacy:12', True)
    state.progress_changed('lines', 'first:1', True)
    call('$save_point')
    state.progress_changed('read', 'legacy:12', None)
    state.progress_changed('lines', 'second:2', True)
    system.saves.flush(vm)
    previous = marks()
    assert previous.read['legacy:12'] and previous.lines['second:2'] is None
    graphics = options.graphics
    options.graphics = lambda command: 'ERR failed capture' if command == 'checkpoint_capture' else graphics(command)
    try:
        call('$save_point')
        raise AssertionError('failure injection missed checkpoint')
    except Exception as error:
        assert 'native save point capture failed' in str(error)
    finally:
        options.graphics = graphics
    assert store.codec.encode(previous) == store.codec.encode(marks())
    call('$save_point')
    current = marks()
    assert current.read['legacy:12'] is None and current.lines['second:2']
    assert call('$do_save', 1) == 0
    state.progress_changed('lines', 'third:3', True)
    assert marks().lines['third:3'] is None
    call('$do_load', 1)
    call('$save_point')
    assert marks().lines['third:3'] and marks().lines['first:1']
    # Imported non-boolean values require independent, complete snapshots.
    state.progress_changed('lines', 'legacy:4', lua.table_from({'old': 1}))
    call('$save_point')
    state.progress.lines['legacy:4'].old = 2
    assert marks().lines['legacy:4'].old == 1
    call('$save_point')
    assert marks().lines['legacy:4'].old == 2


def run(runtime=None, output=None):
    runtime = Path(runtime) if runtime else ROOT / 'player/runtime'
    folder = archive_dir('save_slot_compaction')
    cases = []
    for kind in ('lua51', 'luajit21'):
        checkpoint_marks(kind, runtime)
        native = Pixels(initialize_font=False)
        files = {}
        lua, system, vm, call, store = fixture(kind, native, files, runtime=runtime)
        state, codec = system['state'], store['codec']
        pages = [call('$page_create', 2, 2) for _ in range(80)]
        for i, page in enumerate(pages):
            call('$grp_boxfill', page, 0, 0, 2, 2, i * 1000)
        lua.eval("""function(state,vm)
          local array={kind='array',element_type=0,dims={2},values={[0]=71,[1]=72}}
          vm.globals[0][101]=string.rep('system-only-variable-',500)
          vm.globals[0][102]=array;vm.globals[1][103]=array;state.saved_array=array
          state.registry.live='old-registry'
          state.progress.pictures.scene=true
          state.progress.read['story:12']=true
          state.progress.lines['hash:17']=true
          state.progress.scripts={['story.mjo']=true}
          state.progress.custom={must_survive='unrecognized-progress-field'}
          state.console.history={}
          for i=1,500 do state.console.history[i]={text='history-'..i,bytes=10}end
        end""")(state, vm)
        call('$save_point')
        assert call('$do_save', 1) == 0
        record = state['save_catalog']['slot_00001']
        packet = codec['decode'](store['get'](store, record['snapshot']))
        assert record['storage_format'] == 4
        assert len(list(packet['vm']['globals'][0].keys())) == 0
        assert len(list(packet['state']['registry'].keys())) == 0
        progress = lua.execute((runtime / 'majiro_progress.lua').read_text('utf8'))
        saved_progress = progress['unpack'](packet['state']['progress'])
        assert len(list(saved_progress['read'].keys())) == 0
        assert saved_progress['custom']['must_survive'] == 'unrecognized-progress-field'
        assert len(packet['state']['console']['history']) == 500
        assert len(record['graphics']) <= 6, len(record['graphics'])
        document = {}
        options = captured_options(lua, system['providers']['$do_extsave'])
        def external(action, data):
            assert action == 'save'
            document['value'] = data
            return 'OK'
        options['external_save'] = external
        assert call('$do_extsave') == 0
        portable = codec['decode'](document['value'])['packet']
        assert portable['vm']['globals'][0][101] == 'system-only-variable-' * 500
        assert portable['state']['registry']['live'] == 'old-registry'
        assert portable['state']['progress']['read']['story:12'] is True
        expected = stream(native)[0]
        commands = stored_commands(store, record)
        # Inject a v3 slot containing marks absent from the current profile.
        # Its unique marks survive migration, as does an unknown progress field.
        legacy = codec['clone'](packet)
        saved_progress['read']['legacy-only:99'] = True
        legacy['state']['progress'] = progress['pack'](saved_progress)
        legacy['vm']['globals'][0][999] = 'obsolete-system-value'
        old_index = store['load_index'](store)
        old_record = codec['clone'](record)
        old_record['snapshot'] = store['put'](store, codec['encode'](legacy))
        old_record['storage_format'] = 3
        tiny = lua.table()
        for i, command in enumerate(commands, 1):
            tiny[i] = store['put'](store, 'batch\n' + str(len(command.encode())) + '\n' + command)
        old_record['graphics'] = tiny
        old_index['slots']['slot_00002'] = old_record
        store['commit'](store, old_index)
        # A failed replacement object never publishes a partially migrated slot.
        failed_lua, failed_system, _, _, failed_store = fixture(kind, native, files, runtime=runtime)
        previous_root = files['index.mjs']
        original_put = failed_store['put']
        def reject_snapshot(owner, data):
            if data.startswith('MJS1\n'):
                raise RuntimeError('injected snapshot write failure')
            return original_put(owner, data)
        failed_store['put'] = reject_snapshot
        for _ in range(1000):
            failed_system['saves']['maintenance_step']()
            if failed_system['saves']['stats']()['upgrade_error'] is not None:
                break
        else:
            raise AssertionError('migration fault was not reached')
        assert files['index.mjs'] == previous_root
        assert failed_system['state']['save_catalog']['slot_00002']['storage_format'] == 3
        # Install a new process and the same profile initialization as player_boot.
        native = Pixels(initialize_font=False)
        fresh, loaded, vm2, load, cold = fixture(kind, native, files, runtime=runtime)
        profile = cold['load_index'](cold)['profile']
        loaded['state']['progress'] = cold['codec']['clone'](profile['progress'])
        loaded['state']['registry'] = fresh.table_from({'live': 'new-registry'})
        vm2['globals'][0] = cold['codec']['clone'](profile['persistent_globals'])
        vm2['globals'][0][101] = 'new-system-value'
        for _ in range(1000):
            loaded['saves']['maintenance_step']()
            stats = loaded['saves']['stats']()
            assert stats['upgrade_error'] is None, stats['upgrade_error']
            if stats['upgrade_done']:
                break
        else:
            raise AssertionError('migration did not complete')
        migrated = loaded['state']['save_catalog']['slot_00002']
        assert migrated['storage_format'] == 4 and len(migrated['graphics']) <= 6
        for slot in (1, 2):
            load('$do_load', slot)
            assert stream(native)[0] == expected
            assert vm2['globals'][0][101] == 'new-system-value'
            assert loaded['state']['registry']['live'] == 'new-registry'
            assert loaded['state']['progress']['read']['story:12'] is True
            assert loaded['state']['progress']['pictures']['scene'] is True
            assert loaded['state']['progress']['custom']['must_survive'] == 'unrecognized-progress-field'
            assert loaded['state']['console']['history'][500]['text'] == 'history-500'
            fresh.eval('function(state,vm)assert(state.saved_array==vm.globals[1][103]);assert(state.saved_array.values[0]==71)end')(
                loaded['state'], vm2)
        assert loaded['state']['progress']['read']['legacy-only:99'] is True
        # Copies must remain usable after deleting the original slot.
        assert load('$copy_save', 2, 3) == 0
        assert load('$delete_save', 2) == 0
        load('$do_load', 3)
        assert stream(native)[0] == expected
        vm2['run'](vm2, 10)
        assert vm2['status'] == 'finished'
        cases.append({'runtime': kind, 'incremental_checkpoint_marks': True,
                      'pages': len(pages), 'history_entries': 500,
                      'graphics_objects': len(record['graphics']),
                      'legacy_graphics_objects': len(tiny),
                      'migrated_graphics_objects': len(migrated['graphics']),
                      'cold_pixels_and_aliases_preserved': True,
                      'current_system_values_preserved': True, 'slot_only_legacy_marks_preserved': True,
                      'external_snapshot_self_contained': True, 'failed_migration_retains_published_slot': True})
    report = {'status': 'passed', 'timestamp': timestamp(), 'cases': cases,
              'device_accessed': False, 'player_saves_modified': False, 'evidence': str(folder)}
    write_json(folder / 'report.json', report)
    write_json(output or ROOT / 'reports/save_slot_compaction_tests.json', report)
    print(json.dumps(report))
    return report


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--runtime', type=Path)
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    run(args.runtime, args.output)
