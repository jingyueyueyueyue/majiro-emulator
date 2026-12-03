"""Replay original scene/load transitions and reject publication during prepare yields."""
from pathlib import Path
import json

from test_ruri_transaction_replay import Replay
from port_common import ROOT, timestamp, write_json

EVIDENCE = Path('D:/MajiroWorkspace/archive/2026-12/20261203_config_flicker')
# The original pic.mjo prepares the new page, yields five source quanta, then
# creates the cover used by the transition. These are the *next* source PCs.
PREPARE_PCS = {32386, 32404, 32422, 32440, 32458}


class SceneReplay(Replay):
    def __init__(self, boot, vm_source=None):
        self.early = []
        self.prepare_yields = 0
        self.transitions = 0
        super().__init__(boot, vm_source)
        original = self.system['providers']['$wait']

        def wait(vm, args, *rest):
            frame = vm['frame'](vm)
            if frame['script']['name'] == 'pic.mjo' and vm['current_offset'] in {32378, 32396, 32414, 32432, 32450}:
                self.prepare_yields += 1
            return original(vm, args, *rest)

        self.system['providers']['$wait'] = wait

    def present(self, request):
        stack = [{'script': f['script']['name'], 'pc': f['script']['code'][f['index']][1]}
                 for _, f in self.vm['frames'].items()]
        if any(f['script'] == 'pic.mjo' and f['pc'] in PREPARE_PCS for f in stack):
            self.early.append({'tick': self.tick_number, 'stack': stack})
        return super().present(request)

    def click(self, x, y, button=1):
        self.advance({'x': x, 'y': y, 'buttons': button, 'held_buttons': button})
        self.advance()

    def settle_reading(self):
        for _ in range(6000):
            self.advance()
            if self.vm['problem']:
                raise AssertionError(self.summary())
            if self.system['state']['reading_wait']:
                return
        raise AssertionError('Story did not reach reading input: ' + str(self.summary()))


def exercise(boot, vm_source=None):
    story = SceneReplay(boot, vm_source)
    story.title()
    story.early.clear()
    story.prepare_yields = 0
    story.click(172, 242)
    story.settle_reading()
    for _ in range(30):
        for _ in range(35):
            story.advance()
        story.click(600, 350)
        story.settle_reading()
    assert story.prepare_yields >= 10, 'Replay did not exercise scene preparation'
    assert story.system['state']['reading_generation'] >= 30

    menu = SceneReplay(boot, vm_source)
    menu.title()
    menu.early.clear()
    menu.prepare_yields = 0
    initial_frames = len(menu.frames)
    menu.click(172, 279)
    for _ in range(1200):
        menu.advance()
        if menu.vm['problem']:
            raise AssertionError(menu.summary())
        if menu.system['state']['ui_waiting']:
            frame_names = [f['script']['name'] for _, f in menu.vm['frames'].items()]
            if 'loadsave.mjo' in frame_names:
                break
    else:
        raise AssertionError('Original LOAD menu did not become input ready')
    assert len(menu.frames) > initial_frames
    return {'story': {'early_publications': len(story.early), 'early_frames': story.early,
                       'prepare_yields': story.prepare_yields, 'frames': len(story.frames),
                       'reading_generation': story.system['state']['reading_generation'],
                       'problem': story.summary()['problem']},
            'load_menu': {'early_publications': len(menu.early), 'early_frames': menu.early,
                          'prepare_yields': menu.prepare_yields,
                          'completed_frames': len(menu.frames) - initial_frames,
                          'problem': menu.summary()['problem']}}


def main():
    boot = (ROOT / 'player/runtime/player_boot.lua').read_text(encoding='utf8')
    baseline = EVIDENCE / 'before/player/runtime/majiro_vm.lua'
    rows = {}
    if baseline.is_file():
        rows['before'] = exercise(boot, baseline.read_text(encoding='utf8'))
    rows['after'] = exercise(boot)
    for name in ('story', 'load_menu'):
        assert rows['after'][name]['early_publications'] == 0, rows['after'][name]
    if 'before' in rows:
        assert rows['before']['story']['early_publications'] > 0, 'Baseline did not reproduce the defect'
    report = {'status': 'passed', 'timestamp': timestamp(), 'device_accessed': False,
              'original_source_and_public_input': True, 'native_pixels': False, 'variants': rows}
    write_json(ROOT / 'reports/rurinokasane_scene_publication.json', report)
    write_json(EVIDENCE / '20261203_source_scene_publication.json', report)
    print(json.dumps(report))


if __name__ == '__main__':
    main()
