/* The same event engine is compiled by both firmware ports. */
static uint16_t ex16(const uint8_t *p){return p[0]|(uint16_t)p[1]<<8;}
static uint32_t ex32(const uint8_t *p){return ex16(p)|(uint32_t)ex16(p+2)<<16;}
static void ex_action(struct ksl_runtime *r,uint16_t c,bool down,const struct ksl_io *io){bool prior=r->extended.emitting;r->extended.emitting=true;io->action(io->context,c,down);r->extended.emitting=prior;}
static void ex_unicode_add(struct kse_runtime *e,uint8_t key,uint8_t mods){if(e->unicode_count<20)e->unicode[e->unicode_count++]=(struct ksl_stroke){key,mods};}
static void ex_text(struct ksl_runtime *r,const uint8_t *p,char c,uint8_t mods){
    struct ksl_output out;
    if(ksl_resolve(p,r->active,0x8000u|(unsigned char)c,0,false,&out))
        for(unsigned j=0;j<out.count;j++)ex_unicode_add(&r->extended,out.strokes[j].key,out.strokes[j].mods|mods);
}
static void ex_hex(struct ksl_runtime *r,const uint8_t *p,uint32_t value,unsigned digits,uint8_t mods,unsigned mode){
    for(int i=(int)digits-1;i>=0;i--){
        unsigned n=(value>>(i*4))&15;
        if(mode==3)ex_unicode_add(&r->extended,n<10?(n?29+n:39):4+n-10,mods);
        else if(mode==1&&n<10)ex_unicode_add(&r->extended,n?88+n:98,mods);
        else ex_text(r,p,n<10?'0'+n:'a'+n-10,mods);
    }
}
static void ex_unicode_value(struct ksl_runtime *r,const uint8_t *p,uint32_t c,unsigned mode,int64_t now,const struct ksl_io *io){
    struct kse_runtime *e=&r->extended;
    if(e->unicode_count||!c||c>0x10ffff||(c>=0xd800&&c<=0xdfff)||(mode==1&&c>0xffff))return;
    e->unicode_at=0;e->unicode_due=now;
    uint8_t locks=io->locks?io->locks(io->context):1;
    if((mode==0||mode==2)&&(locks&2))ex_unicode_add(e,57,0);
    if(mode==1&&!(locks&1))ex_unicode_add(e,83,0);
    if(mode==0){ex_text(r,p,'u',3);ex_hex(r,p,c,c>0xffff?6:4,0,mode);ex_unicode_add(e,44,0);}
    else if(mode==1){ex_unicode_add(e,87,4);ex_hex(r,p,c,4,4,mode);ex_unicode_add(e,0,0);}
    else if(mode==2){ex_unicode_add(e,0,64);ex_unicode_add(e,0,0);ex_text(r,p,'u',0);ex_hex(r,p,c,c>0xffff?6:4,0,mode);ex_unicode_add(e,40,0);}
    else {if(c>0xffff){c-=0x10000;ex_hex(r,p,0xd800+(c>>10),4,4,mode);ex_hex(r,p,0xdc00+(c&1023),4,4,mode);}else ex_hex(r,p,c,4,4,mode);ex_unicode_add(e,0,0);}
    if((mode==0||mode==2)&&(locks&2))ex_unicode_add(e,57,0);
    if(mode==1&&!(locks&1))ex_unicode_add(e,83,0);
}
void ksl_emit_unicode(struct ksl_runtime *r,const uint8_t *p,uint32_t c,int64_t now,const struct ksl_io *io){ex_unicode_value(r,p,c,3,now,io);}
bool ksl_text(struct ksl_runtime *r,const uint8_t *p,uint32_t c,int64_t now,const struct ksl_io *io){
    if(r->extended.unicode_count||r->extended.program_active)return false;
    if(!c)return true;
    ex_unicode_value(r,p,c,r->extended.unicode_mode[r->active],now,io);
    return true;
}
static void ex_unicode(struct ksl_runtime *r,const uint8_t *p,uint16_t code,int64_t now,uint8_t mods,const struct ksl_io *io){
    const uint8_t *v=kse_options(p);unsigned slot=code-KSE_UNICODE;if(slot>=v[2])return;
    const uint8_t *u=v+32+slot*8;uint32_t c=ex32(u),shift=ex32(u+4);if((mods&0x22)&&shift)c=shift;
    ex_unicode_value(r,p,c,r->extended.unicode_mode[r->active],now,io);
}
static uint16_t ex_hold_ms(const uint8_t *p,uint16_t code){
    uint16_t delay=ksl_tap_delay(p,code);
    return delay>10?delay:10;
}
static void ex_program_release(struct ksl_runtime *r,const struct ksl_io *io){
    struct kse_runtime *e=&r->extended;
    if(!e->program_held)return;
    uint16_t code=e->program_held;bool ch=e->program_character;
    e->program_held=0;e->program_character=false;
    if(ch)ksl_character_release(r,code,io);
    else ex_action(r,code,false,io);
}
// Pace leader outputs with the same non-blocking press/release cadence as macros.
static void ex_program_press(struct ksl_runtime *r,const uint8_t *p,uint16_t code,int64_t now,uint8_t mods,bool caps,const struct ksl_io *io){
    struct kse_runtime *e=&r->extended;
    if(code>=KSE_UNICODE&&code<KSE_UNICODE+KSE_UNICODE_COUNT){ex_unicode(r,p,code,now,mods,io);return;}
    if(ksl_character(code)){
        if(io->clear_weak)io->clear_weak(io->context);
        if(io->stroke){
            if(ksl_character_press(r,p,code,code,mods,caps,io)){
                e->program_held=code;e->program_character=true;e->program_due=now+ex_hold_ms(p,code);
            }
        } else {
            ksl_emit_character(p,r->active,code,mods,caps,io);
        }
        return;
    }
    if(ksl_shortcut(code)){
        code=ksl_shortcut_code(p,r->active,code);
        if(!code)return;
    }
    ex_action(r,code,true,io);
    e->program_held=code;e->program_character=false;e->program_due=now+ex_hold_ms(p,code);
}
static uint16_t ex_leader_canonical(const uint8_t *p,unsigned active,uint16_t c){
    c=kse_leader_tap(p,c);
    if(ksl_character(c)){
        struct ksl_output out;
        if(ksl_resolve(p,active,c,0,false,&out)&&!out.unicode&&out.count==1){
            uint8_t m=out.strokes[0].mods;
            if(!m)return out.strokes[0].key;
            if(m==2||m==32)return 0x0200u|out.strokes[0].key;
        }
    }
    return c;
}
static void ex_leader_set_feedback(struct kse_runtime *e,uint8_t result,uint8_t index,int64_t now){
    e->leader_result=result;e->leader_result_index=index;
    e->leader_feedback_start=now;e->leader_feedback_due=now+KSE_LEADER_FEEDBACK_MS;
}
static void ex_leader_clear_feedback(struct kse_runtime *e){
    e->leader_result=KSE_LEADER_RESULT_NONE;e->leader_result_index=0;e->leader_feedback_start=0;e->leader_feedback_due=0;
}
static void ex_leader_end(struct ksl_runtime *r,const uint8_t *p,int64_t now,uint8_t mods,bool caps,const struct ksl_io *io){
    struct kse_runtime *e=&r->extended;const uint8_t *v=kse_options(p);e->leader=false;
    bool strict=(v[1]&8)!=0;
    for(unsigned pass=0;pass<(strict?1u:2u);pass++){
        const uint8_t *l=v+32+v[2]*8;
        for(unsigned i=0;i<v[3];i++,l+=14){
            if(l[0]!=e->leader_count)continue;
            bool same=true;
            for(unsigned j=0;j<l[0];j++){
                uint16_t expected=ex16(l+2+j*2),actual=e->leader_keys[j];
                if(strict)same&=expected==actual;
                else if(!pass)same&=kse_leader_tap(p,expected)==actual;
                else same&=ex_leader_canonical(p,r->active,expected)==ex_leader_canonical(p,r->active,actual);
            }
            if(same){
                ex_leader_set_feedback(e,KSE_LEADER_RESULT_MATCHED,(uint8_t)i,now);
                ex_program_release(r,io);
                if(l[1]){e->program_active=true;e->program_at=kse_program(v,i);e->program_steps=l[1];e->text_remaining=0;e->program_due=now;}
                else {
                    e->program_active=true;e->program_steps=0;e->text_remaining=0;e->program_due=now;
                    ex_program_press(r,p,ex16(l+12),now,mods,caps,io);
                    if(!e->program_held)e->program_active=false;
                }
                e->leader_count=0;
                return;
            }
        }
    }
    e->leader_count=0;
    ex_leader_set_feedback(e,KSE_LEADER_RESULT_FAILED,0,now);
}
/* One edge per tick; delays never block input, split transport or lighting.
 * No macro slot, macro buffer, recursion, or persistent held keys are involved. */
static void ex_program_tick(struct ksl_runtime *r,const uint8_t *p,int64_t now,const struct ksl_io *io){
    struct kse_runtime *e=&r->extended;const uint8_t *v=kse_options(p);
    if(e->unicode_count||now<e->program_due||!e->program_active)return;
    if(e->program_held){
        ex_program_release(r,io);
        if(!e->program_steps&&!e->text_remaining){e->program_active=false;return;}
        e->program_due=now+10;
        return;
    }
    if(!e->program_steps&&!e->text_remaining){e->program_active=false;return;}
    e->program_due=now+10;
    if(!e->text_remaining){
        unsigned tag=v[e->program_at],value=ex16(v+e->program_at+1);e->program_at+=3;e->program_steps--;
        if(tag==1){ex_program_press(r,p,value,now,0,false,io);return;}
        if(tag==2){e->program_due=now+value;return;}
        e->text_remaining=value;
        if(!value)return;
    }
    unsigned used=0;uint32_t c=kse_utf8(v+e->program_at,e->text_remaining,&used);
    if(!c){e->program_active=false;e->program_steps=0;e->text_remaining=0;return;}
    e->program_at+=used;e->text_remaining-=used;
    if(c==9||c==10){ex_program_press(r,p,c==9?43:40,now,0,false,io);return;}
    struct ksl_output out;
    if(c<0x3000&&ksl_resolve(p,r->active,0x8000|c,0,false,&out)&&!out.unicode)
        ex_program_press(r,p,0x8000|c,now,0,false,io);
    else ex_unicode_value(r,p,c,e->unicode_mode[r->active],now,io);
}
static struct kse_edge *ex_edge(struct kse_runtime *e,unsigned pos){for(unsigned i=0;i<32;i++)if(!e->edges[i].used){e->edges[i]=(struct kse_edge){.pos=pos,.used=true};return &e->edges[i];}return NULL;}
static bool ex_exception(const uint8_t *v,const struct kse_runtime *e){
    const uint8_t *text=v+32+v[2]*8+v[3]*14+v[4]*2;unsigned start=0;
    for(unsigned i=0;i<=v[5];i++)if(i==v[5]||text[i]=='|'){unsigned n=i-start;if(n&&n<=e->text_len&&!memcmp(text+start,e->text+e->text_len-n,n))return true;start=i+1;}
    return false;
}
static bool ex_sentence_end(const uint8_t *v,char c){
    if(!c)return false;
    if(!(v[1]&32))return c=='.'||c=='!'||c=='?';
    const uint8_t *endings=v+32+v[2]*8+v[3]*14+v[4]*2+v[5];
    for(unsigned i=0;i<v[13];i++)if((char)endings[i]==c)return true;
    return false;
}
static bool ex_dyn_recordable(uint16_t code){
    return (code>=4&&code<=0x1fff)||ksl_character(code)||ksl_shortcut(code)||(code>=KSE_UNICODE&&code<KSE_UNICODE+KSE_UNICODE_COUNT);
}
static void ex_dyn_stop_record(struct kse_runtime *e){
    if(!e->dyn_recording)return;
    unsigned slot=e->dyn_recording-1;
    if(slot<2){
        while(e->dyn_rec_held_count>0&&e->dyn_len[slot]<KSE_DYN_EVENTS){
            uint16_t held=e->dyn_rec_held[--e->dyn_rec_held_count];
            e->dyn_events[slot][e->dyn_len[slot]++]=(struct kse_dyn_event){.code=held,.down=0};
        }
    }
    e->dyn_rec_held_count=0;
    e->dyn_recording=0;
}
static void ex_dyn_record(struct ksl_runtime *r,uint16_t code,bool down){
    struct kse_runtime *e=&r->extended;
    if(!e->dyn_recording||e->emitting||!ex_dyn_recordable(code))return;
    unsigned slot=e->dyn_recording-1;
    if(slot>=2)return;
    if(code>=KSE_UNICODE&&code<KSE_UNICODE+KSE_UNICODE_COUNT){
        if(!down)return;
        if((unsigned)e->dyn_len[slot]+e->dyn_rec_held_count+1>KSE_DYN_EVENTS){ex_dyn_stop_record(e);return;}
        e->dyn_events[slot][e->dyn_len[slot]++]=(struct kse_dyn_event){.code=code,.down=1};
        if((unsigned)e->dyn_len[slot]+e->dyn_rec_held_count>=KSE_DYN_EVENTS)ex_dyn_stop_record(e);
        return;
    }
    if(down){
        if(e->dyn_rec_held_count>=16||(unsigned)e->dyn_len[slot]+e->dyn_rec_held_count+2>KSE_DYN_EVENTS){ex_dyn_stop_record(e);return;}
        e->dyn_events[slot][e->dyn_len[slot]++]=(struct kse_dyn_event){.code=code,.down=1};
        e->dyn_rec_held[e->dyn_rec_held_count++]=code;
    }else{
        for(unsigned i=e->dyn_rec_held_count;i>0;i--){
            if(e->dyn_rec_held[i-1]==code){
                memmove(e->dyn_rec_held+i-1,e->dyn_rec_held+i,(e->dyn_rec_held_count-i)*sizeof(*e->dyn_rec_held));
                e->dyn_rec_held_count--;
                if(e->dyn_len[slot]<KSE_DYN_EVENTS)
                    e->dyn_events[slot][e->dyn_len[slot]++]=(struct kse_dyn_event){.code=code,.down=0};
                if(e->dyn_len[slot]>=KSE_DYN_EVENTS)ex_dyn_stop_record(e);
                return;
            }
        }
    }
}
static void ex_dyn_held_add(struct kse_runtime *e,uint16_t source,uint16_t output,bool character){
    for(unsigned i=0;i<16;i++)if(!e->dyn_held[i].used){
        e->dyn_held[i]=(struct kse_dyn_held){.source=source,.output=output,.character=character,.used=true};
        return;
    }
}
static bool ex_dyn_held_take(struct kse_runtime *e,uint16_t source,struct kse_dyn_held *out){
    for(unsigned i=0;i<16;i++)if(e->dyn_held[i].used&&e->dyn_held[i].source==source){
        *out=e->dyn_held[i];e->dyn_held[i].used=false;return true;
    }
    return false;
}
static bool ex_dyn_has_held(const struct kse_runtime *e){
    for(unsigned i=0;i<16;i++)if(e->dyn_held[i].used)return true;
    return false;
}
static void ex_dyn_play_stop(struct ksl_runtime *r,const struct ksl_io *io){
    struct kse_runtime *e=&r->extended;
    for(unsigned i=16;i>0;i--)if(e->dyn_held[i-1].used){
        struct kse_dyn_held h=e->dyn_held[i-1];e->dyn_held[i-1].used=false;
        if(h.character){bool prior=e->emitting;e->emitting=true;ksl_character_release(r,h.output,io);e->emitting=prior;}
        else ex_action(r,h.output,false,io);
    }
    e->dyn_playing=0;e->dyn_play_at=0;e->dyn_due=0;
}
static void ex_dyn_tick(struct ksl_runtime *r,const uint8_t *p,int64_t now,uint8_t mods,bool caps,const struct ksl_io *io){
    struct kse_runtime *e=&r->extended;
    if(!e->dyn_playing||e->unicode_count||now<e->dyn_due)return;
    unsigned slot=e->dyn_playing-1;
    if(slot>=2||e->dyn_play_at>=e->dyn_len[slot]){ex_dyn_play_stop(r,io);return;}
    struct kse_dyn_event ev=e->dyn_events[slot][e->dyn_play_at++];
    uint8_t effective=io->mods?io->mods(io->context):mods;
    if(ev.down){
        if(ev.code>=KSE_UNICODE&&ev.code<KSE_UNICODE+KSE_UNICODE_COUNT){
            if(io->clear_weak)io->clear_weak(io->context);
            effective=io->mods?io->mods(io->context):mods;
            ex_unicode(r,p,ev.code,now,effective,io);
        }else if(ksl_character(ev.code)){
            if(io->clear_weak)io->clear_weak(io->context);
            effective=io->mods?io->mods(io->context):mods;
            if(io->stroke){
                bool prior=e->emitting;e->emitting=true;
                bool held=ksl_character_press(r,p,ev.code,ev.code,effective,caps,io);
                e->emitting=prior;
                if(held)ex_dyn_held_add(e,ev.code,ev.code,true);
            }else{
                bool prior=e->emitting;e->emitting=true;
                ksl_emit_character(p,r->active,ev.code,effective,caps,io);
                e->emitting=prior;
            }
        }else if(ksl_shortcut(ev.code)){
            uint16_t resolved=ksl_shortcut_code(p,r->active,ev.code);
            if(resolved){ex_action(r,resolved,true,io);ex_dyn_held_add(e,ev.code,resolved,false);}
        }else{
            ex_action(r,ev.code,true,io);
            ex_dyn_held_add(e,ev.code,ev.code,false);
        }
    }else{
        struct kse_dyn_held h;
        if(ex_dyn_held_take(e,ev.code,&h)){
            if(h.character){bool prior=e->emitting;e->emitting=true;ksl_character_release(r,h.output,io);e->emitting=prior;}
            else ex_action(r,h.output,false,io);
        }
    }
    uint16_t delay=kse_macro_delay(p);
    if(e->dyn_play_at>=e->dyn_len[slot]){
        if(!ex_dyn_has_held(e))e->dyn_playing=0;
        else e->dyn_due=now+delay;
    }else{
        e->dyn_due=now+delay;
    }
}
bool ksl_dynamic_macro_recording(const struct ksl_runtime *r){return r->extended.dyn_recording!=0;}
bool ksl_dynamic_macro_playing(const struct ksl_runtime *r){return r->extended.dyn_playing!=0;}
bool ksl_leader_live(const struct ksl_runtime *r,const uint8_t *p,uint8_t *count_out,uint32_t *match_mask_out){
    if(count_out)*count_out=0;
    if(match_mask_out)*match_mask_out=0;
    if(!r||!r->extended.leader)return false;
    const struct kse_runtime *e=&r->extended;
    uint8_t count=e->leader_count<=5u?e->leader_count:5u;
    if(count_out)*count_out=count;
    if(!p||!match_mask_out)return true;
    const uint8_t *v=kse_options(p);
    bool strict=(v[1]&8u)!=0;
    uint32_t mask=0;
    const uint8_t *l=v+32+v[2]*8;
    unsigned total=v[3]>32u?32u:v[3];
    for(unsigned i=0;i<total;i++,l+=14){
        if(l[0]==0||l[0]<count)continue;
        bool same_tap=true,same_canon=!strict;
        for(unsigned j=0;j<count;j++){
            uint16_t expected=ex16(l+2+j*2),actual=e->leader_keys[j];
            if(strict)same_tap&=expected==actual;
            else{
                same_tap&=kse_leader_tap(p,expected)==actual;
                same_canon&=ex_leader_canonical(p,r->active,expected)==ex_leader_canonical(p,r->active,actual);
            }
        }
        if(same_tap||same_canon)mask|=(1u<<i);
    }
    *match_mask_out=mask;
    return true;
}
uint8_t ksl_leader_feedback(const struct ksl_runtime *r,int64_t now,uint8_t *matched_index_out){
    if(matched_index_out)*matched_index_out=0;
    if(!r||r->extended.leader||!r->extended.leader_result||now>=r->extended.leader_feedback_due)return KSE_LEADER_RESULT_NONE;
    if(matched_index_out&&r->extended.leader_result==KSE_LEADER_RESULT_MATCHED)*matched_index_out=r->extended.leader_result_index;
    return r->extended.leader_result;
}
uint32_t ksl_extra_indicators(const struct ksl_runtime *r,int64_t now){
    uint32_t mask=0;
    if(r->extended.keyboard_lock)mask|=KSE_INDICATOR_KEYBOARD_LOCK;
    if(r->extended.dyn_recording){
        int64_t elapsed=now>=r->extended.dyn_rec_start?now-r->extended.dyn_rec_start:0;
        if(((elapsed/KSE_DYN_BLINK_MS)&1)==0)mask|=KSE_INDICATOR_MACRO_RECORDING;
    }
    if(r->extended.dyn_playing)mask|=KSE_INDICATOR_MACRO_PLAYING;
    if(r->extended.leader)mask|=KSE_INDICATOR_LEADER_ACTIVE;
    else if(r->extended.leader_result&&now<r->extended.leader_feedback_due){
        if(r->extended.leader_result==KSE_LEADER_RESULT_MATCHED)mask|=KSE_INDICATOR_LEADER_SUCCESS;
        else if(r->extended.leader_result==KSE_LEADER_RESULT_FAILED){
            int64_t elapsed=now>=r->extended.leader_feedback_start?now-r->extended.leader_feedback_start:0;
            if(((elapsed/KSE_LEADER_BLINK_MS)&1)==0)mask|=KSE_INDICATOR_LEADER_FAIL;
        }
    }
    return mask;
}
bool ksl_extended_has_edge(const struct ksl_runtime *r,unsigned pos){
    if(!r)return false;
    for(unsigned i=0;i<32;i++)if(r->extended.edges[i].used&&r->extended.edges[i].pos==pos)return true;
    return false;
}
// Pair transformed presses with their original source, including held Characters.
static bool ex_release(struct ksl_runtime *r,unsigned pos,const struct ksl_io *io){
    for(unsigned i=0;i<32;i++)if(r->extended.edges[i].used&&r->extended.edges[i].pos==pos){
        struct kse_edge edge=r->extended.edges[i];r->extended.edges[i].used=false;
        if(edge.release){
            ex_dyn_record(r,edge.code,false);
            if(ksl_character(edge.code))ksl_character_release(r,edge.code,io);
            else ex_action(r,edge.code,false,io);
        }
        return true;
    }
    return false;
}
static void ex_unlock_key(struct ksl_runtime *r,uint16_t code,const struct ksl_io *io){
    if(ksl_character(code))ksl_character_release(r,code,io);
    else ex_action(r,code,false,io);
}
static unsigned ex_shift(uint16_t code){return code==0xe1||code==0x0200?1:code==0xe5||code==0x1200?2:0;}
static bool ex_layer_hold(uint16_t code){return (code>=0x5200&&code<=0x52cf)||(code>=0x5000&&code<=0x51ff);}
static bool ex_leader_allow_hold(const struct ksl_runtime *r,const uint8_t *p,uint16_t code){
    if(code>=KSL_COMPOUND&&code<KSL_COMPOUND+p[6]){
        uint16_t h=ksl_compound(p,code,1);
        return ex_shift(h)!=0||ex_layer_hold(h);
    }
    return ksl_managed_layer_tap(r,code);
}
static bool ex_event(struct ksl_runtime *r,const uint8_t *p,unsigned pos,uint16_t code,bool down,int64_t now,uint8_t mods,bool caps,const struct ksl_io *io){
    struct kse_runtime *e=&r->extended;const uint8_t *v=kse_options(p);if(e->emitting)return false;
    unsigned shift=ex_shift(code);
    uint8_t remaining_mods=(!down&&shift)?(mods&(uint8_t)~(shift==1?0x02:0x20)):mods;
    if(!down&&shift&&e->shifts[shift-1])e->shifts[shift-1]--;
    if(!down&&ex_release(r,pos,io)){
        uint8_t after=io->mods?io->mods(io->context):remaining_mods;
        if(shift)after&=(uint8_t)~(shift==1?0x02:0x20);
        if(!e->shifts[0]&&!e->shifts[1]&&!(after&0x22))e->both_shifts=false;
        return true;
    }
    if(down&&code!=KSE_LUMINO)e->dim_soon=false;
    // A momentary layer can disappear while locked. Keep the activating switch
    // usable for unlocking, including when its current binding is transparent.
    if(pos==e->keyboard_lock_position && e->lock_key_down){
        if(!down)e->lock_key_down=false;
        return true;
    }
    if(code==KSE_KEYBOARD_LOCK || (down && e->keyboard_lock && pos==e->keyboard_lock_position)){
        if(down){
            e->keyboard_lock=!e->keyboard_lock;
            e->keyboard_lock_position=pos;
            e->lock_key_down=true;
            e->arm_lock=false;
        }
        return true;
    }
    // Releases still pass so locking cannot strand a previously held key.
    if(e->keyboard_lock&&down){ex_edge(e,pos);return true;}
    if(code>=KSE_DYN_REC1&&code<=KSE_DYN_PLAY2){
        if(down){
            if(e->dyn_recording){
                ex_dyn_stop_record(e);
            }else if(code==KSE_DYN_REC1||code==KSE_DYN_REC2){
                ex_dyn_play_stop(r,io);
                unsigned slot=code-KSE_DYN_REC1;
                e->dyn_len[slot]=0;e->dyn_rec_held_count=0;
                e->dyn_recording=(uint8_t)(slot+1);e->dyn_rec_start=now;
            }else if(code==KSE_DYN_STOP){
                ex_dyn_play_stop(r,io);
            }else{
                unsigned slot=code-KSE_DYN_PLAY1;
                ex_dyn_play_stop(r,io);
                if(e->dyn_len[slot]){
                    e->dyn_playing=(uint8_t)(slot+1);e->dyn_play_at=0;e->dyn_due=now;
                    ex_dyn_tick(r,p,now,mods,caps,io);
                }
            }
        }
        return true;
    }
    if(code>=0x7f90&&code<=0x7f93){if(down)e->unicode_mode[r->active]=code-0x7f90;return true;}
    if(code==KSE_SENTENCE){if(down){e->sentence=!e->sentence;e->capitalize=true;e->terminal=false;e->text_len=0;}return true;}
    if(code==KSE_KEY_LOCK){if(down)e->arm_lock=!e->arm_lock;return true;}
    if(code==KSE_JIGGLER||code==KSE_OVERLAY_TOGGLE||(code>=0x7011&&code<=0x7013)){ex_action(r,code,down,io);return true;}
    if(code==KSE_LUMINO){if(down)e->dim_soon=true;return true;}
    if(code==KSE_SWAP||(code>=0x56f2&&code<=0x56f6)){
        if(code==0x56f2||code==0x56f3){if(down&&!e->swap_temporary){e->swap_previous=e->swap;e->swap_temporary=true;e->swap=code==0x56f2;}else if(!down&&e->swap_temporary){e->swap=e->swap_previous;e->swap_temporary=false;}}
        else if(down){e->swap=code==KSE_SWAP?!e->swap:code!=0x56f4;e->swap_once=code==0x56f6;}
        return true;
    }
    if(code==KSE_LEADER){if(down){ex_program_release(r,io);e->program_active=false;e->program_steps=0;e->text_remaining=0;ex_leader_clear_feedback(e);e->leader=true;e->leader_count=0;e->leader_due=now+ex16(v+16);}return true;}
    // Count logical Shift presses, not just HID bits: both home-row keys may
    // intentionally use Left Shift. Caps Word itself clears those HID bits.
    if(down&&shift&&e->shifts[shift-1]<255)e->shifts[shift-1]++;
    if(!e->shifts[0]&&!e->shifts[1]&&!(remaining_mods&0x22))e->both_shifts=false;
    if(!down){ex_dyn_record(r,code,false);return false;}
    uint8_t effective=io->mods?io->mods(io->context):mods;
    if(e->leader){
        if(!(v[1]&8)&&ex_leader_allow_hold(r,p,code))return false;
        uint16_t tap=kse_leader_tap(p,code);
        if(tap==41){e->leader=false;e->leader_count=0;ex_leader_set_feedback(e,KSE_LEADER_RESULT_CANCELLED,0,now);ex_edge(e,pos);return true;}
        if(((tap>=4&&tap<=0xdf)||(tap>=0x104&&tap<=0x1fff)||ksl_character(tap))&&e->leader_count<5){if(!(v[1]&8)&&(effective&0x22)){
            if(ksl_character(tap))tap=ksl_shifted_character(p,r->active,tap);
            else if(tap<0x2000)tap|=(tap&0x1000)?0x1200:0x0200;
        }e->leader_keys[e->leader_count++]=(v[1]&8)?code:tap;ex_edge(e,pos);if(v[1]&4)e->leader_due=now+ex16(v+16);if(e->leader_count==5)ex_leader_end(r,p,now,effective,caps,io);return true;}
        if((v[1]&4)&&(shift||ex_layer_hold(code)))e->leader_due=now+ex16(v+16);
    }
    if(code>=KSL_COMPOUND&&code<KSL_COMPOUND+KSL_ACTIONS)return false;
    if((code>=4&&code<=0x1fff)||ksl_character(code)){
        for(unsigned i=0;i<16;i++)if(e->locked[i]==code){
            if(!ex_edge(e,pos))return false;
            e->arm_lock=false;e->locked[i]=0;ex_unlock_key(r,code,io);return true;
        }
        if(e->arm_lock){
            e->arm_lock=false;
            for(unsigned i=0;i<16;i++)if(!e->locked[i]){
                if(!ex_edge(e,pos))return false;
                if(ksl_character(code)){
                    if(io->clear_weak)io->clear_weak(io->context);
                    effective=io->mods?io->mods(io->context):mods;
                    // Composed sequences complete immediately; only a held stroke needs releasing.
                    if(ksl_character_press(r,p,code,code,effective,caps,io))e->locked[i]=code;
                }else{e->locked[i]=code;ex_action(r,code,true,io);}
                return true;
            }
        }
    }
    bool locked_shift=false;for(unsigned i=0;i<16;i++)locked_shift|=ex_shift(e->locked[i])!=0;
    if(!locked_shift&&(v[1]&2)&&shift&&((unsigned)e->shifts[0]+e->shifts[1]>=2||(mods&(shift==1?0x20:2)))&&!e->both_shifts){
        e->both_shifts=true;
        // These holds performed the gesture. Retro tapping must not type their
        // tap bindings when the switches are released in either order.
        for(unsigned i=0;i<KSL_HELD;i++){
            struct ksl_held *h=&r->held[i];
            if(h->used && h->resolved && ex_shift(h->hold))h->interrupted=true;
        }
        ex_action(r,0x7c73,true,io);ex_action(r,0x7c73,false,io);
        ex_edge(e,pos);return true;
    }
    if(code>=KSE_UNICODE&&code<KSE_UNICODE+KSE_UNICODE_COUNT){ex_dyn_record(r,code,true);ex_unicode(r,p,code,now,effective,io);ex_edge(e,pos);return true;}
    // A modified Enter may be a shortcut. It must still cancel any pending
    // capitalization from the previous line when the newline trigger is off.
    if(e->sentence&&code==40&&(v[1]&16)){
        e->capitalize=false;e->terminal=false;e->text_len=0;e->last_text=now;
    }
    if(e->sentence&&!(effective&0xdd)){
        if(ex16(v+14)&&now-e->last_text>ex16(v+14)){e->capitalize=true;e->terminal=false;e->text_len=0;}e->last_text=now;
        char c=ksl_ascii(p,r->active,code,effective);
        bool letter=ksl_letter(p,r->active,code)||(code>=4&&code<=29);
        bool typed_letter=letter||(c>='A'&&c<='Z')||(c>='a'&&c<='z');
        bool upper=e->capitalize&&letter;
        if(c){if(e->text_len==sizeof(e->text)){memmove(e->text,e->text+1,sizeof(e->text)-1);e->text_len--;}e->text[e->text_len++]=c;}
        if(ex_sentence_end(v,c))e->terminal=!ex_exception(v,e);
        else if(c=='\n'){e->capitalize=!(v[1]&16);e->terminal=false;e->text_len=0;}
        else if(c==' '){if(e->terminal)e->capitalize=true;}
        else if(typed_letter){e->capitalize=false;e->terminal=false;}
        if(upper){if(ksl_character(code)){
                struct kse_edge *edge=ex_edge(e,pos);if(!edge)return false;
                if(io->note)io->note(io->context,code,2);
                if(io->clear_weak)io->clear_weak(io->context);
                effective=io->mods?io->mods(io->context):mods;
                uint16_t shifted=ksl_shifted_character(p,r->active,code);
                edge->code=shifted;edge->release=ksl_character_press(r,p,shifted,shifted,effective,caps,io);
                ex_dyn_record(r,shifted,true);
                if(!edge->release)ex_dyn_record(r,shifted,false);
            }
            else {struct kse_edge *edge=ex_edge(e,pos);if(!edge)return false;edge->code=code|0x0200;edge->release=true;ex_dyn_record(r,edge->code,true);ex_action(r,edge->code,true,io);}return true;}
    }
    ex_dyn_record(r,code,true);
    return false;
}
static void ex_tick(struct ksl_runtime *r,const uint8_t *p,int64_t now,uint8_t mods,bool caps,const struct ksl_io *io){
    struct kse_runtime *e=&r->extended;if(!e->shifts[0]&&!e->shifts[1]&&!(mods&0x22))e->both_shifts=false;
    if(e->leader_result&&now>=e->leader_feedback_due)ex_leader_clear_feedback(e);
    if(e->leader&&now>=e->leader_due&&!pending(r)&&!r->deferred_count)ex_leader_end(r,p,now,io->mods?io->mods(io->context):mods,caps,io);
    ex_program_tick(r,p,now,io);
    ex_dyn_tick(r,p,now,mods,caps,io);
    if(e->unicode_count&&now>=e->unicode_due){
        if(e->unicode_at<e->unicode_count){struct ksl_stroke s=e->unicode[e->unicode_at++];if(s.key==57)e->unicode_restore_locks^=2;else if(s.key==83)e->unicode_restore_locks^=1;if(io->sequence)io->sequence(io->context,s.key,s.mods,false);else if(s.key)io->tap(io->context,s.key,s.mods);e->unicode_due=now+10;}
        else {e->unicode_count=e->unicode_at=0;if(io->sequence)io->sequence(io->context,0,0,true);}
    }
}
static void ex_cancel(struct ksl_runtime *r,const struct ksl_io *io){
    struct kse_runtime *e=&r->extended;
    ex_dyn_stop_record(e);
    ex_dyn_play_stop(r,io);
    ex_program_release(r,io);
    if(e->unicode_count&&io->sequence){
        if(e->unicode_restore_locks&2)io->sequence(io->context,57,0,false);
        if(e->unicode_restore_locks&1)io->sequence(io->context,83,0,false);
        io->sequence(io->context,0,0,true);
    }
    for(unsigned i=0;i<16;i++)if(e->locked[i])ex_unlock_key(r,e->locked[i],io);
    for(unsigned i=0;i<32;i++)if(e->edges[i].used)ex_release(r,e->edges[i].pos,io);
    bool sentence=e->sentence,capitalize=e->capitalize;int64_t last_text=e->last_text;uint8_t modes[6];memcpy(modes,e->unicode_mode,6);memset(e,0,offsetof(struct kse_runtime,dyn_events));memcpy(e->unicode_mode,modes,6);e->sentence=sentence;e->capitalize=capitalize;e->last_text=last_text;
}
