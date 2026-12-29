#include "../src/parked_volume.hpp"
#include <cassert>
#include <cstdio>
#include <limits>
static bool eq(float x,float y) {return std::fabs(x-y)<0.00001f;}
static float prior(float d){
    const float edge=std::clamp((35.0f-d)/10.5f,0.f,1.f);
    return 0.7f*(1.5f/std::max(1.5f,d))*edge*edge;
}
int main(){
    using fm::parked_spotify_gain;
    for(int r=5;r<=100;r++){
        float prev=0.7f;
        for(int i=0;i<=100*r+2;i++){
            const float d=i/100.0f;
            const float g=parked_spotify_gain(d,float(r),0.7f);
            assert(std::isfinite(g) && g>=0 && g<=prev && g<=0.7f);
            if(d<=1.5f)assert(eq(g,0.7f));
            if(d>=r)assert(g==0);
            if(d>1.5f && d<r)assert(g>0 && g<prev);
            assert(parked_spotify_gain(d,float(r),0.f)==0.f);
            prev=g;
        }
    }
    assert(parked_spotify_gain(std::numeric_limits<float>::quiet_NaN(),25,0.7f)==0.f);
    for(float d: {1.5f,2.9f,5.f,10.5f,11.7f,15.f,20.1f,24.9f,25.f,30.f}) {
        const auto g=parked_spotify_gain(d,25,0.7f);
        std::printf("%4.1fm %.6f -> %.6f (%.1f%% of former distance gain)\n",d,prior(d),g,100.f*g/prior(d));
        assert(g<=prior(d));
    }
    assert(parked_spotify_gain(11.7f,25,0.7f)<0.5f*prior(11.7f));
    assert(parked_spotify_gain(20.f,25,0.7f)<0.1f*prior(20.f));
    puts("PASS smooth falloff for all supported ranges, silence, original close level and cutoff.");
}
