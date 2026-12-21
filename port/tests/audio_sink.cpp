#include "../src/platform/audio_sink.hpp"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>
using namespace fm::platform;
struct Fake {
    unsigned opens=0,closes=0,flushes=0;
    uint32_t channels=0,rate=0;
    size_t queued=0,written=0;
    float gain=1;
    std::vector<float> last;
};
static Fake fake;
static uint32_t open(void*,uint32_t r,uint16_t c) { ++fake.opens; fake.rate=r; fake.channels=c; fake.queued=0; return 7; }
static size_t write(void*,uint32_t,const float* p,size_t n) {
    fake.written+=n; fake.queued+=n; fake.last.assign(p,p+n);
    return n;
}
static size_t queued(void*,uint32_t) { return fake.queued; }
static void flush(void*,uint32_t) { ++fake.flushes; fake.queued=0; }
static void volume(void*,uint32_t,float v) { fake.gain=v; }
static void close(void*,uint32_t) { ++fake.closes; fake.queued=0; }
static void require(bool yes,const char* what) { if(!yes) { std::fprintf(stderr,"%s\n",what); std::exit(1); } }
int main() {
    const AudioOps ops{nullptr,open,write,queued,flush,volume,close};
    install_audio_ops(&ops);
    {
        Output out;
        require(out.open(1,48000),"mono stream opens");
        size_t frames=0;
        auto* data=out.acquire(0,&frames);
        require(data && frames==2400,"50ms buffer measured using source rate");
        data[0]=32767; data[1]=0;
        out.submit(2,100,1,{});
        require(fake.written==2 && fake.channels==1,"native channel count retained");
        require(fake.last[0]>.78f && fake.last[0]<.79f,"source PCM and volume propagated");
        out.set_volume(.25f);
        fake.queued=0;
        for(int i=0;i<6;i++) {
            data=out.acquire(0,&frames);
            require(data,"freed queue buffers reused");
            out.submit(1,0,1,{});
        }
        require(!out.acquire(0,&frames),"outstanding queue cannot overwrite busy buffers");
        out.pause();
        require(fake.gain==0,"pause mutes the actual stream");
        out.resume();
        require(std::abs(fake.gain-.25f)<.001f,"resume restores selected output gain");
        out.flush();
        require(fake.queued==0,"flush drains actual sink");
        data=out.acquire(0,&frames);
        require(data,"flush releases queued slots");
        out.submit(frames,100,.7,{});
        require(out.open(2,96000),"rate/channel change opens new sink");
        data=out.acquire(0,&frames);
        require(data && frames==4800,"new buffer duration follows its new rate");
    }
    require(fake.opens==2 && fake.closes==2,"destructor closes current stream");
    remove_audio_ops(&ops);
    std::puts("native audio sink: passed");
}
