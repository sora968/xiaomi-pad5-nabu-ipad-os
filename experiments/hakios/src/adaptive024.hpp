// Experimental userspace-only selection. No GPU resource ownership in the cache.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <limits>
namespace adaptive024 {
constexpr uint64_t kTokenBit=1ull<<63;
// Keep learned GMEM vs sysmem verdicts warm for 10 min (bounded by kEntries=64, ~4 KB) so
// returning to App Library / Widgets never triggers a 3-frame sysmem cold hitch.
constexpr uint64_t kIdleNs=600000000000ull,kPendingNs=10000000000ull;
constexpr size_t kQueues=16,kEntries=64,kPending=256;
struct Average {
    unsigned n=0;double us=0;
    void add(double value){us=n?us*.75+value*.25:value;n=std::min(3u,n+1);}
};
struct Choice {uint64_t token=0;bool gmem=false;};
struct Info {size_t queues=0,entries=0,pending=0;uint64_t begun=0,completed=0,discarded=0,resets=0;};
class Registry {
    struct Entry {uint64_t serial=0,signature=0,version=0,used=0,choices=0;Average cost[2];};
    struct Queue {uint64_t used=0;std::map<uint64_t,Entry> entries;};
    struct Pending {uintptr_t queue,command;uint64_t key,serial,version,created;bool gmem,sealed=false;};
    std::map<uintptr_t,Queue> queues_;
    std::map<uint64_t,Pending> pending_;
    uint64_t serial_=0,tokens_=0;Info totals_;
    void expire(uint64_t now) {
        for(auto i=pending_.begin();i!=pending_.end();) {
            if(now<i->second.created||now-i->second.created>=kPendingNs){i=pending_.erase(i);totals_.discarded++;}else ++i;
        }
        for(auto q=queues_.begin();q!=queues_.end();) {
            for(auto e=q->second.entries.begin();e!=q->second.entries.end();) {
                if(now<e->second.used||now-e->second.used>=kIdleNs)e=q->second.entries.erase(e);else ++e;
            }
            if(q->second.entries.empty())q=queues_.erase(q);else ++q;
        }
    }
    Entry* entry(const Pending& p) {
        auto q=queues_.find(p.queue);if(q==queues_.end())return nullptr;
        auto e=q->second.entries.find(p.key);
        return e!=q->second.entries.end()&&e->second.serial==p.serial?&e->second:nullptr;
    }
    bool hasPendingProbe(uintptr_t queue,uint64_t serial) const {
        for(const auto& [id,p]:pending_){(void)id;if(p.queue==queue&&p.serial==serial&&p.gmem)return true;}
        return false;
    }
public:
    static bool better(const Average& s,const Average& g) {
        // Compensate for added recording CPU and require at least 12.5% GPU savings (025 experiment).
        // This is a conservative GPU selection rule, not a CPU timing estimate.
        return s.n>=3&&g.n>=3&&s.us-g.us>=500.&&g.us<=s.us*.875;
    }
    Choice begin(uintptr_t queue,uintptr_t command,uint64_t key,uint64_t now) {
        expire(now);
        if(!queue||!command||!key||pending_.size()>=kPending)return {};
        if(!queues_.count(queue)&&queues_.size()>=kQueues)return {};
        Queue& q=queues_[queue];q.used=now;
        if(!q.entries.count(key)&&q.entries.size()>=kEntries) {
            auto victim=std::min_element(q.entries.begin(),q.entries.end(),[](const auto&a,const auto&b){return a.second.used<b.second.used;});
            q.entries.erase(victim);
        }
        Entry& e=q.entries[key];if(!e.serial)e.serial=++serial_;e.used=now;++e.choices;
        bool gm=false;
        if(e.cost[0].n>=3&&e.cost[0].us>=1500.) {
            if(e.cost[1].n<3)gm=!hasPendingProbe(queue,e.serial);
            else {
                gm=better(e.cost[0],e.cost[1]);
                // Back off exploration when a clear winner is established to
                // eliminate periodic 1% low-frame spikes on 120 Hz displays.
                const double faster=std::min(e.cost[0].us,e.cost[1].us);
                const double slower=std::max(e.cost[0].us,e.cost[1].us);
                const double gap=slower-faster;
                const uint64_t probeEvery=(gap>=1500.)?1024u:(gap>=500.?512u:128u);
                if(e.choices%probeEvery==0)gm=!gm;
                if(gm&&!better(e.cost[0],e.cost[1])&&hasPendingProbe(queue,e.serial))gm=false;
            }
        }
        uint64_t token=kTokenBit|++tokens_;
        pending_.emplace(token,Pending{queue,command,key,e.serial,e.version,now,gm,false});++totals_.begun;
        return {token,gm};
    }
    void seal(uint64_t token,uint64_t signature,bool actualGmem,bool eligible,uint64_t now) {
        auto p=pending_.find(token);if(p==pending_.end())return;
        Entry* e=entry(p->second);
        if(!e||!eligible||!signature||p->second.gmem!=actualGmem){pending_.erase(p);++totals_.discarded;return;}
        if(e->signature!=signature){e->signature=signature;++e->version;e->cost[0]={};e->cost[1]={};++totals_.resets;}
        e->used=now;p->second.version=e->version;p->second.sealed=true;
    }
    bool complete(uintptr_t queue,uint64_t token,bool gmem,double us,uint64_t now) {
        auto p=pending_.find(token);if(p==pending_.end())return false;
        Pending item=p->second;pending_.erase(p);Entry* e=entry(item);
        if(!e||queue!=item.queue||!item.sealed||gmem!=item.gmem||e->version!=item.version||
           !std::isfinite(us)||us<=0||now<item.created||now-item.created>=kPendingNs){++totals_.discarded;return false;}
        e->used=now;e->cost[gmem].add(us);++totals_.completed;return true;
    }
    void forgetQueue(uintptr_t queue) {
        queues_.erase(queue);
        for(auto i=pending_.begin();i!=pending_.end();)if(i->second.queue==queue){i=pending_.erase(i);++totals_.discarded;}else ++i;
    }
    void forgetCommand(uintptr_t command) {
        for(auto i=pending_.begin();i!=pending_.end();)if(i->second.command==command){i=pending_.erase(i);++totals_.discarded;}else ++i;
    }
    Info info()const{Info r=totals_;r.queues=queues_.size();r.pending=pending_.size();for(const auto&[k,q]:queues_){(void)k;r.entries+=q.entries.size();}return r;}
};
int mode(); // 0 unchanged, 1 measured, 2 forced eligible GMEM, 3 forced sysmem.
uint64_t nowNs();
Choice begin(const void* queue,const void* command,uint64_t key);
void seal(uint64_t token,uint64_t signature,bool actualGmem,bool eligible);
void complete(const void* queue,uint64_t token,bool gmem,double us);
void forgetQueue(const void* queue);
void forgetCommand(const void* command);
Info info();
inline uint64_t mix(uint64_t h,uint64_t v){return (h^v)*1099511628211ull;}
}
