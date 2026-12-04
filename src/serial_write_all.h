#pragma once
#include <cstddef>

// Continue only the unwritten suffix. The caller owns the transport deadline.
// A zero-progress or failed write must stop; never retransmit the prefix.
template<class Writer>
bool completeSerialWrite(const char* data,std::size_t length,Writer&& writer){
    while(length){
        std::size_t sent=0;
        if(!writer(data,length,sent)||sent==0||sent>length)return false;
        data+=sent;
        length-=sent;
    }
    return true;
}
