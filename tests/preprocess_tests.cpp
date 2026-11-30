#include "../src/preprocess.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <vector>
int main(){
 if(!preprocessAvx2Available()){std::cout<<"AVX2 unavailable; skipped SIMD comparison\n";return 0;}
 for(int size:{256,320,416,512,640})for(int width:{size,size+16,size-16})for(int height:{size,size+12,size-12}){std::vector<uint8_t> src(static_cast<size_t>(width)*height*4);
  for(size_t i=0;i<src.size();++i)src[i]=static_cast<uint8_t>((i*37+i/13)%256);
  std::vector<int> x(size),y(size);for(int i=0;i<size;++i){x[i]=i*width/size;y[i]=i*height/size;}
  const size_t count=static_cast<size_t>(size)*size*3;
  std::vector<float> scalar(count),simd(count);float a=0,b=0,c=0,d=0;
  preprocessBgraToNchwScalar(src.data(),width,size,x.data(),y.data(),scalar.data(),a,b);
  preprocessBgraToNchwAvx2(src.data(),width,size,x.data(),y.data(),simd.data(),c,d);
  if(!std::equal(scalar.begin(),scalar.end(),simd.begin(),[](float u,float v){return std::abs(u-v)<1e-6f;})||std::abs(a-c)>1e-6f||std::abs(b-d)>1e-6f){std::cerr<<"preprocess mismatch\n";return 1;}
 }
 std::cout<<"AVX2 direct/gather outputs match scalar\n";
}
