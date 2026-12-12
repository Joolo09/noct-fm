"""Musical output of the real composer on the simulated FM-1 panel."""
import re
import unittest
from test_midi_engine import scenario, LOCK
from test_v09_output import events

SYNC=['wait 900','tap GLO','spin K1 2','spin K4 1','spin PRESET -4']
TICK=['midi USB F8 00 00']
BAR=TICK*96
PLAY=['tap SEQ','take']+BAR*4+['tap SEQ','expect active 0','expect notes_on 0','out']
UNDO=['press SEQ','tap EDIT','release SEQ']
STOP='midi USB FC 00 00'
START='midi USB FA 00 00'
CONT='midi USB FB 00 00'


def takes(output):
    return re.findall(r'@TAKE (\d+) (\d+) (\d+) ([0-6]{8})',output)


def parts(output):
    return [tuple(re.findall(r'out ([89]. .. ..) ',s)) for s in output.split('@TAKE ')[1:]]


class FreshTests(unittest.TestCase):
    def test_jam_changes_all_three_parts_at_each_start(self):
        for scale in [0,1,3,7]:
            out=scenario(SYNC+[f'spin K2 {scale}','expect fresh 1','expect jam 1',
                               'expect gen_mode 4','expect style 4']+PLAY*16+['expect saves 0'])
            rows=takes(out)
            self.assertEqual(len(set(x[0] for x in rows)),16)
            self.assertGreater(len(set(x[1] for x in rows)),5)
            self.assertGreater(len(set(x[3] for x in rows)),8)
            self.assertTrue(all(x[3][-2:]=='00' for x in rows))
            for a,b in zip(rows,rows[1:]):
                self.assertNotEqual(a[3][0],b[3][0])
            for ch in range(3):
                lines=[tuple(e for e in p if e.startswith('9'+str(ch))) for p in parts(out)]
                self.assertTrue(all(lines))
                self.assertTrue(all(a!=b for a,b in zip(lines,lines[1:])),(scale,ch))
    def test_composed_chords_arrive_together_and_share_downbeats(self):
        for scale in range(8):
            out=scenario(SYNC+[f'spin K2 {scale}']+PLAY,midi_log=True)
            groups={}
            for t,st,n,v in events(out):
                if st>>4==9 and v:groups.setdefault(t,{}).setdefault(st,[]).append(n)
            chords=[(t,g) for t,g in groups.items() if 145 in g]
            self.assertGreater(len(chords),4)
            self.assertTrue(all(len(set(g[145]))==3 for t,g in chords))
            start=chords[0][0]
            for i in range(4):
                g=groups[start+i*192]
                self.assertIn(g[146][0]%12,{n%12 for n in g[145]})
                self.assertIn(g[144][0]%12,{n%12 for n in g[145]})
            self.assertEqual([n%12 for g in groups.values() for n in g.get(144,[])][-1],0)
    def test_lock_save_reboot_keeps_the_exact_phrase(self):
        out=scenario(SYNC+PLAY+LOCK+['expect fx 0','expect generator 0','wait 1000',
            'tap SAVE','expect saves 1','reboot','wait 900','expect jam 1','expect fresh 0']+PLAY*2)
        self.assertEqual(len(set(takes(out))),1)
        self.assertEqual(len(set(parts(out))),1)
        self.assertNotIn('out BF 71',out)
    def test_changed_boot_timing_and_reboot_use_different_music(self):
        for seed in [None,15,937]:
            out=scenario(SYNC+PLAY+['wait 1000','tap SAVE','reboot','wait 900','expect fresh 1']+PLAY,seed=seed)
            self.assertNotEqual(*parts(out))
        self.assertNotEqual(parts(scenario(SYNC+PLAY,seed=15)),parts(scenario(SYNC+PLAY,seed=937)))
    def test_loops_continue_and_feedback_keep_take_start_changes_it(self):
        out=scenario(SYNC+['tap SEQ','take',START]+BAR*4+['take',STOP,CONT,'take',
            'midi USB BF 74 7F','take',STOP,START,'take',STOP,'expect active 0'])
        a,b,c,d,e=takes(out)
        self.assertEqual(a,b)
        self.assertEqual(a,c)
        self.assertEqual(a,d)
        self.assertNotEqual(a,e)
    def test_undo_restores_harmony_and_variation_on_next_play(self):
        out=scenario(SYNC+['spin K4 4','spin ALGO 86']+PLAY+['press EDIT','wait 650',
            'release EDIT','take']+UNDO+['expect variation 86','expect progression 3']+PLAY)
        self.assertNotEqual(takes(out)[0],takes(out)[1])
        self.assertEqual(takes(out)[0],takes(out)[2])
        self.assertEqual(parts(out)[0],parts(out)[2])
    def test_fixed_progression_changes_inversions_without_changing_roots(self):
        out=scenario(SYNC+['spin K4 1','spin K1 -3','spin PRESET 2','spin K1 -4']+PLAY*10)
        self.assertEqual({x[3] for x in takes(out)},{'00553344'})
        chords=[p[:3] for p in parts(out)]
        self.assertTrue(all(a!=b for a,b in zip(chords,chords[1:])))
    def test_saved_096_default_migrates_without_changing_keyboard(self):
        scenario(['wait 800','tap SEL','spin K1 3','format096','reboot','wait 800','expect chord_type 3',
            'expect generator 0','expect fresh 1','expect jam 1','expect gen_mode 4','expect style 4'])
    def test_first_boot_is_silent_and_varies_with_timing(self):
        cmds=['wait 900','take','expect generator 0','expect active 0','expect saves 0']
        self.assertNotEqual(takes(scenario(cmds,seed=1)),takes(scenario(cmds,seed=2)))

    def test_mixed_chord_colours_do_not_cross_voices(self):
        for scale in [0,1,4,7]:
            out=scenario(SYNC+[f'spin K2 {scale}','spin PRESET 2','spin K2 4']+PLAY*8,midi_log=True)
            groups={}
            for t,st,n,v in events(out):
                if st==145 and v:groups.setdefault(t,[]).append(n)
            self.assertTrue(groups)
            for pitches in groups.values():
                self.assertIn(len(pitches),[3,4])
                self.assertEqual(pitches,sorted(set(pitches)))

    def test_explicit_play_rerolls_once_and_daw_polling_does_not(self):
        out=scenario(SYNC+['tap SEQ']+TICK*8+['take','tap PLAY','expect gen_running 0',
                'tap PLAY','take','expect gen_cursor 0','midi USB BF 74 7F','take',STOP,'expect active 0'])
        a,b,c=takes(out)
        self.assertNotEqual(a,b)
        self.assertEqual(b,c)

    def test_edit_waits_for_bar_and_stops_cleanly(self):
        scenario(SYNC+['tap SEQ']+TICK*30+['tap EDIT','expect gen_pending 1','expect gen_cursor 30']+
                 TICK*67+['expect gen_pending 0','expect gen_cursor 97','tap SEQ','expect active 0','expect notes_on 0'])
    def test_fixed_seed_plays_identically_until_unlocked(self):
        out=scenario(SYNC+LOCK+PLAY*2+['press SEQ','tap FX','release SEQ','expect fresh 1']+PLAY)
        a,b,c=parts(out)
        self.assertEqual(a,b)
        self.assertNotEqual(b,c)

    def test_koala_live_still_owns_seq_and_fx(self):
        scenario(['wait 1500','tap GLO','spin PRESET 1','spin K2 2','tap HOME',
                  'press SEQ','tap FX','release SEQ','expect pad_bank 2','expect fresh 1',
                  'expect generator 0','key 0 down','expect_out USB 99 44 64','key 0 up','expect active 0'])


if __name__=='__main__':unittest.main(verbosity=2)
