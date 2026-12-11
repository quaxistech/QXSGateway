#include "stream_worker.hpp"
#include <algorithm>
namespace quaxis::gateway::client::detail {
    std::expected<StreamFrame,Failure> split_frame(std::string bytes,bool binary,std::size_t max_bytes){
        auto invalid=[] {return std::unexpected(Failure{FailureKind::protocol});};
        if(bytes.empty()||bytes.size()>max_bytes)return invalid();
        if(!binary)return StreamFrame{std::move(bytes),{},false};
        // 4-byte big endian length; проверяем ДО выделения metadata.
        if(bytes.size()<4)return invalid();
        std::uint32_t size=0;for(std::size_t i=0;i<4;++i)size=(size<<8)|static_cast<unsigned char>(bytes[i]);
        if(!size||size>65536U||size>bytes.size()-4)return invalid();
        try{
            auto json=bytes.substr(4,size);
            bytes.erase(0,4+static_cast<std::size_t>(size));
            return StreamFrame{std::move(json),std::move(bytes),true};
        }catch(...){return std::unexpected(Failure{FailureKind::overloaded});}
    }
}
