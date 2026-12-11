#include <quaxis/gateway/client.hpp>
#include "stream_worker.hpp"
#include <qxs/secrets.hpp>
#include <qxs/json.hpp>
#include <curl/curl.h>
#include <curl/websockets.h>
#include <openssl/crypto.h>
#include <algorithm>
#include <utility>
#include <array>
#include <optional>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <poll.h>
#include <cerrno>
#include <filesystem>
#include <sys/stat.h>
#include <unistd.h>

namespace quaxis::gateway::client {
    namespace {
        using Clock=std::chrono::steady_clock;using namespace std::chrono_literals;
        constexpr std::size_t max_request=2U*1024U*1024U;
        Failure fail(FailureKind k,bool sent=false){return {k,{},sent};}
        Failure curl_fail(CURLcode e,bool sent){return {e==CURLE_OPERATION_TIMEDOUT?FailureKind::timeout:e==CURLE_UNSUPPORTED_PROTOCOL?FailureKind::unsupported:FailureKind::transport,{},sent};}
        struct EasyDeleter{void operator()(CURL* p)const noexcept{if(p)curl_easy_cleanup(p);}};
        using Easy=std::unique_ptr<CURL,EasyDeleter>;
        struct Headers{curl_slist* data=nullptr;~Headers(){for(auto* p=data;p;p=p->next)if(p->data)OPENSSL_cleanse(p->data,std::char_traits<char>::length(p->data));if(data)curl_slist_free_all(data);}bool append(const char* v){auto* n=curl_slist_append(data,v);if(!n)return false;data=n;return true;}Headers()=default;Headers(const Headers&)=delete;Headers& operator=(const Headers&)=delete;};
        struct Token{std::string value;~Token(){OPENSSL_cleanse(value.data(),value.size());}};
        bool absolute(const std::string& path){return !path.empty()&&path.size()<=4096&&path.find('\0')==path.npos&&std::filesystem::path(path).is_absolute();}
        // Локальный endpoint должен принадлежать этому же UID. Родительские
        // каталоги XDG доверенные; не принимаем symlink в конечных компонентах.
        bool local_socket_ok(const std::string& path){
            struct stat parent{},socket{};
            const auto directory=std::filesystem::path(path).parent_path();
            return ::lstat(directory.c_str(),&parent)==0&&S_ISDIR(parent.st_mode)&&parent.st_uid==::geteuid()&&(parent.st_mode&0777)==0700&&
                ::lstat(path.c_str(),&socket)==0&&S_ISSOCK(socket.st_mode)&&socket.st_uid==::geteuid()&&(socket.st_mode&0777)==0600;
        }
        bool hex(std::string_view s){return s.size()==64&&std::all_of(s.begin(),s.end(),[](char c){return (c>='0'&&c<='9')||(c>='a'&&c<='f');});}
        bool valid(const Options& o){
            if(!o.queue_limit||o.queue_limit>64||!o.response_limit||o.response_limit>32U*1024U*1024U)return false;
            if(!o.unix_socket.empty())return absolute(o.unix_socket)&&o.https_origin.empty()&&o.ca_file.empty()&&o.certificate_file.empty()&&o.key_file.empty()&&(o.token_file.empty()||absolute(o.token_file));
            if(!o.token_file.empty()||!o.https_origin.starts_with("https://")||!absolute(o.ca_file)||!absolute(o.certificate_file)||!absolute(o.key_file))return false;
            auto authority=std::string_view(o.https_origin).substr(8);return !authority.empty()&&authority.size()<=255&&authority.find_first_of("/?#@\\%\r\n\t ")==authority.npos&&authority.find('\0')==authority.npos;
        }
        // curl_global_init один раз на процесс. Не выполняем global_cleanup
        // из SDK: в том же процессе могут жить другие libcurl компоненты.
        bool initialized(){static const bool ready=curl_global_init(CURL_GLOBAL_DEFAULT)==CURLE_OK;return ready;}
        struct Control{Clock::time_point deadline;std::stop_token user,owner;bool stopped()const{return user.stop_requested()||owner.stop_requested();}};
        int progress(void* raw,curl_off_t,curl_off_t,curl_off_t,curl_off_t){const auto& c=*static_cast<Control*>(raw);return c.stopped()||Clock::now()>=c.deadline?1:0;}
        std::size_t receive(char* data,std::size_t size,std::size_t count,void* raw){auto& p=*static_cast<std::pair<std::string,std::size_t>*>(raw);if(size&&count>SIZE_MAX/size)return 0;auto n=size*count;if(n>p.second-p.first.size())return 0;try{p.first.append(data,n);return n;}catch(...){return 0;}}
        bool configure(CURL* c,const Options& o,Headers& headers,Token& token,std::string_view path,Control& control,bool websocket){
            if(control.stopped()||Clock::now()>=control.deadline)return false;
            const auto remaining=std::max(1ms,std::chrono::duration_cast<std::chrono::milliseconds>(control.deadline-Clock::now()));
            std::string url=o.unix_socket.empty()?o.https_origin:"http://gateway.local";
            if(websocket)url.replace(0,url.find(":"),o.unix_socket.empty()?"wss":"ws");
            url+=path;
            // Только доверенный IPC endpoint; запрет proxy, redirects,
            // ambient .netrc, cookies, automatic authentication negotiation.
            auto set=[&](CURLoption option,auto value){return curl_easy_setopt(c,option,value)==CURLE_OK;};
            if(!set(CURLOPT_URL,url.c_str())||!set(CURLOPT_PROTOCOLS_STR,websocket?(o.unix_socket.empty()?"wss":"ws"):(o.unix_socket.empty()?"https":"http"))||
                !set(CURLOPT_PROXY,"")||!set(CURLOPT_NOPROXY,"*")||!set(CURLOPT_FOLLOWLOCATION,0L)||!set(CURLOPT_NETRC,static_cast<long>(CURL_NETRC_IGNORED))||
                !set(CURLOPT_HTTP_VERSION,static_cast<long>(CURL_HTTP_VERSION_1_1))||!set(CURLOPT_NOSIGNAL,1L)||!set(CURLOPT_TIMEOUT_MS,static_cast<long>(remaining.count()))||
                !set(CURLOPT_CONNECTTIMEOUT_MS,static_cast<long>(std::min(remaining,5000ms).count()))||!set(CURLOPT_NOPROGRESS,0L)||!set(CURLOPT_XFERINFOFUNCTION,progress)||!set(CURLOPT_XFERINFODATA,&control))return false;
            if(!o.unix_socket.empty()){if(!local_socket_ok(o.unix_socket)||!set(CURLOPT_UNIX_SOCKET_PATH,o.unix_socket.c_str()))return false;}
            else {auto key=qxs::read_secret_file(o.key_file);if(!key)return false;OPENSSL_cleanse(key->data(),key->size());
                if(!set(CURLOPT_SSL_VERIFYPEER,1L)||!set(CURLOPT_SSL_VERIFYHOST,2L)||!set(CURLOPT_SSLVERSION,static_cast<long>(CURL_SSLVERSION_TLSv1_2))||!set(CURLOPT_CAINFO,o.ca_file.c_str())||!set(CURLOPT_SSLCERT,o.certificate_file.c_str())||!set(CURLOPT_SSLKEY,o.key_file.c_str()))return false;}
            if(!o.token_file.empty()){
                auto bytes=qxs::read_secret_file(o.token_file,64);if(!bytes)return false;
                if(!hex(*bytes)){OPENSSL_cleanse(bytes->data(),bytes->size());return false;}
                token.value="Authorization: Bearer "+*bytes;OPENSSL_cleanse(bytes->data(),bytes->size());if(!headers.append(token.value.c_str()))return false;
            }
            return true;
        }
        std::string_view route_path(Route r){switch(r){case Route::health:return "/v1/health";case Route::status:return "/v1/status";case Route::capabilities:return "/v1/capabilities";case Route::call:return "/v1/call";case Route::reload:return "/v1/admin/reload";case Route::recovery:return "/v1/admin/recovery";case Route::reconcile:return "/v1/admin/reconcile";}return {};}
        bool post(Route r){return r==Route::call||r==Route::reload||r==Route::recovery||r==Route::reconcile;}
        Outcome perform(CURL* c,const Options& o,Route route,const std::string& json,Control& control){
            if(control.stopped())return std::unexpected(fail(FailureKind::canceled));
            if(Clock::now()>=control.deadline)return std::unexpected(fail(FailureKind::timeout));
            curl_easy_reset(c);Headers headers;Token token;std::pair<std::string,std::size_t> body{{},o.response_limit};
            struct Reset{CURL* handle;~Reset(){curl_easy_reset(handle);}} reset{c};
            if(!configure(c,o,headers,token,route_path(route),control,false)||!headers.append("Content-Type: application/json")||!headers.append("Expect:"))return std::unexpected(fail(FailureKind::invalid_options));
            auto set=[&](CURLoption option,auto value){return curl_easy_setopt(c,option,value)==CURLE_OK;};
            if(!set(CURLOPT_HTTPHEADER,headers.data)||!set(CURLOPT_WRITEFUNCTION,receive)||!set(CURLOPT_WRITEDATA,&body))return std::unexpected(fail(FailureKind::invalid_options));
            if(post(route)){if(!set(CURLOPT_FRESH_CONNECT,1L)||!set(CURLOPT_FORBID_REUSE,1L)||!set(CURLOPT_POST,1L)||!set(CURLOPT_POSTFIELDS,json.data())||!set(CURLOPT_POSTFIELDSIZE_LARGE,static_cast<curl_off_t>(json.size())))return std::unexpected(fail(FailureKind::invalid_options));}
            else if(!set(CURLOPT_HTTPGET,1L))return std::unexpected(fail(FailureKind::invalid_options));
            const auto code=curl_easy_perform(c);long status=0;const auto info=curl_easy_getinfo(c,CURLINFO_RESPONSE_CODE,&status);
            // Reset отвязывает callback pointers/headers до их уничтожения,
            // сохраняя разрешённый IPC keep-alive connection cache.
            curl_easy_reset(c);
            if(control.stopped())return std::unexpected(fail(FailureKind::canceled,true));
            if(Clock::now()>=control.deadline)return std::unexpected(fail(FailureKind::timeout,true));
            if(code!=CURLE_OK)return std::unexpected(curl_fail(code,true));
            if(info!=CURLE_OK||status<200||status>599)return std::unexpected(fail(FailureKind::protocol,true));
            qxs::JsonLimits limits;limits.max_bytes=o.response_limit;limits.max_string_bytes=o.response_limit;auto parsed=qxs::parse_json(body.first,limits);
            if(!parsed||!parsed->is_object())return std::unexpected(fail(FailureKind::protocol,true));
            return Response{static_cast<unsigned>(status),std::move(body.first)};
        }
        bool wait_socket(CURL* c,short events,const Control& control){curl_socket_t fd=CURL_SOCKET_BAD;if(curl_easy_getinfo(c,CURLINFO_ACTIVESOCKET,&fd)!=CURLE_OK||fd==CURL_SOCKET_BAD)return false;
            while(!control.stopped()&&Clock::now()<control.deadline){pollfd p{fd,events,0};const auto result=::poll(&p,1,25);if(result>0)return (p.revents&events)!=0;if(result<0&&errno!=EINTR)return false;}return false;}
        Failure stopped(const Control& c,bool sent){return fail(c.stopped()?FailureKind::canceled:Clock::now()>=c.deadline?FailureKind::timeout:FailureKind::transport,sent);}
    }
    struct Client::Impl {
        struct Job{Route route;std::string json;Clock::time_point deadline;std::stop_token stop;std::promise<Outcome> promise;};
        explicit Impl(Options opts,Easy handle):options(std::move(opts)),easy(std::move(handle)),worker([this](std::stop_token token){run(token);}){}
        ~Impl(){worker.request_stop();cv.notify_all();if(worker.joinable())worker.join();}
        void run(std::stop_token owner){
            for(;;){Job job;{std::unique_lock lock(mutex);cv.wait(lock,owner,[&]{return !queue.empty();});if(queue.empty()){if(owner.stop_requested())return;continue;}job=std::move(queue.front());queue.pop_front();}
                try{Control c{job.deadline,job.stop,owner};job.promise.set_value(perform(easy.get(),options,job.route,job.json,c));}catch(...){job.promise.set_value(std::unexpected(fail(FailureKind::transport,true)));}}
        }
        Options options;Easy easy;std::mutex mutex;std::condition_variable_any cv;std::deque<Job> queue;std::jthread worker;
    };
    Client::Client(std::unique_ptr<Impl> p):impl_(std::move(p)){}Client::~Client()=default;
    std::expected<std::unique_ptr<Client>,Failure> Client::create(Options o){try{if(!valid(o)||!initialized())return std::unexpected(fail(FailureKind::invalid_options));Easy e(curl_easy_init());if(!e)return std::unexpected(fail(FailureKind::overloaded));return std::unique_ptr<Client>(new Client(std::make_unique<Impl>(std::move(o),std::move(e))));}catch(...){return std::unexpected(fail(FailureKind::overloaded));}}
    std::expected<std::future<Outcome>,Failure> Client::request(Route route,std::string json,std::chrono::milliseconds timeout,std::stop_token stop){
        try{if(route_path(route).empty()||timeout<=0ms||timeout>120s||json.size()>max_request||(post(route)?json.empty():!json.empty()))return std::unexpected(fail(FailureKind::invalid_request));
            if(stop.stop_requested())return std::unexpected(fail(FailureKind::canceled));
            std::lock_guard lock(impl_->mutex);
            if(impl_->worker.get_stop_token().stop_requested())return std::unexpected(fail(FailureKind::canceled));
            if(impl_->queue.size()>=impl_->options.queue_limit)return std::unexpected(fail(FailureKind::overloaded));
            Impl::Job job{route,std::move(json),Clock::now()+timeout,stop,{}};auto f=job.promise.get_future();impl_->queue.push_back(std::move(job));impl_->cv.notify_one();return f;
        }catch(...){return std::unexpected(fail(FailureKind::overloaded));}
    }
    void Client::request_stop()noexcept{std::lock_guard lock(impl_->mutex);impl_->worker.request_stop();impl_->cv.notify_all();}
    struct Stream::Impl{Options options;Easy easy;Headers headers;Token token;std::string fragment;std::optional<bool> binary;bool broken=false;explicit Impl(Options o):options(std::move(o)),easy(curl_easy_init()){}~Impl(){easy.reset();}};
    Stream::Stream(std::unique_ptr<Impl> p):impl_(std::move(p)){}Stream::~Stream()=default;
    std::expected<std::unique_ptr<Stream>,Failure> Stream::open(Options o,std::chrono::milliseconds timeout,std::stop_token stop){
        try{if(!valid(o)||!initialized()||timeout<=0ms||timeout>60s)return std::unexpected(fail(FailureKind::invalid_options));Control control{Clock::now()+timeout,stop,{}};auto p=std::make_unique<Impl>(std::move(o));if(!p->easy)return std::unexpected(fail(FailureKind::overloaded));
            auto* c=p->easy.get();if(!configure(c,p->options,p->headers,p->token,"/v1/stream",control,true)||curl_easy_setopt(c,CURLOPT_HTTPHEADER,p->headers.data)!=CURLE_OK||curl_easy_setopt(c,CURLOPT_CONNECT_ONLY,2L)!=CURLE_OK)return std::unexpected(fail(FailureKind::invalid_options));
            auto result=curl_easy_perform(c);if(result!=CURLE_OK)return std::unexpected(curl_fail(result,false));if(control.stopped()||Clock::now()>=control.deadline)return std::unexpected(stopped(control,false));
            if(curl_easy_setopt(c,CURLOPT_NOPROGRESS,1L)!=CURLE_OK||curl_easy_setopt(c,CURLOPT_XFERINFODATA,nullptr)!=CURLE_OK)return std::unexpected(fail(FailureKind::transport));
            return std::unique_ptr<Stream>(new Stream(std::move(p)));
        }catch(...){return std::unexpected(fail(FailureKind::overloaded));}
    }
    std::expected<void,Failure> Stream::send(std::string_view json,std::chrono::milliseconds timeout,std::stop_token stop){
        if(impl_->broken||json.empty()||json.size()>max_request||timeout<=0ms||timeout>60s)return std::unexpected(fail(FailureKind::invalid_request));
        Control c{Clock::now()+timeout,stop,{}};std::size_t offset=0;
        while(offset<json.size()&&!c.stopped()&&Clock::now()<c.deadline){std::size_t n=0;auto rc=curl_ws_send(impl_->easy.get(),json.data()+offset,json.size()-offset,&n,offset==0?static_cast<curl_off_t>(json.size()):0,CURLWS_TEXT|CURLWS_OFFSET);offset+=n;if(rc==CURLE_OK&&offset==json.size())return {};if(rc!=CURLE_OK&&rc!=CURLE_AGAIN){impl_->broken=true;return std::unexpected(curl_fail(rc,true));}if(!wait_socket(impl_->easy.get(),POLLOUT,c))break;}
        impl_->broken=true;return std::unexpected(stopped(c,true));
    }
    std::expected<StreamFrame,Failure> Stream::next_frame(std::chrono::milliseconds timeout,std::stop_token stop){
        if(impl_->broken||timeout<=0ms||timeout>60s)return std::unexpected(fail(FailureKind::invalid_request));
        Control c{Clock::now()+timeout,stop,{}};std::array<char,16384> buf{};
        try{while(!c.stopped()&&Clock::now()<c.deadline){std::size_t n=0;const curl_ws_frame* meta=nullptr;auto rc=curl_ws_recv(impl_->easy.get(),buf.data(),buf.size(),&n,&meta);
            if(rc==CURLE_AGAIN){if(wait_socket(impl_->easy.get(),POLLIN,c))continue;break;}
            if(rc!=CURLE_OK||!meta||(meta->flags&CURLWS_CLOSE)){impl_->broken=true;return std::unexpected(curl_fail(rc==CURLE_OK?CURLE_GOT_NOTHING:rc,false));}
            if(meta->flags&(CURLWS_PING|CURLWS_PONG))continue;
            const bool binary=(meta->flags&CURLWS_BINARY)!=0,text=(meta->flags&CURLWS_TEXT)!=0;
            if(binary==text||(impl_->binary&&*impl_->binary!=binary)||n>impl_->options.response_limit-impl_->fragment.size()||meta->bytesleft<0||static_cast<std::uint64_t>(meta->bytesleft)>impl_->options.response_limit-impl_->fragment.size()-n){impl_->broken=true;return std::unexpected(fail(FailureKind::protocol));}
            impl_->binary=binary;impl_->fragment.append(buf.data(),n);
            if(meta->bytesleft==0&&!(meta->flags&CURLWS_CONT)){
                auto bytes=std::exchange(impl_->fragment,{});impl_->binary.reset();auto frame=detail::split_frame(std::move(bytes),binary,impl_->options.response_limit);
                if(!frame){impl_->broken=true;return frame;}
                qxs::JsonLimits limits;limits.max_bytes=impl_->options.response_limit;limits.max_string_bytes=impl_->options.response_limit;
                auto v=qxs::parse_json(frame->json,limits);if(!v||!v->is_object()){impl_->broken=true;return std::unexpected(fail(FailureKind::protocol));}return frame;
            }}
        }catch(...){impl_->broken=true;return std::unexpected(fail(FailureKind::overloaded));}
        // Неполный frame остаётся у одного владельца между next() calls.
        if(!c.stopped()&&Clock::now()<c.deadline)impl_->broken=true;
        return std::unexpected(stopped(c,false));
    }
    std::expected<std::string,Failure> Stream::next(std::chrono::milliseconds timeout,std::stop_token stop){
        auto frame=next_frame(timeout,stop);if(!frame)return std::unexpected(frame.error());
        if(frame->binary){impl_->broken=true;return std::unexpected(fail(FailureKind::protocol));}return std::move(frame->json);
    }
    namespace {
        class IpcWire final:public detail::StreamWire {
            std::unique_ptr<Stream> stream_;
        public:
            explicit IpcWire(std::unique_ptr<Stream> stream):stream_(std::move(stream)){}
            std::expected<void,Failure> send(std::string_view s,std::chrono::milliseconds t,std::stop_token stop)override{return stream_->send(s,t,stop);}
            std::expected<StreamFrame,Failure> next(std::chrono::milliseconds t,std::stop_token stop)override{return stream_->next_frame(t,stop);}
        };
    }
    std::expected<std::unique_ptr<AsyncStream>,Failure> AsyncStream::create(AsyncStreamOptions options){
        try{
            if(!valid(options.endpoint)||!initialized()||!detail::stream_options_ok(options))return std::unexpected(fail(FailureKind::invalid_options));
            // Секреты и endpoint — из доверенной SDK-конфигурации; запросы
            // подписки не влияют на адрес, CA или bearer token.
            detail::WireFactory factory=[endpoint=options.endpoint](std::chrono::milliseconds t,std::stop_token stop)->std::expected<std::unique_ptr<detail::StreamWire>,Failure>{
                auto stream=Stream::open(endpoint,t,stop);if(!stream)return std::unexpected(stream.error());return std::make_unique<IpcWire>(std::move(*stream));
            };
            return std::unique_ptr<AsyncStream>(new AsyncStream(std::make_unique<detail::StreamWorker>(std::move(options),std::move(factory))));
        }catch(...){return std::unexpected(fail(FailureKind::overloaded));}
    }
}
