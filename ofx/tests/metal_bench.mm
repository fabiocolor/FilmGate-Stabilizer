#include "gatelock_metal.h"
#include "gatelock_core.h"
#import <Metal/Metal.h>
#include <chrono>
#include <iostream>
#include <algorithm>
#include <vector>
#include <cmath>
using namespace gatelock;
using Clock=std::chrono::steady_clock;
template<class F> double measure(int n,F f) {std::vector<double> t;for(int i=0;i<n;++i){auto a=Clock::now();f();t.push_back(std::chrono::duration<double,std::milli>(Clock::now()-a).count());}std::sort(t.begin(),t.end());return t[t.size()/2];}
int main() { @autoreleasepool {
std::cout<<"{\"device\":\""<<metal::deviceName()<<"\",\"rows\":[";
bool comma=false;
for(auto size:std::vector<std::pair<int,int>>{{1920,1080},{3840,2160},{3840,2880},{6221,4704}}){int w=size.first,h=size.second;size_t n=size_t(w)*h*4;std::vector<float>s(n),cpu(n),gpu(n);for(size_t i=0;i<n;++i)s[i]=(i%4==3)?1.f:float(std::sin(i*.17)*.4+.5);
auto cpuRun=[&]{shiftInto([&](int y){return s.data()+size_t(h-1-y)*w*4;},[&](int y){return cpu.data()+size_t(h-1-y)*w*4;},w,h,4,3,true,.37,-.63,32,true);};
auto staged=[&]{metal::shiftHost(s.data(),gpu.data(),w,h,w*16,w*16,4,.37,-.63,32,true);};
staged();double c=measure(3,cpuRun),g=measure(7,staged);double err=0;for(size_t i=0;i<n;++i)err=std::max(err,double(std::abs(cpu[i]-gpu[i])));
auto d=MTLCreateSystemDefaultDevice();auto q=[d newCommandQueue];auto src=[d newBufferWithBytes:s.data() length:n*4 options:MTLResourceStorageModeShared];auto dst=[d newBufferWithLength:n*4 options:MTLResourceStorageModeShared];
auto native=[&]{metal::shift((__bridge void*)src,(__bridge void*)dst,w,h,w*16,w*16,.37,-.63,32,(__bridge void*)q,true);};native();double nt=measure(7,native);
if(comma)std::cout<<",";comma=true;std::cout<<"{\"width\":"<<w<<",\"height\":"<<h<<",\"cpu_ms\":"<<c<<",\"metal_staged_ms\":"<<g<<",\"metal_native_ms\":"<<nt<<",\"staged_speedup\":"<<c/g<<",\"native_speedup\":"<<c/nt<<",\"max_error\":"<<err<<"}"<<std::flush;
if(err>3e-5)return 2;
}std::cout<<"]}\n";
} }
