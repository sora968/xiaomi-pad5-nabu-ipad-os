/* 018: replayable pool decisions. Baseline is unchanged; the experiment protects only
 * an older 1836x576 WebKit texture when one other eviction suffices within both budgets.
 * Pool mutex serializes the ledger; IO, tracing and texture destruction run after unlock. */
#define HM_MEMORYLESS_KEEP (160u<<20)
#define HM_MEMORYLESS_SLOTS 64
struct hm_memoryless {
 hakios_metal_texture *texture; unsigned type,format,width,height,levels; MTLTextureUsage usage;
 uint64_t bytes,given,owner,phys,rid; BOOL rescued;
};
static uint64_t hm_memoryless_gives,hm_memoryless_bytes,hm018phys;
static struct hm_memoryless hm_memoryless_kept[HM_MEMORYLESS_SLOTS];
static pthread_mutex_t hm_memoryless_lock=PTHREAD_MUTEX_INITIALIZER;
#include <dispatch/dispatch.h>
static BOOL hm_memoryless_pressure_blocked;
static dispatch_source_t hm_memoryless_pressure_src;
static void hm_memoryless_watch_pressure(void){
 static dispatch_once_t once;
 dispatch_once(&once,^{
  hm_memoryless_pressure_src=dispatch_source_create(DISPATCH_SOURCE_TYPE_MEMORYPRESSURE,0,DISPATCH_MEMORYPRESSURE_NORMAL|DISPATCH_MEMORYPRESSURE_WARN|DISPATCH_MEMORYPRESSURE_CRITICAL,dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT,0));
  if(hm_memoryless_pressure_src){
   dispatch_source_set_event_handler(hm_memoryless_pressure_src,^{@autoreleasepool{
    unsigned long flags=dispatch_source_get_data(hm_memoryless_pressure_src);
    hakios_metal_texture *rel[HM_MEMORYLESS_SLOTS]; unsigned nr=0;
    pthread_mutex_lock(&hm_memoryless_lock);
    if(flags&(DISPATCH_MEMORYPRESSURE_WARN|DISPATCH_MEMORYPRESSURE_CRITICAL)){
     hm_memoryless_pressure_blocked=YES;
     for(unsigned i=0;i<HM_MEMORYLESS_SLOTS;i++){
      if(hm_memoryless_kept[i].texture){
       hm_memoryless_bytes-=hm_memoryless_kept[i].bytes;hm018phys-=hm_memoryless_kept[i].phys;
       rel[nr++]=hm_memoryless_kept[i].texture;hm_memoryless_kept[i].texture=NULL;
      }
     }
    }else if(flags&DISPATCH_MEMORYPRESSURE_NORMAL){hm_memoryless_pressure_blocked=NO;}
    pthread_mutex_unlock(&hm_memoryless_lock);
    for(unsigned i=0;i<nr;i++)hakios_metal_texture_free(rel[i]);
   }});
   dispatch_resume(hm_memoryless_pressure_src);
  }
 });
}
static struct {unsigned made,again,kept,freed;} hm_memoryless_stat;
__attribute__((visibility("hidden"))) extern uint64_t h018bytes(hakios_metal_texture*);
__attribute__((visibility("hidden"))) extern int h018ready(hakios_metal_texture*,hakios_metal_device*);
__attribute__((visibility("hidden"))) extern uint64_t h018state(void);
__attribute__((visibility("hidden"))) extern void h018mark(uint64_t,unsigned,uint64_t,uint64_t);
#include "elastic020.inc"
struct hm018row {uint64_t seq,tm,st,used,phys;unsigned ev,reason,slot,count;struct hm_memoryless k;};
struct hm018batch {struct hm018row e[80];hakios_metal_texture *release[72];unsigned n,nr;uint64_t st;struct hm019node*dead;uint64_t sample[16],token,ticket;unsigned probe;};
static uint64_t hm018seq,hm018state;
static void hm018record(struct hm018batch*b,unsigned ev,unsigned reason,unsigned slot,struct hm_memoryless k){
 if(!b->st||(uint32_t)b->st>2||b->n>=80)return;
 unsigned occ=0;for(unsigned i=0;i<HM_MEMORYLESS_SLOTS;i++)occ+=hm_memoryless_kept[i].texture!=NULL;
 b->e[b->n++]=(struct hm018row){++hm018seq,l17us(),b->st,hm_memoryless_bytes,hm018phys,ev,reason,slot,occ,k};
}
static void hm018finish(struct hm018batch*b){
 for(unsigned i=0;i<b->n;i++){struct hm018row*r=&b->e[i];struct hm_memoryless*k=&r->k;
  h018mark(r->seq,0,r->st,((uint64_t)r->ev<<48)|((uint64_t)r->reason<<32)|((uint64_t)r->count<<16)|r->slot);
  h018mark(r->seq,1,((uint64_t)k->width<<32)|k->height,((uint64_t)k->format<<32)|k->type);
  h018mark(r->seq,2,((uint64_t)k->levels<<32)|k->usage,k->owner);
  h018mark(r->seq,3,k->rid,k->bytes);h018mark(r->seq,4,r->used,r->phys);
  h018mark(r->seq,5,k->given,r->tm);h018mark(r->seq,6,k->phys,k->rescued);}
 hm019dispose(b->dead);hm020commit(b->probe,b->ticket,b->st);if(b->token){for(unsigned i=0;i<(((unsigned)b->st==9||(unsigned)b->st==10)?8:5);i++)h018mark(b->token,0x100+i,b->sample[2*i],b->sample[2*i+1]);}
 for(unsigned i=0;i<b->nr;i++)hakios_metal_texture_free(b->release[i]);
}
static void hm018sync(struct hm018batch*b){
 b->dead=NULL;b->token=0;b->probe=0;b->ticket=0;b->st=h018state();if(hm019on(b->st))hm019watch();hm019sync(b->st,&b->dead);if(hm018state==b->st)return;
 /* A rescued entry never silently becomes an ordinary entry on window expiry. */
 for(unsigned i=0;i<HM_MEMORYLESS_SLOTS;i++){struct hm_memoryless*k=&hm_memoryless_kept[i];
  if(k->texture&&k->rescued){hm018phys-=k->phys;hm_memoryless_bytes-=k->bytes;if(b->nr<72)b->release[b->nr++]=k->texture;k->texture=NULL;}}
 hm018state=b->st;hm018seq=0;if(!b->st||(uint32_t)b->st>2)return;
 hm018record(b,1,0,255,(struct hm_memoryless){0});
 for(unsigned i=0;i<HM_MEMORYLESS_SLOTS;i++)if(hm_memoryless_kept[i].texture)hm018record(b,2,0,i,hm_memoryless_kept[i]);
}
static void hm019sample(struct hm018batch*b){
 static uint64_t last=0,seq=0;unsigned mode=(unsigned)b->st;if(mode!=5&&mode!=6&&mode!=9&&mode!=10)return;
 uint64_t now=l17us();if(now-last<50000)return;last=now;b->token=++seq;
 uint64_t a[]={b->st,now,hm019n,hm019phys,hm019growth,hm019hits,hm019rejected,hm019idle,hm019pressure,hm019peak,HM_MEMORYLESS_SLOTS+hm020slots(),hm020budget(),hm020raises[0],hm020raises[1],hm020denied,hm020ram};memcpy(b->sample,a,sizeof(a));
}
static BOOL hm018target(struct hm_memoryless k){
 return k.type==MTLTextureType2D&&k.width==1836&&k.height==576&&k.levels==1&&
 (k.format==MTLPixelFormatBGRA8Unorm||k.format==MTLPixelFormatR32Float)&&k.usage==(MTLTextureUsageShaderRead|MTLTextureUsageRenderTarget);
}
static uint64_t hm_memoryless_size(unsigned format,unsigned width,unsigned height,unsigned levels){
 unsigned bw=1,bh=1,bytes=0;uint64_t total=0;if(!hakios_metal_format_block(format,&bw,&bh,&bytes)||!bytes)return 0;
 for(unsigned l=0;l<levels;l++){unsigned w=MAX(1u,width>>l),h=MAX(1u,height>>l);total+=(uint64_t)((w+bw-1)/bw)*((h+bh-1)/bh)*bytes;}return total;
}
static hakios_metal_texture *hm_memoryless_take(unsigned type,unsigned format,unsigned width,unsigned height,unsigned levels,MTLTextureUsage usage,uint64_t owner,hakios_metal_device*dev){
 struct hm018batch b;b.n=b.nr=0;struct hm_memoryless req={.type=type,.format=format,.width=width,.height=height,.levels=levels,.usage=usage,.owner=owner};
 hakios_metal_texture*t=NULL;unsigned flags=0;pthread_mutex_lock(&hm_memoryless_lock);hm018sync(&b);
 for(unsigned i=0;i<HM_MEMORYLESS_SLOTS;i++){struct hm_memoryless*k=&hm_memoryless_kept[i];
  if(!k->texture||k->type!=type||k->format!=format||k->width!=width||k->height!=height||k->levels!=levels||k->usage!=usage)continue;
  if(k->rescued&&(k->owner!=owner||!h018ready(k->texture,dev))){flags|=8;continue;}
  struct hm_memoryless old=*k;t=k->texture;k->texture=NULL;hm_memoryless_bytes-=old.bytes;hm018phys-=old.phys;
  hm018record(&b,3,flags|(old.rescued?64:0)|(old.owner!=owner?16:0),i,old);break;}
 if(!t&&hm019on(b.st))t=hm019take(req,dev,&b.dead);
 if(!t&&hm020on(b.st)){b.probe=hm020match(req,l17us());b.ticket=hm020ticket;}if(t)hm_memoryless_stat.again++;else {hm_memoryless_stat.made++;hm018record(&b,4,flags,255,req);}
 hm019sample(&b);pthread_mutex_unlock(&hm_memoryless_lock);hm018finish(&b);return t;
}
static void hm_memoryless_give(hakios_metal_texture*t,unsigned type,unsigned format,unsigned width,unsigned height,unsigned levels,MTLTextureUsage usage,uint64_t owner,id device){
 hm_memoryless_watch_pressure();
 struct hm018batch b;b.n=b.nr=0;const uint64_t bytes=hm_memoryless_size(format,width,height,levels);struct hm_memoryless in={t,type,format,width,height,levels,usage,bytes,0,owner,h018bytes(t),hakios_metal_texture_resource_id(t),NO};
 pthread_mutex_lock(&hm_memoryless_lock);hm018sync(&b);hm018record(&b,5,0,255,in);
 while(!hm_memoryless_pressure_blocked&&bytes&&bytes<=HM_MEMORYLESS_KEEP){
  int hole=-1,old=-1,alternative=-1;unsigned peers=0;
  for(int i=0;i<HM_MEMORYLESS_SLOTS;i++){struct hm_memoryless*k=&hm_memoryless_kept[i];if(!k->texture){if(hole<0)hole=i;continue;}
   if(old<0||k->given<hm_memoryless_kept[old].given)old=i;
   if(k->owner==owner&&!hm018target(*k)&&(alternative<0||k->given<hm_memoryless_kept[alternative].given))alternative=i;
  }
  BOOL protect=(uint32_t)b.st==2||(uint32_t)b.st==4||hm019on(b.st);
  unsigned reason=(hole<0?1:0)|(hm_memoryless_bytes+bytes>HM_MEMORYLESS_KEEP?2:0)|
    (protect&&hm018phys+in.phys>HM_MEMORYLESS_KEEP?32:0);
  if(protect&&in.phys>HM_MEMORYLESS_KEEP)break;
  if(!reason){if(hm019on(b.st))hm019fit(hm_memoryless_bytes+in.bytes,hm018phys+in.phys,&b.dead);in.given=++hm_memoryless_gives;hm_memoryless_kept[hole]=in;hm_memoryless_bytes+=in.bytes;hm018phys+=in.phys;if(hm019on(b.st)&&hm018phys+hm019phys>hm019peak)hm019peak=hm018phys+hm019phys;t=NULL;hm018record(&b,7,0,(unsigned)hole,in);break;}
  if(old<0)break;
  struct hm_memoryless*vict=&hm_memoryless_kept[old];
  if(((uint32_t)b.st==2||(uint32_t)b.st==4)&&hm018target(*vict)&&vict->owner==owner&&alternative>=0){
   for(int i=0;i<HM_MEMORYLESS_SLOTS;i++){struct hm_memoryless*k=&hm_memoryless_kept[i];if(k->texture&&k->owner==owner&&k->format==vict->format&&hm018target(*k))peers++;}
   struct hm_memoryless*alt=&hm_memoryless_kept[alternative];
   if(peers<=2&&alt->owner==owner&&hm_memoryless_bytes-alt->bytes+bytes<=HM_MEMORYLESS_KEEP&&
      hm018phys-alt->phys+in.phys<=HM_MEMORYLESS_KEEP){
     vict->rescued=YES;hm018record(&b,9,reason,(unsigned)old,*vict);old=alternative;vict=alt;reason|=4;}}
  uint64_t before019=hm019growth;if((reason==1||hm020on(b.st))&&hm019on(b.st))hm019spill(*vict,in,device,&b.dead);struct hm_memoryless ev=*vict;hm_memoryless_bytes-=ev.bytes;hm018phys-=ev.phys;if(before019==hm019growth){hm020remember(ev,((reason&1)?1:0)|((reason&(2|32))?2:0),device);if(b.nr<72)b.release[b.nr++]=ev.texture;}vict->texture=NULL;hm018record(&b,6,reason,(unsigned)old,ev);
 }
 if(t){hm_memoryless_stat.freed++;hm018record(&b,8,0,255,in);if(b.nr<72)b.release[b.nr++]=t;}else hm_memoryless_stat.kept++;
 hm019sample(&b);pthread_mutex_unlock(&hm_memoryless_lock);hm018finish(&b);
}
