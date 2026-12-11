#include "sdk_energy.h"
#include "sdk_meter.h"
#include "sdk_settings_flash.h"
#include "meter_convert.h"
#include <string.h>

/* A deliberately generous per-channel ceiling. The existing meter contract
 * reports whole Wh; 3 kW permits about 8.3 Wh per 10-second channel sample. */
#define ENERGY_RATE_LIMIT_W 3000u
#define ENERGY_RATE_ALLOWANCE_MS_PER_WH (3600000u/ENERGY_RATE_LIMIT_W)
#define ENERGY_ROUNDING_MARGIN_WH 10u
#define ENERGY_STARTUP_GRACE_MS 3600000u
#define ENERGY_CONFIRM_SAMPLES 3u
#define ENERGY_RAW_MAX 0xffffffu
#define ENERGY_WRAP_HIGH 0xf00000u
#define ENERGY_WRAP_LOW 0x0fffffu

enum { ENERGY_PENDING_NONE=0,ENERGY_PENDING_SPIKE=1,ENERGY_PENDING_DECREASE=2,ENERGY_PENDING_WRAP=3 };
enum { ENERGY_EVENT_NONE=0,ENERGY_EVENT_SPIKE=1,ENERGY_EVENT_DECREASE=2,ENERGY_EVENT_REBASE=3,ENERGY_EVENT_RESET=4,ENERGY_EVENT_WRAP=5 };

static uint32_t saved_raw[4],saved_wh[4],attempt_at;
static uint32_t accepted_at[4],seen_sequence[4],suspect_raw[4],suspect_at[4],rejected_events[4];
static uint8_t sample_seen[4],suspect_count[4],suspect_kind[4],last_event[4];
static uint8_t saved_valid,restore_pending,loaded_valid;
static uint8_t saved_relay_known,saved_relay_on;
static uint32_t save_count,save_failures;
static uint32_t high_hour,periodic_retry_at;
static int clock_valid,clock_primed,clock_zone,periodic_due,periodic_retry;

static void remember(const mttl_settings *s){
 memcpy(saved_raw,s->energy_raw,sizeof(saved_raw));
 memcpy(saved_wh,s->energy_wh,sizeof(saved_wh));saved_valid=s->energy_valid;
 saved_relay_known=s->relay_known;saved_relay_on=s->relay_on;
}
static void clear_suspect(unsigned ch){suspect_raw[ch]=suspect_at[ch]=0;suspect_count[ch]=suspect_kind[ch]=0;}
static void count_rejection(unsigned ch){if(rejected_events[ch]!=0xffffffffu)++rejected_events[ch];}
static uint32_t allowed_wh(uint32_t elapsed_ms){
 /* 3000 W = 3000 mWh/s = 1 Wh/1200 ms. */
 uint32_t value=elapsed_ms/ENERGY_RATE_ALLOWANCE_MS_PER_WH;
 return value>0xffffffffu-ENERGY_ROUNDING_MARGIN_WH?0xffffffffu:value+ENERGY_ROUNDING_MARGIN_WH;
}
static int add_energy(mttl_settings *s,unsigned ch,uint32_t raw,uint32_t delta){
 if(delta>0x7fffffffu-s->energy_wh[ch])return 0;
 s->energy_wh[ch]+=delta;s->energy_raw[ch]=raw;s->energy_valid|=(uint8_t)(1u<<ch);return 1;
}
static void begin_suspect(unsigned ch,unsigned kind,uint32_t raw,uint32_t at){
 suspect_kind[ch]=(uint8_t)kind;suspect_raw[ch]=raw;suspect_at[ch]=at;suspect_count[ch]=1;
 count_rejection(ch);
 last_event[ch]=(uint8_t)(kind==ENERGY_PENDING_SPIKE?ENERGY_EVENT_SPIKE:ENERGY_EVENT_DECREASE);
}
static void mttl_energy_accept(mttl_settings *s,unsigned ch,uint32_t raw,uint32_t at){
 mttl_meter_checkpoint prior,next;prior.raw=s->energy_raw[ch];prior.value=s->energy_wh[ch];prior.valid=(s->energy_valid>>ch)&1;
 if(mttl_meter_checkpoint_step(&prior,1,raw,&next)){
  s->energy_raw[ch]=next.raw;s->energy_wh[ch]=next.value;s->energy_valid|=(uint8_t)(1u<<ch);
  accepted_at[ch]=at;restore_pending&=(uint8_t)~(1u<<ch);clear_suspect(ch);
 }
}
static void handle_increase(mttl_settings *s,unsigned ch,uint32_t raw,uint32_t at){
 uint32_t previous=s->energy_raw[ch],delta=raw-previous,elapsed=(uint32_t)(at-accepted_at[ch]);
 if(delta<=allowed_wh(elapsed)){
  mttl_energy_accept(s,ch,raw,at);
  return;
 }
 if(suspect_kind[ch]!=ENERGY_PENDING_SPIKE){begin_suspect(ch,ENERGY_PENDING_SPIKE,raw,at);return;}
 /* A persistently shifted raw counter is quarantined, then rebased without
  * adding the impossible jump. Subsequent small, plausible deltas resume. */
 if(raw>=suspect_raw[ch]&&(uint32_t)(raw-suspect_raw[ch])<=allowed_wh((uint32_t)(at-suspect_at[ch]))){
  suspect_raw[ch]=raw;suspect_at[ch]=at;if(suspect_count[ch]<ENERGY_CONFIRM_SAMPLES)++suspect_count[ch];
  if(suspect_count[ch]>=ENERGY_CONFIRM_SAMPLES){s->energy_raw[ch]=raw;accepted_at[ch]=at;restore_pending&=(uint8_t)~(1u<<ch);clear_suspect(ch);last_event[ch]=ENERGY_EVENT_REBASE;}
 }else begin_suspect(ch,ENERGY_PENDING_SPIKE,raw,at);
}
static uint32_t wrap_delta(uint32_t previous,uint32_t raw){return (ENERGY_RAW_MAX-previous)+1u+raw;}
static void handle_decrease(mttl_settings *s,unsigned ch,uint32_t raw,uint32_t at){
 uint32_t previous=s->energy_raw[ch],elapsed=(uint32_t)(at-accepted_at[ch]);
 unsigned kind=(previous>=ENERGY_WRAP_HIGH&&raw<=ENERGY_WRAP_LOW)?ENERGY_PENDING_WRAP:ENERGY_PENDING_DECREASE;
 if(suspect_kind[ch]!=kind){begin_suspect(ch,kind,raw,at);return;}
 if(kind==ENERGY_PENDING_WRAP){
  uint32_t delta=wrap_delta(previous,raw);
  if(raw>=suspect_raw[ch]&&delta<=allowed_wh(elapsed)){
   suspect_raw[ch]=raw;suspect_at[ch]=at;if(suspect_count[ch]<ENERGY_CONFIRM_SAMPLES)++suspect_count[ch];
   if(suspect_count[ch]>=ENERGY_CONFIRM_SAMPLES){if(add_energy(s,ch,raw,delta)){accepted_at[ch]=at;restore_pending&=(uint8_t)~(1u<<ch);clear_suspect(ch);last_event[ch]=ENERGY_EVENT_WRAP;}}
   return;
  }
  begin_suspect(ch,kind,raw,at);return;
 }
 /* Confirm a reset only from three fresh, nondecreasing samples in the new
  * epoch. The reset sample is counted once when the epoch is accepted. */
 if(raw>=suspect_raw[ch]&&raw<=allowed_wh((uint32_t)(at-suspect_at[ch]))){
  suspect_raw[ch]=raw;suspect_at[ch]=at;if(suspect_count[ch]<ENERGY_CONFIRM_SAMPLES)++suspect_count[ch];
  if(suspect_count[ch]>=ENERGY_CONFIRM_SAMPLES){if(add_energy(s,ch,raw,raw)){accepted_at[ch]=at;restore_pending&=(uint8_t)~(1u<<ch);clear_suspect(ch);last_event[ch]=ENERGY_EVENT_RESET;}}
 }else begin_suspect(ch,kind,raw,at);
}

void mttl_sdk_energy_init(const mttl_settings *s,uint32_t now){
 unsigned ch;remember(s);attempt_at=now;restore_pending=loaded_valid=s->energy_valid;
 save_count=save_failures=0;clock_valid=clock_primed=periodic_due=periodic_retry=0;
 high_hour=periodic_retry_at=0;clock_zone=0;
 for(ch=0;ch<4;ch++){accepted_at[ch]=now-ENERGY_STARTUP_GRACE_MS;seen_sequence[ch]=0;sample_seen[ch]=0;rejected_events[ch]=0;last_event[ch]=ENERGY_EVENT_NONE;clear_suspect(ch);}
}
/* Local-hour high water prevents duplicate saves after backward NTP steps.
 * First sync/zone change primes without saving; forward jumps save once. */
void mttl_sdk_energy_clock(int valid,uint32_t seconds,int zone){
 uint32_t hour;int64_t local=(int64_t)seconds+(int64_t)zone*60;
 clock_valid=valid&&local>=0;if(!clock_valid)return;hour=(uint32_t)(local/3600);
 if(!clock_primed||clock_zone!=zone){high_hour=hour;clock_zone=zone;clock_primed=1;return;}
 if(hour>high_hour){high_hour=hour;periodic_due=1;}
}
unsigned mttl_sdk_energy_restore_pending(void){return restore_pending;}
unsigned mttl_sdk_energy_saved_mask(void){return saved_valid;}
unsigned mttl_sdk_energy_loaded_mask(void){return loaded_valid;}
uint32_t mttl_sdk_energy_save_count(void){return save_count;}
uint32_t mttl_sdk_energy_save_failures(void){return save_failures;}
void mttl_sdk_energy_diagnostics(const mttl_settings *s,mttl_energy_diagnostics *d){
 unsigned ch;if(!d)return;
 for(ch=0;ch<4;ch++){d->accepted_raw[ch]=s?s->energy_raw[ch]:0;d->suspect_raw[ch]=suspect_raw[ch];d->rejected_events[ch]=rejected_events[ch];d->pending[ch]=suspect_kind[ch];d->last_event[ch]=last_event[ch];}
}
int mttl_sdk_energy_relay_saved(unsigned known,unsigned on){return saved_relay_known==known&&saved_relay_on==on;}
int mttl_sdk_energy_flush(const mttl_settings *s){
 if(saved_valid==s->energy_valid&&saved_relay_known==s->relay_known&&saved_relay_on==s->relay_on&&!memcmp(saved_raw,s->energy_raw,sizeof(saved_raw))&&!memcmp(saved_wh,s->energy_wh,sizeof(saved_wh)))return 1;
 if(mttl_sdk_settings_save(s)!=1){if(save_failures!=0xffffffffu)++save_failures;return 0;}remember(s);if(save_count!=0xffffffffu)++save_count;return 1;
}
int mttl_sdk_energy_reset(mttl_settings *s,mttl_hardware_samples *samples,uint32_t now){
 uint32_t raw[4],sequence[4],old_raw[4],old_wh[4];unsigned mask,ch;uint8_t valid=s->energy_valid;
 mttl_sdk_meter_energy_snapshot(raw,&mask,sequence);
 if((mask&15)!=15)return 0;
 for(ch=0;ch<4;ch++)if(raw[ch]>ENERGY_RAW_MAX||(uint32_t)(now-samples->current[ch].at)>MTTL_SENSOR_MAX_AGE_MS)return 0;
 memcpy(old_raw,s->energy_raw,sizeof(old_raw));memcpy(old_wh,s->energy_wh,sizeof(old_wh));
 memcpy(s->energy_raw,raw,sizeof(raw));memset(s->energy_wh,0,sizeof(s->energy_wh));s->energy_valid=15;
 if(!mttl_sdk_energy_flush(s)){memcpy(s->energy_raw,old_raw,sizeof(old_raw));memcpy(s->energy_wh,old_wh,sizeof(old_wh));s->energy_valid=valid;return 0;}
 restore_pending=0;attempt_at=now;
 for(ch=0;ch<4;ch++){accepted_at[ch]=now;seen_sequence[ch]=sequence[ch];sample_seen[ch]=1;clear_suspect(ch);}
 for(ch=0;ch<4;ch++)mttl_hardware_sample(&samples->meter[ch],1,0,now);
 mttl_hardware_sample(&samples->total_meter,1,0,now);return 1;
}
void mttl_sdk_energy_tick(mttl_settings *s,mttl_hardware_samples *samples,uint32_t now){
#ifdef MTTL_SENSOR_TEST
 uint32_t raw[4],sequence[4];unsigned mask,ch;int all=1;int32_t total=0;
 mttl_sdk_meter_energy_snapshot(raw,&mask,sequence);
 for(ch=0;ch<4;ch++){
  if(((mask>>ch)&1)&&(!sample_seen[ch]||sequence[ch]!=seen_sequence[ch])){
   uint32_t at=samples->current[ch].at;
   sample_seen[ch]=1;seen_sequence[ch]=sequence[ch];
   if((uint32_t)(now-at)>MTTL_SENSOR_MAX_AGE_MS)at=now;
   if(raw[ch]<=ENERGY_RAW_MAX){
    if(!((s->energy_valid>>ch)&1)){
     /* First observation is a baseline; never import an unverified raw offset. */
     s->energy_raw[ch]=raw[ch];s->energy_wh[ch]=0;s->energy_valid|=(uint8_t)(1u<<ch);
     accepted_at[ch]=at;restore_pending&=(uint8_t)~(1u<<ch);clear_suspect(ch);last_event[ch]=ENERGY_EVENT_NONE;
    }else if(raw[ch]>s->energy_raw[ch])handle_increase(s,ch,raw[ch],at);
    else if(raw[ch]<s->energy_raw[ch])handle_decrease(s,ch,raw[ch],at);
    else{clear_suspect(ch);accepted_at[ch]=at;}
   }
  }
  mttl_hardware_sample(&samples->meter[ch],(s->energy_valid>>ch)&1,(int32_t)s->energy_wh[ch],now);
  if(!(s->energy_valid&(1u<<ch)))all=0;else if(s->energy_wh[ch]>0x7fffffffu-(uint32_t)total)all=0;else total+=(int32_t)s->energy_wh[ch];
 }
 mttl_hardware_sample(&samples->total_meter,all,total,now);
 if(!clock_valid&&(uint32_t)(now-attempt_at)>=3600000u)periodic_due=1;
 if(periodic_due&&(!periodic_retry||(uint32_t)(now-periodic_retry_at)>=5000u)){
  periodic_retry_at=now;periodic_retry=1;
  if(mttl_sdk_energy_flush(s)){periodic_due=periodic_retry=0;attempt_at=now;}
 }
#else
 (void)s;(void)samples;(void)now;
#endif
}
