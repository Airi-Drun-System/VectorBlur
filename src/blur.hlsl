// VectorBlur: previous frame is read only by the motion estimator.
cbuffer Params : register(b0) {
 uint2 screenSize; uint2 lowSize;
 uint2 gridSize; float shutter; float maxRadius;
 float frameScale; uint taps; uint history; uint pad;
 uint2 coarseSize; uint2 coarseGrid;
};
Texture2D<float4> image : register(t0);
Texture2D<float> nowLuma : register(t1);
Texture2D<float> oldLuma : register(t2);
Texture2D<float4> motion : register(t3);
Texture2D<float> nowCoarse : register(t4);
Texture2D<float> oldCoarse : register(t5);
Texture2D<float4> coarseMotion : register(t6);
SamplerState linearClamp : register(s0);
RWTexture2D<float> outLuma : register(u0);
RWTexture2D<float4> outMotion : register(u1);
float luma(float3 c) { return dot(c,float3(.2126,.7152,.0722)); }
[numthreads(8,8,1)]
void Downsample(uint3 id : SV_DispatchThreadID) {
 if(any(id.xy>=lowSize)) return;
 float v=0;
 [unroll] for(uint y=0;y<4;y++) [unroll] for(uint x=0;x<4;x++) {
  uint2 p=min(id.xy*4+uint2(x,y),screenSize-1);
  v+=luma(image.Load(int3(p,0)).rgb);
 }
 outLuma[id.xy]=v/16;
}
[numthreads(8,8,1)]
void Pyramid(uint3 id : SV_DispatchThreadID) {
 if(any(id.xy>=coarseSize)) return;
 float v=0;
 [unroll] for(uint y=0;y<4;y++) [unroll] for(uint x=0;x<4;x++)
  v+=nowLuma.Load(int3(min(id.xy*4+uint2(x,y),lowSize-1),0));
 outLuma[id.xy]=v/16;
}
float coarseRead(Texture2D<float> t,int2 p) {return t.Load(int3(clamp(p,int2(0,0),int2(coarseSize)-1),0));}
float coarseCost(int2 p,int2 d) {
 float c=0;
 [unroll] for(int y=-2;y<=2;y++) [unroll] for(int x=-2;x<=2;x++) {
  int2 q=p+int2(x,y);c+=abs(coarseRead(nowCoarse,q)-coarseRead(oldCoarse,q+d));
 }
 return c/25.0+.0001*length(float2(d));
}
[numthreads(8,8,1)]
void Coarse(uint3 id : SV_DispatchThreadID) {
 if(any(id.xy>=coarseGrid)) return;
 if(history==0){outMotion[id.xy]=0;return;}
 int2 p=min(int2(id.xy)*2+1,int2(coarseSize)-1),v=0;
 float best=coarseCost(p,v);
 if(best>.0015) {
  if(taps>5) {
   [loop] for(int y=-4;y<=4;y++) [loop] for(int x=-4;x<=4;x++) {
    int2 q=int2(x,y);float e=coarseCost(p,q);
    if(e<best){best=e;v=q;}
   }
  } else {
   // Multi-step search: 27 candidates rather than 81.
   [loop] for(int stride=4;stride>=1;stride/=2) {
    int2 origin=v;
    [unroll] for(int y=-1;y<=1;y++) [unroll] for(int x=-1;x<=1;x++) {
     int2 q=clamp(origin+int2(x,y)*stride,-4,4);
     float e=coarseCost(p,q);
     if(e<best){best=e;v=q;}
    }
   }
  }
 }
 outMotion[id.xy]=float4(float2(v)*4,0,0);
}
float readL(Texture2D<float> t,int2 p) { return t.Load(int3(clamp(p,int2(0,0),int2(lowSize)-1),0)); }
float cost(int2 p,int2 d) {
 float c=0;
 [unroll] for(int y=-2;y<=2;y+=2) [unroll] for(int x=-2;x<=2;x+=2) {
  int2 q=p+int2(x,y);
  c+=abs(readL(nowLuma,q)-readL(oldLuma,q+d));
 }
 return c/9.0 + .00035*length(float2(d));
}
[numthreads(8,8,1)]
void Estimate(uint3 id : SV_DispatchThreadID) {
 if(any(id.xy>=gridSize)) return;
 if(history==0) {outMotion[id.xy]=0;return;}
 int2 p=min(int2(id.xy)*4+2,int2(lowSize)-1);
 float zero=cost(p,0),best=zero;
 int2 v=0;
 // Search close to zero and around a large-motion prediction, independently.
 // Reject exact static blocks before spending GPU time on search.
 if(zero<.006) {outMotion[id.xy]=float4(0,0,0,readL(nowLuma,p));return;}
 int2 guess=int2(coarseMotion.Load(int3(min(id.xy/2,coarseGrid-1),0)).xy);
 [loop] for(int searchPass=0;searchPass<2;searchPass++) {
  int2 origin=searchPass==0?int2(0,0):guess;
  if(searchPass==1 && all(guess==0)) break;
  if(taps>5) {
   [loop] for(int y=-3;y<=3;y++) [loop] for(int x=-3;x<=3;x++) {
    int2 q=clamp(origin+int2(x,y),-15,15);float e=cost(p,q);
    if(e<best){best=e;v=q;}
   }
  } else {
   // Refine each prediction separately, then keep the best match.
   int2 localBest=clamp(origin,-15,15);float localError=cost(p,localBest);
   [loop] for(int stride=2;stride>=1;stride/=2) {
    int2 middle=localBest;
    [unroll] for(int y=-1;y<=1;y++) [unroll] for(int x=-1;x<=1;x++) {
     int2 q=clamp(middle+int2(x,y)*stride,-15,15);float e=cost(p,q);
     if(e<localError){localError=e;localBest=q;}
    }
   }
   if(localError<best){best=localError;v=localBest;}
  }
 }
 // No persistent history or temporal colour blending. Reject unreliable matches.
 float gain=saturate((zero-best-.008)/max(zero,.035));
 float fit=1-smoothstep(.045,.15,best);
 float localContrast=0,center=readL(nowLuma,p);
 [unroll] for(int y=-2;y<=2;y+=2) [unroll] for(int x=-2;x<=2;x+=2)
   localContrast=max(localContrast,abs(readL(nowLuma,p+int2(x,y))-center));
 float conf=gain*fit*smoothstep(.012,.065,localContrast);
 outMotion[id.xy]=float4(float2(v)*4,conf,center);
}
struct VSOut {float4 pos:SV_Position;float2 uv:TEXCOORD0;};
VSOut Fullscreen(uint id:SV_VertexID) {
 VSOut o; o.uv=float2((id<<1)&2,id&2); o.pos=float4(o.uv*float2(2,-2)+float2(-1,1),0,1); return o;
}
float4 Composite(VSOut i):SV_Target {
 float2 uv=i.pos.xy/float2(screenSize);
 float4 center=image.SampleLevel(linearClamp,uv,0);
 if(history==0 || shutter<=0.001) return float4(center.rgb,1);
 float2 cell=i.pos.xy/16.0-.5;
 int2 base=int2(floor(cell)); float2 f=frac(cell);
 float lum=luma(center.rgb), total=0, confSum=0;
 float2 vel=0;
 [unroll] for(int y=0;y<=1;y++) [unroll] for(int x=0;x<=1;x++) {
  float4 m=motion.Load(int3(clamp(base+int2(x,y),0,int2(gridSize)-1),0));
  float w=(x?f.x:1-f.x)*(y?f.y:1-f.y);
  w*=lerp(.25,1.0,1-smoothstep(.08,.35,abs(lum-m.w)));
  total+=w; confSum+=w*m.z; vel+=m.xy*w*m.z;
 }
 if(confSum<.025) return float4(center.rgb,1);
 vel/=confSum;
 float confidence=saturate(confSum/max(total,.001));
 vel*=shutter*frameScale;
 float len=length(vel);
 if(len<.65) return float4(center.rgb,1);
 vel*=min(1.0,maxRadius/max(len,.001));
 float3 sum=0;float weight=0;
 // Symmetric shutter integration using ONLY the current frame.
 [loop] for(uint k=0;k<taps;k++) {
  float t=float(k)/max(float(taps-1),1.0)-.5;
  float w=1-.45*abs(t)*2;
  sum+=image.SampleLevel(linearClamp,uv+vel*t/float2(screenSize),0).rgb*w;
  weight+=w;
 }
 return float4(lerp(center.rgb,sum/max(weight,.001),smoothstep(.08,.65,confidence)),1);
}
