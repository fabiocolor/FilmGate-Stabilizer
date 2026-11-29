#include "gatelock_metal.h"
#include "gatelock_similarity.h"
#import <Metal/Metal.h>
#include <map>
#include <mutex>
#include <cstring>
#include <cstdlib>
#include <unistd.h>

namespace gatelock { namespace metal {
namespace {
const char* source = R"METAL(
#include <metal_stdlib>
using namespace metal;
struct P { int w,h,ss,ds,L,ix,iy,border; float kx[64],ky[64]; };
int reflect101(int i,int n) { if(n==1)return 0; int p=2*n-2;i%=p;if(i<0)i+=p;return i<n?i:p-i; }
kernel void horizontal(device const float* src [[buffer(0)]],device float4* mid [[buffer(1)]],
 constant P& p [[buffer(2)]],device atomic_uint* opaque [[buffer(3)]],uint2 pos [[thread_position_in_grid]]) {
 int x=pos.x,r=pos.y;if(x>=p.w||r>=p.h)return;
 device const float* row=src+size_t(r)*p.ss;
 if(row[x*4+3]!=1.f)atomic_store_explicit(opaque,0u,memory_order_relaxed);
 float4 a=0;
 for(int k=0;k<2*p.L;++k) { int j=4*reflect101(x-p.L+k,p.w); a+=p.kx[k]*float4(row[j],row[j+1],row[j+2],row[j+3]); }
 mid[size_t(r)*p.w+x]=a;
}
kernel void vertical(device const float4* mid [[buffer(0)]],device float* dst [[buffer(1)]],
 constant P& p [[buffer(2)]],device atomic_uint* opaque [[buffer(3)]],uint2 pos [[thread_position_in_grid]]) {
 int x=pos.x,r=pos.y;if(x>=p.w||r>=p.h)return;
 int y=p.h-1-r,sx=x-p.ix,sy=y-p.iy; bool op=atomic_load_explicit(opaque,memory_order_relaxed)!=0;
 device float* out=dst+size_t(r)*p.ds+4*x;
 float4 a=0;
 if(sx>=0&&sx<p.w&&sy>=0&&sy<p.h) {
  for(int k=0;k<2*p.L;++k) { int ty=reflect101(sy-p.L+k,p.h); a+=p.ky[k]*mid[size_t(p.h-1-ty)*p.w+sx]; }
  if(op)a.w=1.f;
 } else if(op&&p.border)a.w=1.f;
 out[0]=a.x;out[1]=a.y;out[2]=a.z;out[3]=a.w;
}
struct S {
 int w,h,ss,ds,lobes,border,phases;
 float xx,xy,xOffset,yx,yy,yOffset;
};
kernel void similarityY(device const float* src [[buffer(0)]],device float4* mid [[buffer(1)]],
 constant S& p [[buffer(2)]],device atomic_uint* opaque [[buffer(3)]],
 device const float* table [[buffer(4)]],uint2 pos [[thread_position_in_grid]]) {
 int j=pos.x,y=pos.y,n=2*p.lobes,span=p.w+n;
 if(j>=span||y>=p.h)return;
 int x=j-p.lobes,srcX=reflect101(x,p.w);
 if(x>=0&&x<p.w&&src[size_t(y)*p.ss+4*x+3]!=1.f)
  atomic_store_explicit(opaque,0u,memory_order_relaxed);
 float sy=p.yx*x+p.yy*y+p.yOffset;
 int center=int(ceil(sy)),phase=int((center-sy)*p.phases+.5f);
 device const float* weights=table+phase*n;
 float4 sum=0;
 for(int k=0;k<n;++k) {
  int row=p.h-1-reflect101(center-p.lobes+k,p.h);
  device const float* pixel=src+size_t(row)*p.ss+4*srcX;
  sum+=weights[k]*float4(pixel[0],pixel[1],pixel[2],pixel[3]);
 }
 mid[size_t(y)*span+j]=sum;
}
kernel void similarityX(device const float4* mid [[buffer(0)]],device float* dst [[buffer(1)]],
 constant S& p [[buffer(2)]],device atomic_uint* opaque [[buffer(3)]],
 device const float* table [[buffer(4)]],uint2 pos [[thread_position_in_grid]]) {
 int x=pos.x,y=pos.y,n=2*p.lobes;
 if(x>=p.w||y>=p.h)return;
 float sx=p.xx*x+p.xy*y+p.xOffset,sy=p.yx*sx+p.yy*y+p.yOffset;
 bool covered=sx>=-.5f&&sx<p.w-.5f&&sy>=-.5f&&sy<p.h-.5f;
 float4 sum=0;
 if(covered) {
  int center=int(ceil(sx)),phase=int((center-sx)*p.phases+.5f);
  device const float* weights=table+phase*n;
  device const float4* row=mid+size_t(y)*(p.w+n)+center;
  for(int k=0;k<n;++k)sum+=weights[k]*row[k];
 }
 if(atomic_load_explicit(opaque,memory_order_relaxed)!=0)sum.w=covered||p.border?1.f:0.f;
 device float* out=dst+size_t(p.h-1-y)*p.ds+4*x;
 out[0]=sum.x;out[1]=sum.y;out[2]=sum.z;out[3]=sum.w;
}
)METAL";
struct Pipelines { id<MTLComputePipelineState> h,v,similarityY,similarityX; };
id<MTLDevice> defaultDevice() { static id<MTLDevice> d=MTLCreateSystemDefaultDevice();return d; }
id<MTLCommandQueue> defaultQueue() { static id<MTLCommandQueue> q=[defaultDevice() newCommandQueue];return q; }
Pipelines pipelines(id<MTLDevice> device) {
 static std::mutex mutex;static std::map<void*,Pipelines> cache;
 std::lock_guard<std::mutex> lock(mutex);void* key=(__bridge void*)device;
 auto it=cache.find(key);if(it!=cache.end())return it->second;
 NSError* error=nil;MTLCompileOptions* options=[MTLCompileOptions new];options.fastMathEnabled=NO;
 id<MTLLibrary> lib=[device newLibraryWithSource:[NSString stringWithUTF8String:source] options:options error:&error];
 if(!lib)throw std::runtime_error("Metal compile: "+std::string(error.localizedDescription.UTF8String));
 Pipelines p{[device newComputePipelineStateWithFunction:[lib newFunctionWithName:@"horizontal"] error:&error],
             [device newComputePipelineStateWithFunction:[lib newFunctionWithName:@"vertical"] error:&error],
             [device newComputePipelineStateWithFunction:[lib newFunctionWithName:@"similarityY"] error:&error],
             [device newComputePipelineStateWithFunction:[lib newFunctionWithName:@"similarityX"] error:&error]};
 if(!p.h||!p.v||!p.similarityY||!p.similarityX)throw std::runtime_error("Metal compute pipeline creation failed");cache.emplace(key,p);return p;
}
void complete(id<MTLCommandBuffer> cmd) {
 if(!cmd)throw std::runtime_error("Metal command allocation failed");
 [cmd commit];[cmd waitUntilCompleted];
 if(cmd.status!=MTLCommandBufferStatusCompleted)throw std::runtime_error("Metal command failed: "+std::string(cmd.error.localizedDescription.UTF8String));
}
void validate(id<MTLCommandQueue> q,id<MTLBuffer> b,int w,int h,int stride,size_t offset=0) {
 if(!q||!b||w<=0||h<=0||stride<w*16||b.device!=q.device||size_t(h-1)*size_t(stride)+size_t(w)*16+offset>b.length)
  throw std::runtime_error("Metal image has invalid device, bounds or stride");
}
struct Params { int w,h,ss,ds,L,ix,iy,border;float kx[64],ky[64]; };
struct SimilarityParams { int w,h,ss,ds,lobes,border,phases; Similarity map; };
}
bool available() { const char* v=std::getenv("GATELOCK_OFX_BACKEND");return !(v&&!std::strcmp(v,"cpu"))&&defaultDevice()&&defaultQueue(); }
const char* deviceName() { return defaultDevice().name.UTF8String; }
void readRect(const void* src,int h,int stride,int x,int y,int w,int rh,float* out,void* queue) { @autoreleasepool {
 id<MTLCommandQueue> q=(__bridge id<MTLCommandQueue>)queue;id<MTLBuffer> s=(__bridge id<MTLBuffer>)src;
 validate(q,s,x+w,h,stride);
 if(x<0||y<0||rh<=0||y+rh>h)throw std::runtime_error("Metal invalid probe rectangle");
 id<MTLBuffer> stage=[q.device newBufferWithLength:size_t(w)*rh*16 options:MTLResourceStorageModeShared];
 if(!stage)throw std::runtime_error("Metal probe allocation failed");
 auto cmd=[q commandBuffer];auto b=[cmd blitCommandEncoder];
 for(int r=0;r<rh;++r)[b copyFromBuffer:s sourceOffset:size_t(h-1-y-r)*stride+size_t(x)*16 toBuffer:stage destinationOffset:size_t(r)*w*16 size:size_t(w)*16];
 [b endEncoding];complete(cmd);std::memcpy(out,stage.contents,size_t(w)*rh*16);
} }
void copy(const void* src,void* dst,int w,int h,int ss,int ds,void* queue) { @autoreleasepool {
 id<MTLCommandQueue> q=(__bridge id<MTLCommandQueue>)queue;id<MTLBuffer> s=(__bridge id<MTLBuffer>)src,d=(__bridge id<MTLBuffer>)dst;
 validate(q,s,w,h,ss);validate(q,d,w,h,ds);auto cmd=[q commandBuffer];auto b=[cmd blitCommandEncoder];
 for(int r=0;r<h;++r)[b copyFromBuffer:s sourceOffset:size_t(r)*ss toBuffer:d destinationOffset:size_t(r)*ds size:size_t(w)*16];
 [b endEncoding];complete(cmd);
} }
void shiftBuffers(const void* src,void* dst,int w,int h,int ss,int ds,double dx,double dy,int lobes,void* queue,bool border,size_t sourceOffset,size_t destOffset,const Similarity* similarity) { @autoreleasepool {
 id<MTLCommandQueue> q=(__bridge id<MTLCommandQueue>)queue;id<MTLBuffer> s=(__bridge id<MTLBuffer>)src,d=(__bridge id<MTLBuffer>)dst;
 validate(q,s,w,h,ss,sourceOffset);validate(q,d,w,h,ds,destOffset);
 auto pipes=pipelines(q.device);
 if(similarity) {
  SimilarityParams p{w,h,ss/4,ds/4,lobes,border,kSimilarityPhases,*similarity};
  const auto& taps=similarityTaps(lobes);
  id<MTLBuffer> weights=[q.device newBufferWithBytes:taps.data() length:taps.size()*sizeof(float) options:MTLResourceStorageModeShared];
  id<MTLBuffer> mid=[q.device newBufferWithLength:size_t(w+2*lobes)*h*16 options:MTLResourceStorageModePrivate];
  unsigned one=1;
  id<MTLBuffer> opacity=[q.device newBufferWithBytes:&one length:sizeof(one) options:MTLResourceStorageModeShared];
  if(!weights)throw std::runtime_error("Metal rotate-and-scale weights allocation failed for " + std::to_string(taps.size()) + " taps");
  if(!mid||!opacity)throw std::runtime_error("Metal rotate-and-scale working buffer allocation failed");
  auto cmd=[q commandBuffer];
  for(int pass=0;pass<2;++pass) {
   auto enc=[cmd computeCommandEncoder];
   [enc setComputePipelineState:pass?pipes.similarityX:pipes.similarityY];
   [enc setBuffer:pass?mid:s offset:pass?0:sourceOffset atIndex:0];
   [enc setBuffer:pass?d:mid offset:pass?destOffset:0 atIndex:1];
   [enc setBytes:&p length:sizeof(p) atIndex:2];
   [enc setBuffer:opacity offset:0 atIndex:3];
   [enc setBuffer:weights offset:0 atIndex:4];
   [enc dispatchThreads:MTLSizeMake(pass?w:w+2*lobes,h,1) threadsPerThreadgroup:MTLSizeMake(32,4,1)];
   [enc endEncoding];
  }
  complete(cmd);
  return;
 }
 Params p{};p.w=w;p.h=h;p.ss=ss/4;p.ds=ds/4;p.L=lobes;p.ix=int(std::floor(dx));p.iy=int(std::floor(dy));p.border=border;
 auto kx=taps(dx-p.ix,lobes),ky=taps(dy-p.iy,lobes);std::copy(kx.begin(),kx.end(),p.kx);std::copy(ky.begin(),ky.end(),p.ky);
 id<MTLBuffer> mid=[q.device newBufferWithLength:size_t(w)*h*16 options:MTLResourceStorageModePrivate];
 unsigned one=1;id<MTLBuffer> opacity=[q.device newBufferWithBytes:&one length:sizeof(one) options:MTLResourceStorageModeShared];
 if(!mid||!opacity)throw std::runtime_error("Metal working buffer allocation failed");
 auto cmd=[q commandBuffer];
 for(int pass=0;pass<2;++pass) {
  auto enc=[cmd computeCommandEncoder];[enc setComputePipelineState:pass?pipes.v:pipes.h];
  [enc setBuffer:pass?mid:s offset:pass?0:sourceOffset atIndex:0];[enc setBuffer:pass?d:mid offset:pass?destOffset:0 atIndex:1];
  [enc setBytes:&p length:sizeof(p) atIndex:2];[enc setBuffer:opacity offset:0 atIndex:3];
  [enc dispatchThreads:MTLSizeMake(w,h,1) threadsPerThreadgroup:MTLSizeMake(32,4,1)];[enc endEncoding];
 }
 complete(cmd);
} }
void shift(const void* src,void* dst,int w,int h,int ss,int ds,double dx,double dy,int lobes,void* queue,bool border,const Similarity* similarity) {
 shiftBuffers(src,dst,w,h,ss,ds,dx,dy,lobes,queue,border,0,0,similarity);
}
const char* shiftHost(const void* src,void* dst,int w,int h,int ss,int ds,int channels,double dx,double dy,int lobes,bool border,const Similarity* similarity) { @autoreleasepool {
 auto q=defaultQueue();size_t bytes=size_t(w)*h*16;
 // Import existing page-backed RGBA host memory on unified-memory Macs. The
 // shader accesses only the validated image span; padding is never written.
 // Synchronous completion keeps both host allocations alive until GPU completion.
 if(channels==4 && ss>0 && ds>0 && q.device.hasUnifiedMemory) {
  const size_t page=size_t(sysconf(_SC_PAGESIZE));
  auto import=[&](const void* pointer,int stride,size_t& offset) -> id<MTLBuffer> {
   uintptr_t address=reinterpret_cast<uintptr_t>(pointer),base=address-address%page;offset=address-base;
   size_t length=(offset+size_t(h-1)*stride+size_t(w)*16+page-1)/page*page;
   return [q.device newBufferWithBytesNoCopy:reinterpret_cast<void*>(base) length:length options:MTLResourceStorageModeShared deallocator:nil];
  };
  size_t so=0,doff=0;auto sourceBuffer=import(src,ss,so),destBuffer=import(dst,ds,doff);
  if(sourceBuffer&&destBuffer) {shiftBuffers((__bridge void*)sourceBuffer,(__bridge void*)destBuffer,w,h,ss,ds,dx,dy,lobes,(__bridge void*)q,border,so,doff,similarity);return "host-shared";}
 }

 id<MTLBuffer> s=[q.device newBufferWithLength:bytes options:MTLResourceStorageModeShared],d=[q.device newBufferWithLength:bytes options:MTLResourceStorageModeShared];
 if(!s||!d)throw std::runtime_error("Metal host-image allocation failed");
 for(int r=0;r<h;++r) {
  const float* in=reinterpret_cast<const float*>(static_cast<const char*>(src)+static_cast<long long>(r)*ss);float* out=static_cast<float*>(s.contents)+size_t(r)*w*4;
  if(channels==4)std::memcpy(out,in,size_t(w)*16);
  else for(int x=0;x<w;++x){for(int c=0;c<3;++c)out[4*x+c]=in[channels*x+c];out[4*x+3]=1.f;}
 }
 shift((__bridge void*)s,(__bridge void*)d,w,h,w*16,w*16,dx,dy,lobes,(__bridge void*)q,border,similarity);
 for(int r=0;r<h;++r) {
  const float* in=static_cast<const float*>(d.contents)+size_t(r)*w*4;float* out=reinterpret_cast<float*>(static_cast<char*>(dst)+static_cast<long long>(r)*ds);
  if(channels==4)std::memcpy(out,in,size_t(w)*16);else for(int x=0;x<w;++x)for(int c=0;c<3;++c)out[channels*x+c]=in[4*x+c];
 }
 return "host-staged";
} }
} }
