#include "execution/ws_codec.hpp"
#include <zlib.h>
#include <array>
#include <limits>
#include <new>

namespace quaxis::gateway::execution {
    std::expected<std::string,DecodeIssue> gunzip_message(std::string_view input,std::size_t maximum) {
        if(input.empty()||!maximum||input.size()>std::numeric_limits<uInt>::max())return std::unexpected(DecodeIssue::limit);
        z_stream stream{};
        if(inflateInit2(&stream,MAX_WBITS+16)!=Z_OK)return std::unexpected(DecodeIssue::memory);
        struct End {z_stream* s;~End(){inflateEnd(s);}} end{&stream};
        stream.next_in=reinterpret_cast<Bytef*>(const_cast<char*>(input.data()));
        stream.avail_in=static_cast<uInt>(input.size());
        try {
            std::string output;std::array<char,16384> buffer{};
            for(;;){
                stream.next_out=reinterpret_cast<Bytef*>(buffer.data());
                stream.avail_out=static_cast<uInt>(buffer.size());
                const int code=inflate(&stream,Z_NO_FLUSH);
                const auto n=buffer.size()-stream.avail_out;
                if(n>maximum-output.size())return std::unexpected(DecodeIssue::limit);
                output.append(buffer.data(),n);
                if(code==Z_STREAM_END){if(stream.avail_in)return std::unexpected(DecodeIssue::malformed);return output;}
                if(code!=Z_OK)return std::unexpected(code==Z_MEM_ERROR?DecodeIssue::memory:DecodeIssue::malformed);
                if(!n&&!stream.avail_in)return std::unexpected(DecodeIssue::malformed);
            }
        }catch(const std::bad_alloc&){return std::unexpected(DecodeIssue::memory);}
    }
}
