/* SPDX-License-Identifier: MPL-2.0
 * NOCT 0.2: one MIDI preset, invariant keyboard routing, no background flash writes.
 * Uses CTL-1/fm1-base's key sensing and pixel renderer under MPL-2.0.
 */
#define K_BG RGB(10,14,25)
enum { PAGE_DAW, PAGE_CHORD, PAGE_GEN, PAGE_FEEL, PAGE_STYLE, PAGE_ARP, PAGE_SYNC, PAGE_LINK, PAGE_COUNT };
static const char *const PAGE_NAME[PAGE_COUNT]={"DAW","CHORDS","COMPOSE","RHYTHM","STYLE","ARP","SYNC","LINK"};
#define K_PANEL RGB(19,25,43)
#define K_LINE RGB(39,48,70)
#define K_DIM RGB(135,150,177)
#define K_TEXT RGB(229,237,246)
#define K_HOT RGB(255,166,77)
#define K_MINT RGB(119,235,207)
static const char *const ARP_NAME[NARP]={"UP","DOWN","UP-DOWN","RANDOM","PLAYED","CONVERGE","PEDAL"};
static const char *const RATE_NAME[NRATE]={"1/4","1/8","1/8T","1/16","1/16T","1/32"};
static const uint8_t WHITE_K[16]=PLAT_WHITE_KEYS;
static const uint8_t BANK_BUTTON[4]={B_SEL,B_ARP,B_SEQ,B_EDIT};
static const uint16_t BANK_COLOR[4]={K_MINT,RGB(194,164,255),K_HOT,RGB(255,154,199)};
static struct {
    uint32_t btn,keys,down,heard[4],sig[4],frame,touch_until,msg_until,save_t;
    uint8_t key_note[NKEYS][MAX_VOICING],key_count[NKEYS],key_vel[NKEYS],key_arp[NKEYS];
    uint8_t playing,sustain,dirty,arp_used,fx_used,save_done,seq_used,glo_used,fx_on,page;
    uint8_t tempo_hi,tempo_pending,tempo_port,pad_bank;
    uint32_t tempo_at,learn_held,pad_at[16],pad_buttons;
    uint8_t last_pad;
    int8_t touched;
    int32_t master_raw;
    int16_t master_sent;
    char last[40],message[40];
    uint32_t saves,seq_t,arp_t,home_t,saved_until;
    uint32_t heard_sustained[4],led_buttons,led_keys,led_dim_buttons,led_dim_keys;
    uint8_t heard_pedal;
    uint8_t revoicing;
    uint8_t sel_used,sel_toggle_off;
    /* 0.8: strummed chords (voices still waiting, per key), the MEMORY chord being learned, tap tempo */
    volatile uint8_t key_pending[NKEYS];
    uint32_t key_t0[NKEYS];
    volatile uint8_t strum_any;
    uint8_t learn[MAX_VOICING],learn_n;
    uint8_t glo_tap,tap_n;
    uint32_t glo_t,tap_last,tap_iv[4],edit_t;
} ui;
static uint8_t noct_recording;
static uint32_t noct_transition;
static int ui_sounding(int note)
{return bus_sounding(note) || ((ui.heard[note>>5]|ui.heard_sustained[note>>5])>>(note&31)&1u);}
#define touch_live touch_is_on()
static char *put_s(char *b,const char *s){while(*s)*b++=*s++;*b=0;return b;}
static char *put_u(char *b,uint32_t n){char t[12];int k=0;do{t[k++]=(char)('0'+n%10u);n/=10u;}while(n);while(k)*b++=t[--k];*b=0;return b;}
static uint32_t pkt3(uint32_t st,uint32_t a,uint32_t b){return(st>>4)|st<<8|a<<16|b<<24;}
static void play(uint32_t st,uint32_t a,uint32_t b){ctl_send(pkt3(st|proj.chan,a,b),TO_USB|TO_BLE);}
static void noct_control(uint32_t a,uint32_t b){ctl_send(pkt3(0xBFu,a,b),TO_USB|TO_BLE);}
/* The DAW-page knobs and MASTER: channel 16 for the DAW scripts, or channel 1 for apps that listen on one channel. */
static void knob_control(uint32_t a,uint32_t b){ctl_send(pkt3((KOALA || proj.knob_ch)?0xB0u:0xBFu,a,b),TO_USB|TO_BLE);}
/* Start from the UI thread only. Transport callbacks, clock and note
 * interrupts must never compose a phrase under the interrupt lock. */
static int prepare_take(void)
{
    if(PADS || generator.running || !generator_start_take())return 0;
    ui.dirty=1;
    return 1;
}
/* PLAY: DAW mode asks the script (CC110/111 on channel 16); APPS mode sends MIDI Start / Stop, which apps such as
 * Koala Sampler follow, and starts the local transport from the top. */
static void transport_out(int on)
{
    int fresh=on && generator.enabled && prepare_take();
    if(proj.host_mode){realtime_send(on?0xFAu:0xFCu);engine_transport(on,on);}
    else{engine_transport(on,fresh);noct_control(on?110:111,127);}
}
static void say(const char *a,const char *b)
{
    uint32_t n=0;
    while(a && *a && n<sizeof ui.message-1u)ui.message[n++]=*a++;
    if(b && n<sizeof ui.message-1u)ui.message[n++]=' ';
    while(b && *b && n<sizeof ui.message-1u)ui.message[n++]=*b++;
    ui.message[n]=0;
    ui.msg_until=plat_ms()+800u;
    if(ann_on())ann_say(ui.message,0,ANN_NOW);
}
void ui_say(const char *a,const char *b){say(a,b);}
int ui_dirty(void){return ui.dirty;}
static void key_up(int k)
{
    int i;
    if(!(ui.down>>k&1u))return;
    uint32_t f=plat_lock();
    for(i=0;i<ui.key_count[k];i++){
        if(ui.key_arp[k])arp_release(ui.key_note[k][i]);
        else if(!(ui.key_pending[k]>>i&1u))bus_off(ui.key_note[k][i]);   /* a strum voice not yet started */
    }
    ui.key_pending[k]=0;
    ui.key_count[k]=0;
    ui.down&=~(1u<<k);ui.learn_held&=~(1u<<k);
    plat_unlock(f);
}
/* SEL held: the keys build the MEMORY chord (played as single notes while learning). */
static int learn_key(int k,int n,uint32_t vel)
{
    int i;
    for(i=0;i<ui.learn_n && ui.learn[i]!=n;i++);
    if(i==ui.learn_n && ui.learn_n<MAX_VOICING)ui.learn[ui.learn_n++]=(uint8_t)n;
    ui.sel_used=1;ui.learn_held|=1u<<k;
    ui.down|=1u<<k;ui.key_vel[k]=(uint8_t)vel;ui.key_arp[k]=0;ui.key_pending[k]=0;
    ui.key_note[k][0]=(uint8_t)n;ui.key_count[k]=1;
    bus_on(n,vel);
    put_u(put_s(ui.last,"LEARN "),(uint32_t)ui.learn_n);
    return 1;
}
static void key_down(int k,uint32_t vel)
{
    int n=53+k+12*proj.octave,i;
    if(k<0||k>=NKEYS||n<0||n>127)return;
    if(!PADS && !ui.revoicing && !(ui.pad_buttons>>B_SEQ&1u) && (plat_buttons()>>B_SEQ&1u)){GEN_ROOT=(uint8_t)clamp(53+k,0,115);ui.seq_used=1;ui.dirty=1;generator_regenerate();return;}
    key_up(k);
    uint32_t f=plat_lock();
    if(!PADS && !ui.revoicing && !(ui.pad_buttons>>B_SEL&1u) && (plat_buttons()>>B_SEL&1u)){learn_key(k,n,vel);plat_unlock(f);return;}
    ui.down|=1u<<k;ui.key_vel[k]=(uint8_t)vel;
    if(PADS){
        /* Store the actual note per key. A bank change cannot redirect Note Off. */
        for(i=0;i<16 && WHITE_K[i]!=k;i++);
        if(i==16){ui.down&=~(1u<<k);plat_unlock(f);return;}
        n=36+16*ui.pad_bank+i;
        ui.pad_at[i]=plat_ms();ui.last_pad=(uint8_t)(i+1);
        ui.key_note[k][0]=(uint8_t)n;ui.key_count[k]=1;
        ui.key_arp[k]=ui.key_pending[k]=0;
        bus_on(n,vel);plat_unlock(f);return;
    }
    ui.key_count[k]=(uint8_t)note_voicing(n,ui.key_note[k]);
    ui.key_arp[k]=proj.arp_on;ui.key_pending[k]=0;
    for(i=0;i<ui.key_count[k];i++){
        if(proj.arp_on)arp_press(ui.key_note[k][i]);
        else if(i && STRUM_MS[proj.chord_strum%NSTRUMS])ui.key_pending[k]|=(uint8_t)(1u<<i);
        else bus_on(ui.key_note[k][i],vel);
    }
    if(ui.key_pending[k]){ui.key_t0[k]=plat_ms();ui.strum_any=1;}
    plat_unlock(f);
    put_u(put_s(ui.last,"NOTE "),(uint32_t)n);
}
/* The 1 kHz timer: start strummed voices on time, low to high. */
static void strum_tick(void)
{
    if(!ui.strum_any)return;
    uint32_t now=plat_ms(),step=STRUM_MS[proj.chord_strum%NSTRUMS];int any=0;
    for(int k=0;k<NKEYS;k++)if(ui.key_pending[k]){
        for(int i=1;i<ui.key_count[k];i++)if((ui.key_pending[k]>>i&1u) && now-ui.key_t0[k]>=(uint32_t)i*step){
            ui.key_pending[k]&=(uint8_t)~(1u<<i);
            bus_on(ui.key_note[k][i],ui.key_vel[k]);
        }
        any|=ui.key_pending[k]!=0;
    }
    ui.strum_any=(uint8_t)any;
}
static void all_keys_up(void){int i;for(i=0;i<NKEYS;i++)key_up(i);}
static void heard_clear(void)
{memset(ui.heard,0,sizeof ui.heard);memset(ui.heard_sustained,0,sizeof ui.heard_sustained);ui.heard_pedal=0;}
static void sustain_set(int on)
{ui.sustain=(uint8_t)!!on;bus_sustain(on);play(0xB0u,64,on?127:0);}
static void panic(void)
{
    all_keys_up();engine_panic();sustain_set(0);heard_clear();play(0xB0u,120,0);play(0xB0u,123,0);
    if(!PADS && proj.gen_split)for(uint32_t ch=1;ch<=2u;ch++){ctl_send(pkt3(0xB0u|ch,120,0),TO_USB|TO_BLE);ctl_send(pkt3(0xB0u|ch,123,0),TO_USB|TO_BLE);}
    ui.sustain=0;put_s(ui.last,"ALL NOTES OFF");
}
static void revoice(int octave_delta,int arp_toggle)
{
    uint32_t flags=plat_lock(),held=ui.down;uint8_t velocity[NKEYS];int i;
    memcpy(velocity,ui.key_vel,sizeof velocity);
    held&=~ui.learn_held;
    for(i=0;i<NKEYS;i++)if(held>>i&1u)key_up(i);
    arp_clear();
    proj.octave=(int8_t)clamp(proj.octave+octave_delta,-3,3);
    if(arp_toggle){proj.arp_on=(uint8_t)!proj.arp_on;if(proj.arp_on)CHORD_ON=0;}
    ui.revoicing=1;
    for(i=0;i<NKEYS;i++)if(held>>i&1u)key_down(i,velocity[i]);
    ui.revoicing=0;
    ui.dirty=1;plat_unlock(flags);
    /* Composition is prepared outside the keyboard/timer critical section. */
    if(octave_delta)generator_regenerate();
}
static void chord_enable(int on)
{
    uint32_t flags=plat_lock();
    CHORD_ON=(uint8_t)!!on;
    if(on)proj.arp_on=0;
    revoice(0,0);plat_unlock(flags);
}
static void touch_apply(void)
{
    all_keys_up();touch_on(0);
    touch_curve(proj.vel_curve);touch_sens(proj.at_sens);
    if(proj.touch)touch_on(1);
}
static void input_keys(void)
{
    uint32_t keys=plat_keys(),changed=keys^ui.keys;int k;
    ui.keys=keys;
    for(k=0;k<NKEYS;k++)if(changed>>k&1u){
        if(touch_live && touch_sensed((uint32_t)k))continue;
        if(keys>>k&1u){uint32_t v=proj.touch?touch_vel_contact((uint32_t)k):0;key_down(k,v?v:proj.vel);}
        else key_up(k);
    }
    if(touch_live){
        touch_ev_t e;
        while(touch_take(&e)){
            if(e.type==TOUCH_PRESS)key_down(e.key,proj.touch?e.vel:proj.vel);
            else key_up(e.key);
        }
        touch_update();
    }
}
static void midi_in(void)
{
    uint32_t pkt;int port,budget=64;
    /* A sustained feedback flood must not starve key releases or encoder scans. */
    while(budget-- && plat_midi_in(&pkt,&port)){
        uint32_t st=(pkt>>8)&255u,n=(pkt>>16)&127u,v=(pkt>>24)&127u;
        /* Filter clock before TRS thru too, or the phone hears two masters. */
        if((st==0xF2u || st==0xF8u || st==0xFAu || st==0xFBu || st==0xFCu)
           && !clock_accept(port,st))continue;
        if(PADS && port==PORT_TRS && st<0xF0u)continue;
        if(port==PORT_TRS)ctl_send(pkt&~0xF0u,TO_USB|TO_BLE);
        /* No USB/BLE feedback echo and no synth queue in this MIDI-only app. */
        if(st>=0xF8u){
            if(st==0xFAu && generator.enabled)prepare_take();
            engine_midi_clock(st);
            if(st==0xFAu || st==0xFBu)ui.playing=1;
            if(st==0xFCu){ui.playing=0;heard_clear();if(ui.sustain)sustain_set(0);}
            continue;
        }
        if(st==0xF2u){engine_song_position(n|(v<<7));continue;}
        if(st==0xBFu){
            if(proj.host_mode!=HOST_DAW)continue;
            if(n>=114u && n<=116u && (CLOCK_SEND ||
                (arp_engine.have_clock && plat_ms()-arp_engine.last_clock<500u && port!=arp_engine.clock_port)))continue;
            if(n>=20u&&n<=23u)proj.val[0][n-20u]=(uint8_t)v;
            if(n>=24u&&n<=27u)proj.val[1][n-24u]=(uint8_t)v;
            if(n==113u)ui.fx_on=(uint8_t)!!v;
            if(n==114u){ui.tempo_hi=(uint8_t)v;ui.tempo_pending=1;ui.tempo_port=(uint8_t)port;ui.tempo_at=plat_ms();}
            if(n==115u && ui.tempo_pending && port==ui.tempo_port && plat_ms()-ui.tempo_at<250u){
                uint32_t value=((uint32_t)ui.tempo_hi<<7)|v,f=plat_lock();
                if(value>=200u && value<=9990u){engine_tempo(value);arp_engine.daw_tempo_valid=1;arp_engine.tempo_port=(uint8_t)port;arp_engine.tempo_at=plat_ms();}
                plat_unlock(f);ui.tempo_pending=0;
            }
            if(n==116u){
                int was_running=arp_engine.remote_running;
                engine_feedback(v!=0);
                ui.playing=(uint8_t)!!v;
                if(!v && was_running){heard_clear();if(ui.sustain)sustain_set(0);}
            }
            if(n==117u)noct_recording=(uint8_t)!!v;
            continue;
        }
        if((st&15u)!=(PADS?9u:proj.chan))continue;
        uint32_t bit=1u<<(n&31u);
        if((st&0xF0u)==0x90u && v){
            ui.heard[n>>5]|=bit;ui.heard_sustained[n>>5]&=~bit;
            visual_last_note=(uint8_t)n;visual_note_serial++;
        }
        if((st&0xF0u)==0x80u || ((st&0xF0u)==0x90u&&!v)){
            if(ui.heard_pedal && (ui.heard[n>>5]&bit))ui.heard_sustained[n>>5]|=bit;
            ui.heard[n>>5]&=~bit;
        }
        if((st&0xF0u)==0xB0u && n==64u){
            ui.heard_pedal=(uint8_t)(v>=64u);
            if(!ui.heard_pedal)memset(ui.heard_sustained,0,sizeof ui.heard_sustained);
        }
        if((st&0xF0u)==0xB0u && (n==120u||n==123u))heard_clear();
    }
}
static void save_now(void)
{
    ui.save_done=1;
    if(ui.down||ui.playing||arp_engine.count||generator.running||ui.sustain){say("RELEASE KEYS", "STOP BEFORE SAVE");return;}
    if(plat_ms()<ui.touch_until){say("KNOB ACTIVE","WAIT 1S THEN SAVE");return;}
    if(project_save()==0){ui.dirty=0;ui.saves++;ui.saved_until=plat_ms()+600u;say("SETTINGS SAVED",0);}
    else say("FLASH SAVE FAILED",0);
}
static void save_if_idle(void)
{if(!ui.save_done && (ui.btn>>B_SAVE&1u) && plat_ms()-ui.save_t>=1000u)save_now();}
static void local_tempo(int delta)
{
    uint32_t f=plat_lock();engine_tempo((uint32_t)clamp((int32_t)proj.bpm10+delta,200,9990));plat_unlock(f);
    if(!proj.host_mode){noct_control(114,proj.bpm10>>7);noct_control(115,proj.bpm10&127u);}ui.dirty=1;
}
static void cycle_clock(void)
{uint32_t f=plat_lock();proj.clock=(uint8_t)((proj.clock+1)%NCLK);clock_reset_source();plat_unlock(f);say("SYNC",proj.clock==CLK_AUTO?"AUTO":proj.clock==CLK_EXT?"EXTERNAL":"INTERNAL");ui.page=PAGE_SYNC;}
/* GLO on the SYNC page: tap tempo (average of the last four taps, sent to the DAW like any BPM change). */
static void tap_tempo(uint32_t t)
{
    if(ui.tap_n && t-ui.tap_last>=2000u)ui.tap_n=0;
    if(ui.tap_n){
        for(int i=3;i>0;i--)ui.tap_iv[i]=ui.tap_iv[i-1];
        ui.tap_iv[0]=t-ui.tap_last;
    }
    ui.tap_last=t;
    if(ui.tap_n<5u)ui.tap_n++;
    if(ui.tap_n>=2u){
        uint32_t sum=0,count=ui.tap_n-1u;char text[16],*p;
        for(uint32_t i=0;i<count;i++)sum+=ui.tap_iv[i];
        if(sum){
            int target=(int)(600000u*count/sum);
            local_tempo(clamp(target,200,9990)-(int)proj.bpm10);
            p=put_u(text,proj.bpm10/10u);p=put_s(p,".");put_u(p,proj.bpm10%10u);
            say("TAP",text);
        }
    }else say("TAP TEMPO","KEEP TAPPING GLO");
}
static void chord_learned(void)
{
    int low=127,n=ui.learn_n;uint8_t sorted[MAX_VOICING];
    for(int i=0;i<n;i++)sorted[i]=ui.learn[i];
    for(int i=1;i<n;i++)for(int j=i;j>0 && sorted[j-1]>sorted[j];j--){uint8_t t=sorted[j];sorted[j]=sorted[j-1];sorted[j-1]=t;}
    low=sorted[0];
    memset(proj.custom,0,sizeof proj.custom);
    for(int i=0;i<n;i++)proj.custom[i]=(uint8_t)clamp(sorted[i]-low,0,36);
    proj.custom_n=(uint8_t)n;CHORD_TYPE=CH_CUSTOM;ui.dirty=1;
}
static void pad_layout(int keys)
{
    if(!KOALA || proj.koala_keys==keys)return;
    uint32_t f=plat_lock();
    all_keys_up();engine_panic();generator.enabled=0;heard_clear();
    if(ui.sustain)sustain_set(0);
    memset(ui.pad_at,0,sizeof ui.pad_at);ui.last_pad=0;
    proj.koala_keys=(uint8_t)keys;ui.dirty=1;plat_unlock(f);
}
static void live_bank(int bank)
{
    ui.pad_bank=(uint8_t)clamp(bank,0,3);
    memset(ui.pad_at,0,sizeof ui.pad_at);ui.last_pad=0;
    ui.page=PAGE_DAW;ui.msg_until=0;
}
static void button_down(int b)
{
    if(PADS){
        /* Own both edges, including when a layout change occurs mid-press. */
        for(int i=0;i<4;i++)if(b==BANK_BUTTON[i]){
            ui.pad_buttons|=1u<<b;live_bank(i);return;
        }
        if(b==B_OCTDN || b==B_OCTUP){
            live_bank((int)ui.pad_bank+(b==B_OCTUP?1:-1));return;
        }
    }
    switch(b){
    case B_SEL:
        ui.sel_used=0;ui.learn_n=0;
        /* SEL from another page opens the active chord mode. Only a second
         * unmodified press on CHRD is an explicit request to turn it off. */
        ui.sel_toggle_off=(uint8_t)(CHORD_ON && ui.page==PAGE_CHORD);
        ui.page=PAGE_CHORD;
        break;
    case B_ARP:ui.arp_used=0;ui.arp_t=plat_ms();ui.page=PAGE_ARP;break;
    case B_SEQ:
        ui.seq_used=(uint8_t)!!(ui.btn>>B_FX&1u);
        ui.seq_t=plat_ms();ui.page=PAGE_GEN;break;
    case B_GLO:ui.glo_used=0;ui.glo_tap=(uint8_t)(ui.page==PAGE_SYNC);ui.glo_t=plat_ms();break;
    case B_EDIT:ui.edit_t=plat_ms();break;
    case B_FX:
        ui.fx_used=0;
        if(!PADS && (ui.btn>>B_SEQ&1u)){
            ui.seq_used=ui.fx_used=ui.dirty=1;
            ui.page=PAGE_GEN;
            proj.gen_policy^=GEN_LOCKED;
            generator.prepared=0;
            say("COMPOSE",GEN_FRESH?"FRESH ON START":"LOCKED");
        }
        break;
    case B_SAVE:ui.save_t=plat_ms();ui.save_done=0;break;
    case B_HOME:ui.home_t=plat_ms();break;
    case B_PLAY:
        if(ui.btn>>B_GLO&1u){
            ui.glo_used=1;cycle_clock();
        }else{/* APPS: PLAY is always the shared transport (a local preview restarts in time with the app) */
            ui.playing=(uint8_t)(proj.host_mode?!ui.playing:!(ui.playing || (generator.preview && generator.running)));transport_out(ui.playing);if(!ui.playing){heard_clear();if(ui.sustain)sustain_set(0);}}
        break;
    case B_REC:
        if(ui.btn>>B_FX&1u){ui.fx_used=1;panic();}
        else if(KOALA){knob_control(28,127);knob_control(28,0);}
        else{noct_recording=!noct_recording;noct_control(112,127);}
        break;
    case B_ENV:
        if(!PADS && (ui.btn>>B_ARP&1u)){ui.arp_used=1;proj.arp_latch=!proj.arp_latch;arp_latch_changed();ui.dirty=1;say("ARP HOLD",proj.arp_latch?"ON":"OFF");}
        else if(ui.btn>>B_GLO&1u){ui.glo_used=1;proj.touch=!proj.touch;touch_apply();ui.dirty=1;{char v[12];put_u(put_s(v,"FIXED "),proj.vel);say("VELOCITY",proj.touch?"SENSED":v);}}
        else sustain_set(1);
        break;
    case B_LFO:engine_mod(1);break;
    case B_OCTDN:revoice(-1,0);break;
    case B_OCTUP:revoice(1,0);break;
    default:break;
    }
}
static void button_up(int b)
{
    if(ui.pad_buttons>>b&1u){ui.pad_buttons&=~(1u<<b);return;}
    if(PADS && (b==B_SEL || b==B_ARP || b==B_SEQ || b==B_EDIT))return;
    switch(b){
    case B_ARP:if(!ui.arp_used && plat_ms()-ui.arp_t<350u){revoice(0,1);say("ARPEGGIATOR",proj.arp_on?"ON":"OFF");}break;
    case B_FX:if(!ui.fx_used && KOALA){knob_control(29,127);knob_control(29,0);break;}
        if(!ui.fx_used){noct_control(113,127);ui.fx_on=!ui.fx_on;say("DAW FX",ui.fx_on?"ON":"BYPASS");}break;
    case B_ENV:if(ui.sustain)sustain_set(0);break;
    case B_LFO:engine_mod(0);break;
    case B_SAVE:if(!ui.save_done)save_now();break;
    case B_SEL:{
        int on=ui.sel_used || !ui.sel_toggle_off,learned=ui.learn_n>=2u;
        if(learned)chord_learned();
        ui.learn_n=0;
        if(CHORD_ON!=(uint8_t)on || learned)chord_enable(on);
        ui.page=PAGE_CHORD;
        if(learned)say("CHORD MEMORY","LEARNED");
        else say("CHORDS",CHORD_ON?CHORD_NAME[CHORD_TYPE]:"OFF");
        break;
    }
    case B_HOME:
        ui.page=PAGE_DAW;
        if(KOALA){
            if(plat_ms()-ui.home_t>=600u)pad_layout(!proj.koala_keys);
            ui.msg_until=0;break;
        }
        if(plat_ms()-ui.home_t>=600u){KNOB_MAP=!KNOB_MAP;ui.dirty=1;}
        say(KNOB_MAP?"MIDI MAP":"DAW MIXER","HOLD HOME TO SWITCH");break;
    case B_SEQ:
        if(!ui.seq_used && plat_ms()-ui.seq_t<350u){
            prepare_take();
            generator_toggle();ui.page=PAGE_GEN;
            say("GENERATOR",generator.enabled?(GEN_FRESH?"FRESH":"LOCKED"):"OFF");
        }break;
    case B_EDIT:
        ui.dirty=1;ui.page=PAGE_GEN;
        if(ui.btn>>B_SEQ&1u){ui.seq_used=1;say("PHRASE",generator_undo()?"UNDO":"NO HISTORY");}
        else if(plat_ms()-ui.edit_t>=600u){generator_new_seed(1);say("NEW HARMONY",harmony_now());}
        else{generator_new_seed(0);say("NEW TAKE",generator.running?"NEXT BAR":"READY");}
        break;
    case B_GLO:
        if(ui.glo_used)break;
        if(ui.glo_tap)tap_tempo(ui.glo_t);
        else{ui.page=PAGE_SYNC;say("SYNC","GLO AGAIN: TAP");}
        break;
    default:break;
    }
}
/* Every visible page has four direct parameters. HOME always restores DAW CCs. */
static void page_knob(int page,int i,int delta)
{
    int compose=0,voice=0,revoice_keys=0;uint32_t f=plat_lock();
    if(page==PAGE_CHORD){
        if(PADS){plat_unlock(f);return;}
        if(i==0){CHORD_TYPE=(uint8_t)clamp(CHORD_TYPE+delta,0,NCHORDS-1);voice=1;}
        if(i==1){proj.chord_voicing=(uint8_t)clamp(proj.chord_voicing+delta,0,NVOICINGS-1);revoice_keys=1;}
        if(i==2)proj.chord_strum=(uint8_t)clamp(proj.chord_strum+delta,0,NSTRUMS-1);
        if(i==3){proj.key_scale=(uint8_t)clamp(proj.key_scale+delta,0,1);revoice_keys=1;}
    }else if(page==PAGE_GEN){
        if(i==0)proj.gen_mode=(uint8_t)clamp(proj.gen_mode+delta,0,NGMODES-1);
        if(i==1){GEN_SCALE=(uint8_t)clamp(GEN_SCALE+delta,0,NGSCALES-1);revoice_keys=1;}
        if(i==2){GEN_ROOT=(uint8_t)clamp(GEN_ROOT+delta,24,96);revoice_keys=1;}
        if(i==3){
            int slot=clamp((GEN_IS_JAM?-1:(int)proj.gen_progression)+delta,-1,NPROGS);
            proj.gen_policy=(proj.gen_policy&GEN_LOCKED)|(slot<0?GEN_JAM:0);
            proj.gen_progression=(uint8_t)(slot<0?0:slot);
        }
        compose=1;
    }else if(page==PAGE_FEEL){
        if(i==0)GEN_DENSITY=(uint8_t)clamp(GEN_DENSITY+delta,0,16);
        if(i==1)GEN_GATE=(uint8_t)clamp(GEN_GATE+delta,10,100);
        if(i==2)proj.gen_swing=(uint8_t)clamp(proj.gen_swing+delta,0,NSWING-1);
        if(i==3)proj.human=(uint8_t)clamp(proj.human+delta*2,0,40);
        compose=1;
    }else if(page==PAGE_STYLE){
        if(i==0)proj.gen_style=(uint8_t)clamp(proj.gen_style+delta,0,NSTYLES-1);
        if(i==1)proj.gen_color=(uint8_t)clamp(proj.gen_color+delta,0,NCOLORS-1);
        if(i==2)GEN_OCTAVES=(uint8_t)clamp(GEN_OCTAVES+delta,1,3);
        if(i==3)proj.gen_melody=(uint8_t)clamp(proj.gen_melody+delta,0,NMELODY-1);
        compose=1;
    }else if(page==PAGE_ARP){
        if(i==0)proj.arp_rate=(uint8_t)clamp(proj.arp_rate+delta,0,NRATE-1);
        if(i==1)proj.arp_mode=(uint8_t)clamp(proj.arp_mode+delta,0,NARP-1);
        if(i==2)proj.arp_oct=(uint8_t)clamp(proj.arp_oct+delta,1,3);
        if(i==3)proj.arp_gate=(uint8_t)clamp(proj.arp_gate+delta*5,10,100);
    }else if(page==PAGE_SYNC){
        if(i==0){proj.clock=(uint8_t)clamp(proj.clock+delta,0,NCLK-1);clock_reset_source();}
        if(i==1){plat_unlock(f);local_tempo(delta*10);return;}
        if(i==2){
            /* VELOCITY: below 1 is SENSED (velocity from the keys); turning up from SENSED returns to fixed */
            int touch=proj.touch;
            if(touch && delta>0)proj.touch=0;
            else if(!touch && delta<0 && proj.vel+delta<1){proj.vel=1;proj.touch=1;}
            else if(!touch)proj.vel=(uint8_t)clamp(proj.vel+delta,1,127);
            if(proj.touch!=touch){plat_unlock(f);touch_apply();ui.dirty=1;ui.msg_until=0;return;}
        }
        if(i==3){
            int split=proj.gen_split;
            proj.gen_split=(uint8_t)clamp(proj.gen_split+delta,0,1);
            /* parts already sounding stop on the channel they started on */
            if(split!=proj.gen_split){plat_unlock(f);{uint32_t g=plat_lock();generator_chord_off();generator_bass_off();plat_unlock(g);}ui.dirty=1;ui.msg_until=0;return;}
        }
    }
    else if(page==PAGE_LINK){
        if(i==0){
            /* BLUETOOTH: on starts the radio and advertises as "FM-1"; off ends every link */
            int off=proj.ble_off;
            proj.ble_off=(uint8_t)clamp(proj.ble_off-delta,0,1);
            if(off!=proj.ble_off){plat_unlock(f);plat_ble_enable(!proj.ble_off);ui.dirty=1;ui.msg_until=0;return;}
        }
        if(i==1){
            int next=clamp(proj.host_mode+delta,0,HOST_KOALA);
            if(next!=proj.host_mode){
                if(ui.playing && proj.host_mode)transport_out(0);
                ui.playing=noct_recording=ui.fx_on=0;
                all_keys_up();engine_panic();if(ui.sustain)sustain_set(0);heard_clear();
                generator.enabled=0;engine_transport(0,0);
                proj.host_mode=(uint8_t)next;
                clock_reset_source();arp_engine.daw_tempo_valid=ui.tempo_pending=0;
                ui.pad_bank=ui.last_pad=0;proj.koala_keys=0;memset(ui.pad_at,0,sizeof ui.pad_at);
                if(!next)noct_control(119,2);
            }
        }
        if(i==2){
            uint8_t *send=KOALA?&proj.koala_send:&proj.clock_out;
            int was=*send;
            *send=(uint8_t)clamp(was+delta,0,1);
            if(*send!=was){clock_reset_source();arp_engine.daw_tempo_valid=ui.tempo_pending=0;}
        }
        if(i==3 && KOALA)pad_layout(delta>0);
        else if(i==3)proj.knob_ch=(uint8_t)clamp(proj.knob_ch+delta,0,1);
    }
    plat_unlock(f);
    if(voice)chord_enable(1);
    else if(!PADS && revoice_keys && (page==PAGE_CHORD || proj.key_scale || (CHORD_ON && CHORD_TYPE>=CH_KEY && CHORD_TYPE<=CH_KEY7)))revoice(0,0);
    if(compose)generator_regenerate();
    ui.dirty=1;ui.msg_until=0;
}
static void input(void)
{
    uint32_t btn=plat_buttons(),changed=btn^ui.btn;int i,sel_edit=0;int32_t e,turns[NE];
    /* Snapshot turns before handling button release, so a final detent in
     * the release scan still counts as editing, never as a second toggle. */
    for(i=0;i<NE;i++){
        turns[i]=plat_enc(i);
        if(turns[i] && i>=EN_K1 && i<=EN_K4)sel_edit=1;
    }
    ui.btn=btn;
    for(i=0;i<NB;i++)if(changed>>i&1u){
        if(btn>>i&1u)button_down(i);
        else{
            if(i==B_SEL && sel_edit)ui.sel_used=1;
            button_up(i);
        }
    }
    if((btn>>B_SEL&1u) && sel_edit)ui.sel_used=1;
    input_keys();midi_in();
    for(i=0;i<NKNOBS;i++)if((e=turns[EN_K1+i])!=0){
        if(btn>>B_ARP&1u)ui.arp_used=1;
        if(btn>>B_SEQ&1u)ui.seq_used=1;
        if(ui.page!=PAGE_DAW)page_knob(ui.page,i,e);
        else{
            int mode=(KOALA || KNOB_MAP)?1:0,value=clamp(proj.val[mode][i]+e,0,127);
            if(value!=proj.val[mode][i]){proj.val[mode][i]=(uint8_t)value;knob_control((mode?24u:20u)+(uint32_t)i,(uint32_t)value);}
        }
        ui.touched=(int8_t)i;ui.touch_until=plat_ms()+600u;
    }
    if((e=turns[EN_SELECT])!=0)local_tempo(e*10);
    if(PADS && turns[EN_ALGO])live_bank(ui.pad_bank+turns[EN_ALGO]);
    else if((e=turns[EN_ALGO])!=0){
        /* ALGORITHM: browse phrase variations #000-999 from any page (the knobs keep their own jobs). */
        char number[24],*q=number;
        generator_vary(e);ui.dirty=1;
        q=put_s(q,"#");if(GEN_VAR<100u)q=put_s(q,GEN_VAR<10u?"00":"0");q=put_u(q,GEN_VAR);q=put_s(q," ");
        {const composition_t *np=&generator.plan[generator.pending?generator.pending-1u:generator.active];
         q=put_s(q,MELODY_NAME[np->character%NMELODY]);q=put_s(q," ");put_s(q,FORM_NAME[np->form%NFORMS]);}
        say("PHRASE",number);
    }
    if((e=turns[EN_PRESET])!=0){
        if(PADS){
            int index=ui.page==PAGE_LINK?2:ui.page==PAGE_SYNC?1:0;
            index=clamp(index+e,0,2);
            ui.page=index==2?PAGE_LINK:index==1?PAGE_SYNC:PAGE_DAW;
        }else ui.page=(uint8_t)clamp(ui.page+e,0,PAGE_COUNT-1);
        ui.msg_until=0;
    }
    ui.master_raw+=((int32_t)plat_master()-ui.master_raw)/4;
    i=clamp(ui.master_raw*127/4000,0,127);
    if(i!=ui.master_sent && (i-ui.master_sent>1||ui.master_sent-i>1||i==0||i==127)){
        ui.master_sent=(int16_t)i;knob_control(7,(uint32_t)i);
    }
    save_if_idle();
}
static int lit(int port,int out){return plat_midi_ago(port,out)<120u;}
#include "midi_screen.c"
void ui_init(void)
{
    memset(&glow,0,sizeof glow);glow.page=255;
    memset(&ui,0,sizeof ui);ui.touched=-1;ui.master_raw=(int32_t)plat_master();
    ui.master_sent=(int16_t)clamp(ui.master_raw*127/4000,0,127);
    noct_recording=0;noct_transition=plat_ms()+500u;
    touch_on(0);touch_apply();lcd_fill(0,0,240,240,K_BG);
    if(!proj.host_mode)noct_control(119,2); /* Unified preset handshake; never selects a DAW. */
}
#include "lighting.c"
void ui_input_only(void){input();lighting_update();}
void ui_frame(void)
{
    input();noct_draw();
    lighting_update();
    ann_tick(plat_ms());ui.frame++;
}
