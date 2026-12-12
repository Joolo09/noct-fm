"""Panel workflows plus the device BLE codec and backpressure queue."""
import os
import re
import shlex
import subprocess
import tempfile
import unittest
from pathlib import Path
from test_midi_engine import HOST, ROOT, scenario

LINK=['wait 1500','tap GLO','spin PRESET 1']
KOALA=LINK+['spin K2 2','expect host_mode 2','expect pads 1']
WHITE=[0,2,4,6,7,9,11,12,14,16,18,19,21,23,24,26]


class KoalaTests(unittest.TestCase):
    def test_all_64_pads_and_black_keys(self):
        cmds=KOALA+['tap HOME','out']
        for bank in range(4):
            cmds+=[f'expect pad_bank {bank}']
            for k in range(27):
                cmds+=[f'key {k} down',f'expect active {int(k in WHITE)}',f'key {k} up']
            cmds+=['tap OCT+','expect active 0']
        out=scenario(cmds+['out'])
        for st in ['90','80']:
            self.assertEqual([int(n,16) for n in re.findall('out '+st+' (..) ',out)],list(range(36,100)))

    def test_held_pad_changes_bank_and_layout(self):
        out=scenario(KOALA+['tap HOME','out','key 0 down','expect led_keys 1','tap OCT+','key 0 up',
             'key 0 down','press HOME','wait 700','release HOME','expect pads 0','expect active 0',
             'key 0 up','tap SEL','key 7 down','expect active 3','key 7 up','expect notes_on 0','out'])
        self.assertIn('out 80 24 00',out)
        self.assertIn('out 80 34 00',out)

    def test_clock_and_controls_persist_independently(self):
        out=scenario(KOALA+['spin K3 1','wait 700','tap SAVE','expect saves 1','reboot','wait 1500',
             'expect pads 1','expect clock_out 1','out','spin K1 1','tap PLAY','tap REC','tap FX',
             'spin SELECT 1','tap PLAY','out','tap GLO','spin PRESET 1','spin K2 -2',
             'expect host_mode 0','expect clock_out 0','expect knob_ch 0'])
        for event in ('B0 18 41','B0 1C 7F','B0 1D 7F','FA','FC'):
            self.assertIn('out '+event,out)
        self.assertNotIn('out BF ',out.replace('out BF 77 02','',1))

    @unittest.skipUnless(HOST.name.startswith('noct_host'),'USB-only')
    def test_reconnect(self):
        out=scenario(KOALA+['ble connect','tap HOME','out','key 0 down','key 0 up','ble disconnect',
            'wait 100','key 2 down','key 2 up','ble connect','wait 100','key 4 down','key 4 up','out'])
        self.assertIn('90 24 64 -> USB BLE',out)
        self.assertNotIn('90 25 64 -> USB BLE',out)
        self.assertIn('80 26 00 -> USB BLE',out)

    def test_no_double_clock_and_loss_resume(self):
        for a,b in [('USB','BLE'),('BLE','USB')]:
            scenario(['wait 1500','tap SEQ','midi USB FA 00 00']+
                [f'midi {a} F8 00 00',f'midi {b} F8 00 00','wait 21']*50+
                ['expect bpm10 1000','expect clock_port 0','expect gen_cursor 50','wait 650',
                 'expect clock_lost 1','expect active 0','midi BLE F8 00 00','expect gen_cursor 51',
                 'expect clock_port 1','expect clock_lost 0'])

    def test_trs_does_not_double_master_clock(self):
        scenario(KOALA+['spin K3 1','out']+['midi TRS F8 00 00','wait 18']*50+
                 ['expect clocks_out >45','expect clocks_out <52'])

    def test_master_ignores_seek_and_feedback(self):
        for host in (0,1,2):
            scenario(LINK+[f'spin K2 {host}','spin K3 1','tap PLAY','midi USB F2 20 00',
                 'midi USB BF 72 0A','midi USB BF 73 7D','midi USB BF 74 00','expect playing 1',
                 'expect gen_cursor <30','expect bpm10 1200','midi USB FC 00 00','expect playing 0'])

    def test_tempo_source_change_and_stale_pair(self):
        for port in ['USB','BLE']:
            scenario(['wait 800','midi USB BF 72 0A','midi USB BF 73 7D','expect bpm10 1405',
                'wait 5000']+[f'midi {port} F8 00 00','wait 23']*50+['expect bpm10 1000'])
        scenario(['wait 800','midi USB BF 72 0A','midi BLE BF 73 7D','expect bpm10 1200',
                  'wait 300','midi USB BF 73 7D','expect bpm10 1200'])

    def test_memory_keeps_held_notes_single(self):
        scenario(['wait 800','press SEL','key 7 down','key 11 down','key 14 down','release SEL',
                  'expect active 3','expect notes_out 3','key 7 up','key 11 up','key 14 up',
                  'expect active 0','key 7 down','expect active 3','key 7 up','expect notes_on 0'])

    def test_real_ble_codec_and_tx_pressure(self):
        le=(ROOT/'upstream/base/ble/midi/le_midi.c').read_text(encoding='utf8')
        radio=(ROOT/'upstream/base/device/radio.c').read_text(encoding='utf8')
        fixture=r"""
#include <stdint.h>
#include <string.h>
#include <assert.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
#define BLE_MIDI_CENTRAL 0
#define BLE_READY 2
#define RING_PUBLISH() ((void)0)
static u32 plat_lock(void){return 0;}
static void plat_unlock(u32 x){}
static u32 fm1_ms=100,ble_state=2,ble_tx_count,ble_rx_count;
static u8 ble_conn=1;
static int periph_ready(void){return 1;}
static int ble_midi_connected(void){return 1;}
static u32 remain_bytes=512;
#define ble_op_att_get_remain(p) (*(p)=remain_bytes)
static int send_back(u8 *buf,int len);
#define SEND(h,a,b,n,o) send_back(b,n)
"""+radio[radio.index('#define BQ '):radio.index('static uint32_t ble_out_q')]+le[le.index('static int midi_len'):le.index('/* ---- MIDI out')]+le[le.index('static u32 remain_max;'):le.index('/* ---- ATT */')]+radio[radio.index('static uint32_t ble_out_q'):radio.index('/* ---- the stack */',radio.index('static uint32_t ble_out_q'))]+r"""
static int send_back(u8 *buf,int len){assert(len<=20);midi_parse(buf,len);return 0;}
int main(void){
    u32 p;
    u8 interleaved[]={128,128,144,36,100,129,248,37,100};
    midi_parse(interleaved,sizeof interleaved);
    assert(ble_midi_in(&p)&&p==0x64249009);
    assert(ble_midi_in(&p)&&p==0xF80F);
    assert(ble_midi_in(&p)&&p==0x64259009);
    u8 broken[]={128,128,248,1,2};
    midi_parse(broken,sizeof broken);
    assert(ble_midi_in(&p)&&p==0xF80F&&!ble_midi_in(&p));
    for(unsigned i=0;i<64;i++)ble_midi_tap(0x64009009|(i<<16));
    remain_bytes=0;ble_midi_drain();assert(!ble_tx_count);
    for(unsigned i=0;i<64;i++)ble_midi_tap(0x8008|(i<<16));
    ble_midi_tap(0x40B00B);ble_midi_tap(0xFC0F);
    remain_bytes=512;
    unsigned seen=0;
    for(int round=0;round<60;round++){
        ble_refill();ble_midi_drain();
        while(ble_midi_in(&p)){
            if(seen<64)assert(p==(0x64009009|(seen<<16)));
            else if(seen<128)assert(p==(0x8008|((seen-64)<<16)));
            else assert(p==(seen==128?0x40B00B:0xFC0F));
            seen++;
        }
    }
    assert(seen==130&&!bo_channels);
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as d:
            src=Path(d)/'ble.c'
            exe=Path(d)/('ble.exe' if os.name=='nt' else 'ble')
            src.write_text(fixture,encoding='utf8')
            cc=os.environ.get('CC','cc')
            subprocess.run(([cc] if os.name=='nt' else shlex.split(cc))+['-std=c11','-O2',str(src),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)


if __name__=='__main__':
    unittest.main(verbosity=2)
