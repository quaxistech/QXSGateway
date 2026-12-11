#include "execution/ws_codec.hpp"
#include <zlib.h>
#include <array>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
namespace ex=quaxis::gateway::execution;
namespace {
    void check(bool ok,const char* why){if(!ok)throw std::runtime_error(why);}
    std::string gzip(std::string_view input){z_stream s{};check(deflateInit2(&s,9,Z_DEFLATED,MAX_WBITS+16,8,Z_DEFAULT_STRATEGY)==Z_OK,"gzip init");
        struct End{z_stream* p;~End(){deflateEnd(p);}} end{&s};
        s.next_in=reinterpret_cast<Bytef*>(const_cast<char*>(input.data()));s.avail_in=static_cast<uInt>(input.size());
        std::string result;std::array<char,4096> buf{};int code;
        do{s.next_out=reinterpret_cast<Bytef*>(buf.data());s.avail_out=static_cast<uInt>(buf.size());code=deflate(&s,Z_FINISH);check(code==Z_OK||code==Z_STREAM_END,"deflate");result.append(buf.data(),buf.size()-s.avail_out);}while(code!=Z_STREAM_END);return result;}
}
int main(){try{
    const std::string text=R"({"price":"0.1234567890123456789","id":9007199254740993})";
    auto z=gzip(text);auto d=ex::gunzip_message(z,text.size());check(d&&*d==text,"exact bytes");
    check(!ex::gunzip_message(z,text.size()-1),"bound");
    check(!ex::gunzip_message(z+z,2*text.size()),"multiple members rejected");
    check(!ex::gunzip_message(z+"x",4096),"trailing bytes");
    z.pop_back();check(!ex::gunzip_message(z,4096),"truncated trailer");
    auto large=gzip(std::string(200000,'a'));check(large.size()<1000,"compressible input");
    auto limited=ex::gunzip_message(large,16384);check(!limited&&limited.error()==ex::DecodeIssue::limit,"gzip bomb bound");
    check(!ex::gunzip_message("bad",1024),"malformed gzip");
    std::cout<<"WS gzip codec passed\n";return EXIT_SUCCESS;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return EXIT_FAILURE;}}
