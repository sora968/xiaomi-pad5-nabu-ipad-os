extern int h054privateReady(hakios_metal_texture*,hakios_metal_device*);
extern int h053isCompressed(hakios_metal_texture*);
/* Private single-sample color targets (linear and UBWC-compressed). Ownership and
 * all-use completion are checked before pooling. Reuse preserves fresh-zero backing
 * and CPU fencing. 128 slots / 128 MiB (max 32 MiB/target), 30 s idle expiry,
 * instant release on memory pressure. */
#define HM053_SLOTS 128
#define HM053_BUDGET (128ull<<20)
#define HM053_MAX_ENTRY (32ull<<20)
#define HM053_IDLE_US 30000000ull
extern int h053privateReset(hakios_metal_texture*,hakios_metal_device*);
__attribute__((visibility("default"))) int hackios053_private_pool_metrics(uint64_t*,unsigned,unsigned);
struct hm053slot {hakios_metal_texture*t;id device;unsigned w,h,format;MTLTextureUsage usage;uint64_t owner,bytes,at;BOOL deferred,compressed;};
static struct hm053slot hm053slots[HM053_SLOTS];
static int hm053defer=1;static uint64_t hm053deferred,hm053skip,hm053reuse,hm053reasons[7];
extern unsigned h053privateReason(hakios_metal_texture*,hakios_metal_device*);
static pthread_mutex_t hm053lock=PTHREAD_MUTEX_INITIALIZER;
static uint64_t hm053bytes,hm053made,hm053hits,hm053reject,hm053evict;
static int hm053override=-1;
static BOOL hm053blocked,hm053armed;static dispatch_source_t hm053pressure;
static BOOL hm053enabled(void){int override=__atomic_load_n(&hm053override,__ATOMIC_ACQUIRE);if(override>=0)return override!=0;static BOOL value;static dispatch_once_t once;dispatch_once(&once,^{const char*p=getenv("HACKIOS_PRIVATE_POOL");value=p?(!strcmp(p,"1")):YES;});return value;}
static void hm053dispose(struct hm053slot*s,unsigned n){for(unsigned i=0;i<n;i++){hakios_metal_texture_free(s[i].t);[s[i].device release];}}
static void hm053detach(unsigned i,struct hm053slot*out,unsigned*n){out[(*n)++]=hm053slots[i];hm053bytes-=hm053slots[i].bytes;memset(&hm053slots[i],0,sizeof(hm053slots[i]));}
static void hm053schedule(void);
static void hm053timer(void*unused){(void)unused;@autoreleasepool{struct hm053slot gone[HM053_SLOTS];unsigned n=0;uint64_t now=l17us();pthread_mutex_lock(&hm053lock);hm053armed=NO;for(unsigned i=0;i<HM053_SLOTS;i++)if(hm053slots[i].t&&now-hm053slots[i].at>=HM053_IDLE_US)hm053detach(i,gone,&n);hm053schedule();pthread_mutex_unlock(&hm053lock);hm053dispose(gone,n);}}
static void hm053schedule(void){if(hm053armed||!hm053bytes)return;uint64_t first=UINT64_MAX;for(unsigned i=0;i<HM053_SLOTS;i++)if(hm053slots[i].t&&hm053slots[i].at<first)first=hm053slots[i].at;uint64_t now=l17us(),at=first+HM053_IDLE_US;hm053armed=YES;dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW,(int64_t)((at>now?at-now:1)*1000)),dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT,0),NULL,hm053timer);}
static void hm053watch(void){static dispatch_once_t once;dispatch_once(&once,^{hm053pressure=dispatch_source_create(DISPATCH_SOURCE_TYPE_MEMORYPRESSURE,0,DISPATCH_MEMORYPRESSURE_NORMAL|DISPATCH_MEMORYPRESSURE_WARN|DISPATCH_MEMORYPRESSURE_CRITICAL,dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT,0));if(hm053pressure){dispatch_source_set_event_handler(hm053pressure,^{@autoreleasepool{unsigned long flags=dispatch_source_get_data(hm053pressure);struct hm053slot gone[HM053_SLOTS];unsigned n=0;pthread_mutex_lock(&hm053lock);if(flags&(DISPATCH_MEMORYPRESSURE_WARN|DISPATCH_MEMORYPRESSURE_CRITICAL)){hm053blocked=YES;for(unsigned i=0;i<HM053_SLOTS;i++)if(hm053slots[i].t)hm053detach(i,gone,&n);}else if(flags&DISPATCH_MEMORYPRESSURE_NORMAL)hm053blocked=NO;pthread_mutex_unlock(&hm053lock);hm053dispose(gone,n);}});dispatch_resume(hm053pressure);}});}
static BOOL hm053formatOk(MTLPixelFormat f){return f==MTLPixelFormatBGRA8Unorm||f==MTLPixelFormatBGRA8Unorm_sRGB||f==MTLPixelFormatRGBA8Unorm||f==MTLPixelFormatRGBA8Unorm_sRGB||f==MTLPixelFormatRGBA16Float||f==MTLPixelFormatR8Unorm||f==MTLPixelFormatRG8Unorm||f==MTLPixelFormatR16Float||f==MTLPixelFormatRG16Float||f==MTLPixelFormatR32Float||f==MTLPixelFormatRGB10A2Unorm||f==MTLPixelFormatRG11B10Float||f==MTLPixelFormatBGR10_XR||f==MTLPixelFormatBGRA10_XR;}
static BOOL hm053eligible(MTLTextureDescriptor*d,MTLTextureUsage usage){return hm053enabled()&&d.storageMode==MTLStorageModePrivate&&d.textureType==MTLTextureType2D&&hm053formatOk(d.pixelFormat)&&d.mipmapLevelCount==1&&d.sampleCount==1&&d.arrayLength==1&&d.depth==1&&(usage==(MTLTextureUsageShaderRead|MTLTextureUsageRenderTarget)||usage==MTLTextureUsageRenderTarget);}
static hakios_metal_texture*hm053take(MTLTextureDescriptor*d,MTLTextureUsage usage,id device,BOOL wantCompressed){
 hm053watch();struct hm053slot got={0};uint64_t owner=[device hmPoolOwner018];pthread_mutex_lock(&hm053lock);
 if(!hm053blocked)for(unsigned i=0;i<HM053_SLOTS;i++){struct hm053slot*s=&hm053slots[i];if(s->t&&s->owner==owner&&s->w==d.width&&s->h==d.height&&s->format==d.pixelFormat&&s->usage==usage&&s->compressed==wantCompressed){if(__atomic_load_n(&hm053defer,__ATOMIC_ACQUIRE)&&!h054privateReady(s->t,[device hakiosDevice])){__atomic_add_fetch(&hm053skip,1,__ATOMIC_RELAXED);continue;}unsigned n=0;hm053detach(i,&got,&n);break;}}
 pthread_mutex_unlock(&hm053lock);if(!got.t){__atomic_add_fetch(&hm053made,1,__ATOMIC_RELAXED);return NULL;}
 if(!h054privateReady(got.t,[device hakiosDevice])||h053privateReset(got.t,[device hakiosDevice])){hm053dispose(&got,1);__atomic_add_fetch(&hm053reject,1,__ATOMIC_RELAXED);return NULL;}
 [got.device release];if(got.deferred)__atomic_add_fetch(&hm053reuse,1,__ATOMIC_RELAXED);__atomic_add_fetch(&hm053hits,1,__ATOMIC_RELAXED);return got.t;
}
static void hm053give(hakios_metal_texture*t,id device,MTLTextureUsage usage){
 uint64_t bytes=h018bytes(t);BOOL ready=h054privateReady(t,[device hakiosDevice]),deferred=NO;
 if(!ready){unsigned reason=h053privateReason(t,[device hakiosDevice]);for(unsigned i=0;i<7;i++)if(reason&(1u<<i))__atomic_add_fetch(&hm053reasons[i],1,__ATOMIC_RELAXED);
  deferred=__atomic_load_n(&hm053defer,__ATOMIC_ACQUIRE)&&reason&&!(reason&(1u|8u|16u|32u));}
 if(!hm053enabled()||!bytes||bytes>HM053_MAX_ENTRY||(!ready&&!deferred)){__atomic_add_fetch(&hm053reject,1,__ATOMIC_RELAXED);hakios_metal_texture_free(t);return;}
 BOOL compressed=h053isCompressed(t)!=0;
 struct hm053slot in={t,[device retain],hakios_metal_texture_width(t),hakios_metal_texture_height(t),hakios_metal_texture_format(t),usage,[device hmPoolOwner018],bytes,l17us(),deferred,compressed},gone[HM053_SLOTS];unsigned n=0;BOOL kept=NO;
 pthread_mutex_lock(&hm053lock);if(hm053pressure&&!hm053blocked&&hm053enabled()){
  for(;;){int hole=-1,old=-1;for(unsigned i=0;i<HM053_SLOTS;i++){if(!hm053slots[i].t){if(hole<0)hole=i;}else if(old<0||hm053slots[i].at<hm053slots[old].at)old=i;}
   if(hole>=0&&hm053bytes+bytes<=HM053_BUDGET){hm053slots[hole]=in;hm053bytes+=bytes;kept=YES;if(deferred)__atomic_add_fetch(&hm053deferred,1,__ATOMIC_RELAXED);hm053schedule();break;}
   if(old<0)break;hm053detach(old,gone,&n);hm053evict++;
  }
 }pthread_mutex_unlock(&hm053lock);hm053dispose(gone,n);if(!kept)hm053dispose(&in,1);
}
__attribute__((visibility("default"))) int hackios053_private_pool_control(int enabled){
 if(enabled!=0&&enabled!=1)return 1;__atomic_store_n(&hm053override,enabled,__ATOMIC_RELEASE);if(!enabled){uint64_t data[8];return hackios053_private_pool_metrics(data,8,1);}return 0;
}
__attribute__((visibility("default"))) int hackios053_private_pool_metrics(uint64_t*out,unsigned n,unsigned purge){
 if(!out||n<8)return 1;struct hm053slot gone[HM053_SLOTS];unsigned count=0;pthread_mutex_lock(&hm053lock);
 if(purge)for(unsigned i=0;i<HM053_SLOTS;i++)if(hm053slots[i].t)hm053detach(i,gone,&count);
 unsigned slots=0;for(unsigned i=0;i<HM053_SLOTS;i++)slots+=hm053slots[i].t!=NULL;
 out[0]=slots;out[1]=hm053bytes;out[2]=__atomic_load_n(&hm053made,__ATOMIC_RELAXED);out[3]=__atomic_load_n(&hm053hits,__ATOMIC_RELAXED);out[4]=__atomic_load_n(&hm053reject,__ATOMIC_RELAXED);out[5]=hm053evict;out[6]=hm053blocked;out[7]=hm053enabled();pthread_mutex_unlock(&hm053lock);hm053dispose(gone,count);return 0;
}

__attribute__((visibility("default"))) int hackios053_private_deferred_control(int enabled){
 if(enabled!=0&&enabled!=1)return 1;__atomic_store_n(&hm053defer,enabled,__ATOMIC_RELEASE);
 if(!enabled){uint64_t v[8];return hackios053_private_pool_metrics(v,8,1);}return 0;
}
__attribute__((visibility("default"))) int hackios053_private_deferred_metrics(uint64_t*out,unsigned n){
 if(!out||n<11)return 1;out[0]=__atomic_load_n(&hm053defer,__ATOMIC_ACQUIRE);out[1]=__atomic_load_n(&hm053deferred,__ATOMIC_RELAXED);out[2]=__atomic_load_n(&hm053skip,__ATOMIC_RELAXED);out[3]=__atomic_load_n(&hm053reuse,__ATOMIC_RELAXED);
 for(unsigned i=0;i<7;i++)out[4+i]=__atomic_load_n(&hm053reasons[i],__ATOMIC_RELAXED);return 0;
}
