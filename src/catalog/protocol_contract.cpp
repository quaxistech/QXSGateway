#include "catalog/protocol_contract.hpp"
#include <algorithm>
#include <charconv>
#include <chrono>
#include <limits>
#include <new>
#include <set>

namespace quaxis::gateway::catalog
{
    namespace {
        namespace bj=boost::json;
        std::string_view sv(const bj::string& s) noexcept { return {s.data(),s.size()}; }
        const bj::value* field(const bj::value& v,std::string_view key) {
            return v.is_object()?v.as_object().if_contains(bj::string_view(key.data(),key.size())):nullptr;
        }
        bool eq(const bj::value* v,std::string_view expected) {
            return v && v->is_string() && sv(v->as_string())==expected;
        }
        bool numeric_eq(const bj::value* v,std::uint64_t n) {
            return v && ((v->is_uint64() && v->as_uint64()==n) ||
                (v->is_int64() && v->as_int64()>=0 && static_cast<std::uint64_t>(v->as_int64())==n));
        }
        bool integer(const bj::value* v) { return v && (v->is_int64() || v->is_uint64()); }
        bool str(const bj::value* v) { return v && v->is_string(); }
        bool obj(const bj::value* v) { return v && v->is_object(); }
        bool arr(const bj::value* v) { return v && v->is_array(); }
        bool positive_integer(const bj::value* v) {
            return v && ((v->is_int64() && v->as_int64()>0) ||
                (v->is_uint64() && v->as_uint64()>0));
        }
        bool bybit_trades(const bj::value* data,std::string_view symbol) {
            return arr(data) && !data->as_array().empty() && data->as_array().size()<=1024 &&
                std::ranges::all_of(data->as_array(),[&](const auto& row){
                    return row.is_object() && eq(field(row,"s"),symbol) &&
                        str(field(row,"p")) && !field(row,"p")->as_string().empty() &&
                        str(field(row,"v")) && !field(row,"v")->as_string().empty();
                });
        }
        // Limited depth5 — не delta и не произвольный массив объектов.
        bool depth5_side(const bj::value* v) {
            return arr(v) && v->as_array().size()<=5 &&
                std::ranges::all_of(v->as_array(),[](const auto& level){
                    if(!level.is_array() || level.as_array().size()!=2)return false;
                    return std::ranges::all_of(level.as_array(),[](const auto& item){
                        return item.is_string() && !item.as_string().empty();
                    });
                });
        }
        bool boolean(const bj::value* v) { return v && v->is_bool(); }
        bool strings(const bj::value& row,std::initializer_list<std::string_view> names){
            return std::ranges::all_of(names,[&](auto n){
                const auto* v=field(row,n);return str(v)&&!v->as_string().empty();
            });
        }
        bool bybit_interval(const bj::value* value) {
            constexpr std::string_view intervals[]{"1","3","5","15","30","60","120","240","360","720","D","W","M"};
            return str(value) && std::ranges::find(intervals,sv(value->as_string()))!=std::end(intervals);
        }
        bool bybit_klines(const bj::value* data,std::string_view interval) {
            return arr(data) && !data->as_array().empty() && data->as_array().size()<=64 &&
                std::ranges::all_of(data->as_array(),[&](const auto& row){
                    return row.is_object() && positive_integer(field(row,"start")) && positive_integer(field(row,"end")) &&
                        eq(field(row,"interval"),interval) && boolean(field(row,"confirm")) &&
                        strings(row,{"open","close","high","low","volume","turnover"});
                });
        }
        bool bybit_liquidations(const bj::value* data,std::string_view symbol) {
            return arr(data) && !data->as_array().empty() && data->as_array().size()<=1024 &&
                std::ranges::all_of(data->as_array(),[&](const auto& row){
                    return row.is_object() && positive_integer(field(row,"T")) && eq(field(row,"s"),symbol) &&
                        (eq(field(row,"S"),"Buy") || eq(field(row,"S"),"Sell")) && strings(row,{"v","p"});
                });
        }
        bool bingx_interval(const bj::value* value){
            constexpr std::string_view intervals[]{"1m","3m","5m","15m","30m","1h","2h","4h",
                "6h","8h","12h","1d","3d","1w","1M"};
            return str(value)&&std::ranges::find(intervals,sv(value->as_string()))!=std::end(intervals);
        }
        bool bingx_market_data(const PreparedStream& r,const bj::value& frame,const bj::value* data){
            if(!numeric_eq(field(frame,"code"),0))return false;
            const auto channel=std::string_view(r.rule.channel);
            if(channel=="depth5@500ms")
                return positive_integer(field(frame,"ts"))&&obj(data)&&
                    depth5_side(field(*data,"bids"))&&depth5_side(field(*data,"asks"));
            if(channel=="trade")
                return arr(data)&&!data->as_array().empty()&&std::ranges::all_of(data->as_array(),[&](const auto& row){
                    return eq(field(row,"s"),r.symbol)&&positive_integer(field(row,"T"))&&
                        boolean(field(row,"m"))&&strings(row,{"t","p","q"});
                });
            if(channel=="kline"){
                // The portal describes data.K; live frames also carry a data
                // array and place the symbol on the envelope.
                if(arr(data))return eq(field(frame,"s"),r.symbol)&&!data->as_array().empty()&&
                    std::ranges::all_of(data->as_array(),[](const auto& row){
                        return positive_integer(field(row,"T"))&&strings(row,{"o","h","l","c","v"});
                    });
                if(!obj(data)||!eq(field(*data,"s"),r.symbol))return false;
                const auto* bar=field(*data,"K");
                return obj(bar)&&positive_integer(field(*bar,"t"))&&positive_integer(field(*bar,"T"))&&
                    strings(*bar,{"o","h","l","c","v"});
            }
            if(!obj(data)||!eq(field(*data,"s"),r.symbol))return false;
            if(channel=="ticker")return strings(*data,{"c","L","h","l","v","p","P"});
            if(channel=="bookTicker")return positive_integer(field(*data,"T"))&&strings(*data,{"b","B","a","A"});
            if(channel=="markPrice")return (positive_integer(field(*data,"T"))||positive_integer(field(*data,"E")))&&strings(*data,{"p"});
            return channel=="lastPrice"&&eq(field(*data,"e"),"lastPriceUpdate")&&positive_integer(field(*data,"E"))&&strings(*data,{"c"});
        }
        bool upper(char c) { return (c>='A' && c<='Z') || (c>='0' && c<='9'); }
        bool symbol_ok(std::string_view symbol,SymbolFormat format) {
            // Консервативный baseline: только ASCII пары, не произвольный
            // URL/topic. Новые форматы вводятся после review инструмента.
            if (symbol.empty() || symbol.size()>64) return false;
            if (format==SymbolFormat::upper_alnum) return std::ranges::all_of(symbol,upper);
            if (format==SymbolFormat::upper_alnum_dash)
                return !symbol.starts_with('-') && !symbol.ends_with('-') && symbol.find("--")==symbol.npos &&
                    std::ranges::all_of(symbol,[](char c){return upper(c) || c=='-';});
            const char sep=format==SymbolFormat::upper_dash_pair?'-':'_';
            const auto split=symbol.find(sep);
            return split!=symbol.npos && split>0 && split+1<symbol.size() &&
                std::ranges::all_of(symbol.substr(0,split),upper) &&
                std::ranges::all_of(symbol.substr(split+1),upper);
        }
        std::string lower(std::string_view s) {
            std::string out(s);
            for (char& c:out) if (c>='A' && c<='Z') c=static_cast<char>(c-'A'+'a');
            return out;
        }
        bool valid_profile(const ProtocolProfile& p) {
            if (!valid_identifier(p.id) || p.source.size()>2048 || !p.source.starts_with("https://") ||
                p.endpoint.size()>512 || (p.environment!=Environment::live && p.environment!=Environment::demo) ||
                (p.access!=Access::public_data && p.access!=Access::private_account)) return false;
            if (!p.provisioned_path.empty()) {
                return p.endpoint.empty() && p.protocol!=Protocol::fix && p.protocol!=Protocol::mcp &&
                    p.access==Access::private_account && p.provisioned_path.starts_with('/') &&
                    p.provisioned_path.find("..") == std::string::npos &&
                    std::ranges::all_of(p.provisioned_path,[](char c){return upper(c) || (c>='a'&&c<='z') || c=='/' || c=='-';});
            }
            // Endpoint приходит исключительно из статического trust. Даже
            // доверенный профиль не должен иметь userinfo/query/fragment.
            const auto scheme=p.protocol==Protocol::fix?"tcp+tls://":p.protocol==Protocol::mcp?"https://":"wss://";
            return p.endpoint.starts_with(scheme) && p.endpoint.size()>std::string_view(scheme).size() &&
                std::ranges::all_of(p.endpoint,[](char c){return c>' ' && c<'~' && c!='@' && c!='?' && c!='#' && c!='\\';});
        }
        bool read_stream(const ProtocolProfile& p) {
            if(p.protocol!=Protocol::websocket_stream)return false;
            if(p.auth==SessionAuth::signed_login)
                return p.access==Access::private_account&&p.encoding==FrameEncoding::json&&quota_plan(p.quotas,QuotaAction::login).has_value();
            return p.auth==SessionAuth::none&&p.access==Access::public_data&&
                (p.encoding==FrameEncoding::json||p.encoding==FrameEncoding::gzip_json||
                 (p.encoding==FrameEncoding::json_sbe&&p.sbe_frame&&p.binary_decoder));
        }
        auto invalid() { return std::unexpected(ProtocolIssue::invalid_catalog); }
        bool same_identity(const OperationIdentity& a,const OperationIdentity& b) {
            return a.id==b.id && a.exchange==b.exchange && a.profile==b.profile && a.environment==b.environment &&
                a.kind==b.kind && a.access==b.access && a.effect==b.effect && a.cacheable==b.cacheable;
        }
        bool bg_reality(std::string_view t){return t.starts_with("reality-");}
        bool bg_coin(std::string_view t){return t=="margin-coins"||t=="margin-loan";}
        bool bg_category(std::string_view t){return t=="instruments"||t=="liquidation";}
        bool bg_future(std::string_view t){return t=="funding-rate"||t=="liquidation"||t=="open-interest-limit"||t=="position-tier";}
        bool bg_depth(std::string_view t){return t.starts_with("books")||t.starts_with("rpi-books");}
        bj::object bitget_arg(const PreparedStream& r) {
            bj::object arg{{"instType",r.instrument_type},{"topic",r.rule.channel}};
            if(bg_coin(r.rule.channel))arg["coin"]=r.symbol;
            else if(!r.symbol.empty())arg["symbol"]=r.symbol;
            if(!r.interval.empty())arg["interval"]=r.interval;
            return arg;
        }
        bool bg_arg(const bj::value* v,const PreparedStream& r,bool coin_from_rows,bool tier_from_data) {
            if(!obj(v)||!eq(field(*v,"instType"),r.instrument_type)||!eq(field(*v,"topic"),r.rule.channel))return false;
            if(bg_coin(r.rule.channel)){
                if((!coin_from_rows&&!eq(field(*v,"coin"),r.symbol))||field(*v,"symbol"))return false;
            }else if(bg_category(r.rule.channel)&&r.symbol.empty()){
                if(field(*v,"symbol")||field(*v,"coin"))return false;
            }else if((!tier_from_data&&!eq(field(*v,"symbol"),r.symbol))||field(*v,"coin"))return false;
            return r.interval.empty()?!field(*v,"interval"):eq(field(*v,"interval"),r.interval);
        }
        std::optional<std::uint64_t> bg_uint(const bj::value* v){
            if(!v)return {};
            if(v->is_uint64())return v->as_uint64();
            if(v->is_int64()&&v->as_int64()>=0)return static_cast<std::uint64_t>(v->as_int64());
            if(!str(v))return {};
            const auto s=sv(v->as_string());std::uint64_t n=0;
            const auto result=std::from_chars(s.data(),s.data()+s.size(),n);
            if(s.empty()||result.ec!=std::errc{}||result.ptr!=s.data()+s.size())return {};
            return n;
        }
        bool decimal_text(std::string_view s,bool allow_zero){
            if(s.empty()||s.size()>80)return false;
            bool dot=false,nonzero=false;
            for(const char c:s){if(c=='.'&&!dot){dot=true;continue;}if(c<'0'||c>'9')return false;if(c!='0')nonzero=true;}
            return s.front()!='.'&&s.back()!='.'&&(allow_zero||nonzero);
        }
        bool bg_decimal(const bj::value* v,bool allow_zero=true){
            return str(v)&&decimal_text(sv(v->as_string()),allow_zero);
        }
        bool bybit_expiry(std::string_view expiry){
            if(expiry.size()!=6&&expiry.size()!=7)return false;
            const auto digits=[](char c){return c>='0'&&c<='9';};
            const auto day=expiry.substr(0,expiry.size()-5);
            const auto month=expiry.substr(day.size(),3);
            const auto year=expiry.substr(expiry.size()-2);
            constexpr std::string_view months[]{"JAN","FEB","MAR","APR","MAY","JUN",
                "JUL","AUG","SEP","OCT","NOV","DEC"};
            const auto it=std::ranges::find(months,month);
            if(it==std::end(months)||!std::ranges::all_of(day,digits)||
                !std::ranges::all_of(year,digits))return false;
            const auto number=[](std::string_view s){
                return (s.size()==2?(s.front()-'0')*10:0)+(s.back()-'0');
            };
            return std::chrono::year_month_day{std::chrono::year{2000+number(year)},
                std::chrono::month{static_cast<unsigned>(it-months+1)},
                std::chrono::day{static_cast<unsigned>(number(day))}}.ok();
        }
        bool bybit_option_symbol(std::string_view text,std::string_view base={}){
            if(text.empty()||text.size()>64)return false;
            const auto split=text.find('-');
            if(split==text.npos)return false;
            const auto base_seg=text.substr(0,split);
            if(!symbol_ok(base_seg,SymbolFormat::upper_alnum)||(!base.empty()&&base_seg!=base))return false;
            text.remove_prefix(split+1);
            const auto expiry=text.substr(0,text.find('-'));
            if(expiry.size()==text.size()||!bybit_expiry(expiry))return false;
            text.remove_prefix(expiry.size()+1);
            const auto end=text.find('-');
            if(end==text.npos||!decimal_text(text.substr(0,end),false))return false;
            text.remove_prefix(end+1);
            if(text.ends_with("-USDT")||text.ends_with("-USDC"))text.remove_suffix(5);
            return text=="C"||text=="P";
        }
        bool bybit_option_trades(const bj::value& frame,std::string_view base){
            const auto* data=field(frame,"data");
            if(!strings(frame,{"id"})||!positive_integer(field(frame,"ts"))||
                !arr(data)||data->as_array().empty()||data->as_array().size()>1024)return false;
            std::uint64_t last=0;
            for(const auto& row:data->as_array()){
                const auto* time=field(row,"T");
                if(!positive_integer(time)||!strings(row,{"s","i","p","v","mP","iP","mIv","iv"})||
                    !bybit_option_symbol(sv(field(row,"s")->as_string()),base)||
                    !(eq(field(row,"S"),"Buy")||eq(field(row,"S"),"Sell"))||
                    !boolean(field(row,"BT"))||(field(row,"RPI")&&!boolean(field(row,"RPI")))||
                    (field(row,"seq")&&!positive_integer(field(row,"seq"))))return false;
                const auto current=time->is_uint64()?time->as_uint64():static_cast<std::uint64_t>(time->as_int64());
                if(current<last)return false;
                last=current;
                for(std::string_view key:{"p","v","mP","iP","mIv","iv"})
                    if(!decimal_text(sv(field(row,key)->as_string()),key!="p"&&key!="v"))return false;
            }
            return true;
        }
        bool bybit_signed_decimal(const bj::value* value){
            if(!str(value))return false;
            auto text=sv(value->as_string());
            if(text.starts_with('-'))text.remove_prefix(1);
            return decimal_text(text,true);
        }
        bool bybit_price_limit(const bj::value* data,std::string_view symbol){
            // The response table describes an array; the JSON example has a single object.
            if(arr(data)&&data->as_array().size()==1)data=&data->as_array().front();
            if(!obj(data)||!eq(field(*data,"symbol"),symbol))return false;
            for(const auto key:{"buyLmt","sellLmt"}){
                const auto* price=field(*data,key);
                if(!str(price)||!decimal_text(sv(price->as_string()),false))return false;
            }
            return true;
        }
        bool bybit_pool_coin(const bj::value* value,std::string_view pool){
            if(!str(value))return false;
            const auto coin=sv(value->as_string());
            if(pool=="inverse")return symbol_ok(coin,SymbolFormat::upper_alnum)&&coin!="USDT"&&coin!="USDC";
            return (pool=="USDT"||pool=="USDC")&&coin==pool;
        }
        bool bybit_insurance(const bj::value* data,std::string_view pool){
            const auto valid=[&](const bj::value& row){
                return strings(row,{"symbols","updateTime"})&&bybit_pool_coin(field(row,"coin"),pool)&&
                    bybit_signed_decimal(field(row,"balance"))&&bg_uint(field(row,"updateTime")).value_or(0)>0;
            };
            return arr(data)&&data->as_array().size()<=4096&&std::ranges::all_of(data->as_array(),valid);
        }
        bool bybit_adl(const bj::value* data,std::string_view coin){
            if(!arr(data)||data->as_array().size()>4096)return false;
            for(const auto& row:data->as_array()){
                if(!bybit_pool_coin(field(row,"c"),coin)||!strings(row,{"s"})||
                    !symbol_ok(sv(field(row,"s")->as_string()),SymbolFormat::upper_alnum_dash))return false;
                // The table uses strings; the published example uses JSON numbers including mb.
                // Validate the representation only. The original RAW payload is not reserialized.
                const auto* balance=field(row,"b");
                const bool numeric=balance&&balance->is_number();
                for(const auto key:{"b","i_pr","pr","adl_tt","adl_sr"}){
                    const auto* value=field(row,key);
                    if(numeric?(!value||!value->is_number()):!bybit_signed_decimal(value))return false;
                }
                const auto* mb=field(row,"mb");
                if(!eq(mb,"")&&!(numeric&&mb&&mb->is_number()))return false;
            }
            return true;
        }
        enum class BybitBook { standard, rpi, full };
        bool bybit_side(const bj::value* side,std::size_t depth,bool delta,bool bids,BybitBook book){
            // A delta can remove the entire previous side and insert its replacement.
            if(!arr(side)||side->as_array().size()>(delta?2*depth:depth))return false;
            std::string_view previous;
            std::size_t inserts=0,removals=0;
            for(const auto& level:side->as_array()){
                if(!level.is_array()||level.as_array().size()!=(book==BybitBook::rpi?3u:2u))return false;
                const auto& pair=level.as_array();
                if(!str(&pair[0]))return false;
                auto price=sv(pair[0].as_string());
                if(!decimal_text(price,false))return false;
                bool present=false;
                for(std::size_t i=1;i<pair.size();++i){
                    if(!str(&pair[i]))return false;
                    const auto size=sv(pair[i].as_string());
                    if(!decimal_text(size,true))return false;
                    present|=size.find_first_not_of("0.")!=size.npos;
                }
                if(present)++inserts;
                else if(delta)++removals;
                else return false;
                if(inserts>depth||removals>depth)return false;
                if(delta&&book!=BybitBook::full)continue;
                // Compare exact positive decimals without floating point or scale conversion.
                price.remove_prefix(price.find_first_not_of('0'));
                if(price.contains('.')){
                    while(price.ends_with('0'))price.remove_suffix(1);
                    if(price.ends_with('.'))price.remove_suffix(1);
                }
                const auto whole=[](std::string_view p){return p.substr(0,p.find('.')).size();};
                if(!previous.empty()){
                    const auto cmp=whole(previous)==whole(price)?previous<=>price:whole(previous)<=>whole(price);
                    if(bids?cmp<=0:cmp>=0)return false;
                }
                previous=price;
            }
            return true;
        }
        FrameKind bybit_book(const PreparedStream& r,const bj::value& frame){
            const auto* data=field(frame,"data");
            const auto* type=field(frame,"type");
            const bool delta=eq(type,"delta"),deep=r.rule.data==StreamData::delta;
            const auto level=std::string_view(r.rule.channel).substr(sizeof("orderbook.")-1);
            const auto book=level=="full"?BybitBook::full:level=="rpi"?BybitBook::rpi:BybitBook::standard;
            if((book!=BybitBook::standard&&!deep)||(book==BybitBook::full&&!delta))return FrameKind::malformed;
            if(!deep&&!eq(type,"snapshot"))return FrameKind::unrelated;
            if((!delta&&!eq(type,"snapshot"))||!obj(data)||!eq(field(*data,"s"),r.symbol)||
                !positive_integer(field(*data,"u")))return FrameKind::malformed;
            if(deep&&(!positive_integer(field(*data,"seq"))||!positive_integer(field(frame,"ts"))||
                (field(frame,"cts")&&!positive_integer(field(frame,"cts")))||
                (book!=BybitBook::full&&delta&&numeric_eq(field(*data,"u"),1))))return FrameKind::malformed;
            // Full deltas have a local parsing ceiling, not a guaranteed upstream depth.
            std::size_t depth=book==BybitBook::full?10000:50;
            if(book==BybitBook::standard){
                const auto parsed=std::from_chars(level.data(),level.data()+level.size(),depth);
                if(parsed.ec!=std::errc{}||parsed.ptr!=level.data()+level.size()||!depth||depth>1000)
                    return FrameKind::malformed;
            }
            if(!bybit_side(field(*data,"b"),depth,delta,true,book)||
                !bybit_side(field(*data,"a"),depth,delta,false,book))return FrameKind::malformed;
            return delta?FrameKind::delta:FrameKind::snapshot;
        }
        bool bg_levels(const bj::value* v,std::size_t width,std::size_t max){
            return arr(v)&&v->as_array().size()<=max&&std::ranges::all_of(v->as_array(),[&](const auto& row){
                if(!row.is_array()||row.as_array().size()!=width)return false;
                const auto& a=row.as_array();if(!bg_decimal(&a[0],false))return false;
                for(std::size_t i=1;i<a.size();++i)if(!bg_decimal(&a[i]))return false;
                return true;
            });
        }
        bool bg_strings(const bj::value& x,std::initializer_list<std::string_view> names){
            return obj(&x)&&std::ranges::all_of(names,[&](auto n){return str(field(x,n));});
        }
        bool bg_margin_coin(const bj::value& x){
            const auto* rates=field(x,"discountRateList");
            return bg_strings(x,{"marginCoin","status"})&&arr(rates)&&
                std::ranges::all_of(rates->as_array(),[](const auto& rate){return bg_strings(rate,{"discountRate","tierStartValue"});});
        }
        const bj::value* bg_push_coin(std::string_view topic,const bj::value& row){
            return field(row,topic=="margin-coins"&&!field(row,"list")?"marginCoin":"coin");
        }
        bool bg_row(const PreparedStream& r,const bj::value& x,bool update){
            const auto t=std::string_view(r.rule.channel);
            if(!obj(&x))return false;
            if(t=="ticker")return str(field(x,"lastPrice"));
            if(t=="kline")return bg_strings(x,{"start","open","close","high","low"})&&
                bg_uint(field(x,"start")).value_or(0)>0&&bg_decimal(field(x,"open"),false)&&bg_decimal(field(x,"close"),false)&&bg_decimal(field(x,"high"),false)&&bg_decimal(field(x,"low"),false)&&
                (!field(x,"volume")||bg_decimal(field(x,"volume")))&&(!field(x,"turnover")||bg_decimal(field(x,"turnover")));
            if(t=="reality-fills")return eq(field(x,"symbol"),r.symbol)&&bg_strings(x,{"execId","execVenue","price","side","size","ts"})&&
                bg_decimal(field(x,"price"),false)&&bg_decimal(field(x,"size"),false)&&bg_uint(field(x,"ts")).value_or(0)>0&&
                (eq(field(x,"side"),"buy")||eq(field(x,"side"),"sell"))&&
                (eq(field(x,"execVenue"),"lit_market")||eq(field(x,"execVenue"),"internal_market"));
            if(t=="publicTrade")return bg_strings(x,{"p","S","T","v","i"})&&bg_decimal(field(x,"p"),false)&&bg_decimal(field(x,"v"),false)&&
                (eq(field(x,"S"),"buy")||eq(field(x,"S"),"sell"))&&bg_uint(field(x,"T")).value_or(0)>0;
            if(t=="liquidation")return bg_strings(x,{"symbol","side","price","amount","ts"})&&bitget_ws_symbol(sv(field(x,"symbol")->as_string()),r.instrument_type)&&
                (r.symbol.empty()||eq(field(x,"symbol"),r.symbol))&&
                (eq(field(x,"side"),"buy")||eq(field(x,"side"),"sell"))&&bg_decimal(field(x,"price"),false)&&bg_decimal(field(x,"amount"),false)&&bg_uint(field(x,"ts")).value_or(0)>0;
            if(t=="instruments")return bg_strings(x,{"baseCoin","quoteCoin","status"});
            if(t=="funding-rate"){
                if(!eq(field(x,"symbol"),r.symbol))return false;
                if(!update)return bg_strings(x,{"fundingRate","fundingRateInterval","nextUpdate"});
                // Settlement-period and cash-dividend updates may contain only changed fields.
                bool any=false;
                for(auto name:{"fundingRate","fundingRateInterval","nextUpdate","minFundingRate","maxFundingRate","lastFundingRate","nextFundingRate","baseInterestRate","impactMarginNotional","cashDividend","cashDividendNextUpdate"}){
                    if(const auto* v=field(x,name)){if(!str(v)&&!(v->is_null()&&(std::string_view(name)=="cashDividend"||std::string_view(name)=="cashDividendNextUpdate")))return false;any=true;}
                }
                return any;
            }
            if(t=="open-interest-limit"){
                const auto* notional=field(x,"singleNotionalValue");
                if(!notional)notional=field(x,"notionalValue"); // Вариант официального примера.
                return eq(field(x,"symbol"),r.symbol)&&str(notional)&&
                    bg_strings(x,{"singlePositionRatio","totalNotionalValue","totalPositionRatio"});
            }
            if(t=="position-tier")return eq(field(x,"symbol"),r.symbol)&&arr(field(x,"list"))&&std::ranges::all_of(field(x,"list")->as_array(),[](const auto& row){return bg_strings(row,{"tier","leverage","minTierValue","maxTierValue","mmr"});});
            if(t=="margin-loan")return eq(field(x,"coin"),r.symbol)&&bg_strings(x,{"status","limit","dailyInterest","annualInterest"});
            if(t=="margin-coins"){
                if(!eq(bg_push_coin(t,x),r.symbol))return false;
                const auto* list=field(x,"list");
                return list?(arr(list)&&std::ranges::all_of(list->as_array(),bg_margin_coin)):bg_margin_coin(x);
            }
            if(bg_depth(t)){
                const auto width=t.starts_with("rpi-")?3U:2U;
                const std::size_t max=t.ends_with("50")?50U:t.ends_with("5")?5U:t.ends_with("1")?1U:16384U;
                return bg_uint(field(x,"seq")).value_or(0)>0&&bg_levels(field(x,"a"),width,max)&&bg_levels(field(x,"b"),width,max)&&
                    (r.rule.data!=StreamData::delta||bg_uint(field(x,"pseq")).has_value());
            }
            return false;
        }
        std::string_view verb(StreamCommand command) { return command==StreamCommand::subscribe?"subscribe":"unsubscribe"; }
        FrameKind data_kind(const PreparedStream& r) { return r.rule.data==StreamData::snapshot?FrameKind::snapshot:FrameKind::event; }
    }
    std::expected<ProtocolCatalog,ProtocolIssue> ProtocolCatalog::compile(std::string_view exchange,
        std::string_view revision,const ProtocolTrust& trust,const bj::value& doc) {
        try {
            if (!valid_identifier(exchange) || !valid_identifier(revision) || !doc.is_object() || doc.as_object().size()!=3 ||
                !arr(field(doc,"profiles")) || !arr(field(doc,"streams")) || !arr(field(doc,"rpcs")) || trust.profiles.size()>128 || trust.streams.size()>4096 || trust.rpcs.size()>4096) return invalid();
            const auto& profiles=field(doc,"profiles")->as_array();
            const auto& streams=field(doc,"streams")->as_array();
            const auto& rpcs=field(doc,"rpcs")->as_array();
            if (profiles.size()!=trust.profiles.size() || streams.size()!=trust.streams.size() || rpcs.size()!=trust.rpcs.size()) return invalid();
            ProtocolCatalog result;
            QuotaDefinitions quotas;
            for (const auto& value:profiles) {
                if (!value.is_string()) return invalid();
                const auto id=sv(value.as_string()); const auto it=trust.profiles.find(id);
                if (it==trust.profiles.end() || it->second.id!=id || !valid_profile(it->second) || !valid_advanced_profile(it->second) ||
                    !quotas.add(it->second.quotas) || !result.profiles_.emplace(it->first,it->second).second) return invalid();
            }
            for (const auto& value:streams) {
                if (!value.is_object() || value.as_object().size()!=3 || !str(field(value,"id")) ||
                    !str(field(value,"profile")) || !str(field(value,"channel"))) return invalid();
                auto id=std::string(sv(field(value,"id")->as_string()));
                const auto it=trust.streams.find(id);
                if (!valid_identifier(id) || !id.starts_with(std::string(exchange)+".") || it==trust.streams.end() ||
                    !eq(field(value,"profile"),it->second.profile) || !eq(field(value,"channel"),it->second.channel) ||
                    !it->second.source.starts_with("https://")) return invalid();
                const auto* p=result.profile(it->second.profile);
                if (!p || !read_stream(*p) || !quota_plan(p->quotas,QuotaAction::connect) ||
                    !quota_plan(p->quotas,QuotaAction::subscribe) || !quota_plan(p->quotas,QuotaAction::unsubscribe)) return invalid();
                StreamDescriptor d{{id,std::string(exchange),p->id,std::string(revision),p->environment,
                     OperationKind::websocket_subscription,p->access,Effect::read,false},it->second};
                if (!result.streams_.emplace(std::move(id),std::move(d)).second) return invalid();
            }
            for (const auto& value:rpcs) {
                if (!value.is_object() || value.as_object().size()!=3 || !str(field(value,"id")) ||
                    !str(field(value,"profile")) || !str(field(value,"method"))) return invalid();
                auto id=std::string(sv(field(value,"id")->as_string()));
                const auto it=trust.rpcs.find(id);
                if (!valid_identifier(id) || !id.starts_with(std::string(exchange)+".") || it==trust.rpcs.end() ||
                    result.stream(id) || !eq(field(value,"profile"),it->second.profile) ||
                    !eq(field(value,"method"),it->second.method) || !it->second.source.starts_with("https://") ||
                    it->second.wire!=RpcWire::binance_time || it->second.method!="time" || it->second.request_weight!=1) return invalid();
                const auto* p=result.profile(it->second.profile);
                if (!p || p->protocol!=Protocol::websocket_rpc || p->encoding!=FrameEncoding::json ||
                    p->auth!=SessionAuth::none || p->access!=Access::public_data ||
                    !quota_plan(p->quotas,QuotaAction::connect) || !quota_plan(p->quotas,QuotaAction::rpc)) return invalid();
                RpcDescriptor d{{id,std::string(exchange),p->id,std::string(revision),p->environment,
                    OperationKind::websocket_rpc,Access::public_data,Effect::read,false},it->second};
                if (!result.rpcs_.emplace(std::move(id),std::move(d)).second) return invalid();
            }
            return result;
        } catch (const std::bad_alloc&) { return std::unexpected(ProtocolIssue::resource_limit); }
    }
    const ProtocolProfile* ProtocolCatalog::profile(std::string_view id) const {
        const auto it=profiles_.find(id); return it==profiles_.end()?nullptr:&it->second;
    }
    const StreamDescriptor* ProtocolCatalog::stream(std::string_view id) const {
        const auto it=streams_.find(id); return it==streams_.end()?nullptr:&it->second;
    }
    const RpcDescriptor* ProtocolCatalog::rpc(std::string_view id) const {
        const auto it=rpcs_.find(id); return it==rpcs_.end()?nullptr:&it->second;
    }
    bool ProtocolCatalog::compatible_with(const ProtocolCatalog& previous) const {
        if (profiles_!=previous.profiles_ || streams_.size()!=previous.streams_.size() || rpcs_.size()!=previous.rpcs_.size()) return false;
        for (const auto& [id,old]:previous.streams_) {
            const auto* now=stream(id);
            if (!now || !same_identity(now->identity,old.identity) || now->rule!=old.rule) return false;
        }
        for (const auto& [id,old]:previous.rpcs_) {
            const auto* now=rpc(id);
            if (!now || !same_identity(now->identity,old.identity) || now->rule!=old.rule) return false;
        }
        return true;
    }
    std::expected<PreparedRpc,ProtocolIssue> prepare_rpc(const ProtocolCatalog& catalog,
        std::string_view operation,const bj::value& params,std::uint64_t request_id) {
        try {
            const auto* d=catalog.rpc(operation);
            if (!d) return std::unexpected(ProtocolIssue::unsupported);
            const auto* p=catalog.profile(d->identity.profile);
            if (!p || p->auth!=SessionAuth::none || p->access!=Access::public_data ||
                p->protocol!=Protocol::websocket_rpc || d->rule.wire!=RpcWire::binance_time)
                return std::unexpected(ProtocolIssue::unsupported);
            if (!params.is_object() || !params.as_object().empty()) return std::unexpected(ProtocolIssue::invalid_params);
            if (!request_id || request_id>9007199254740991ULL) return std::unexpected(ProtocolIssue::invalid_context);
            auto id=std::to_string(request_id);
            auto message=bj::serialize(bj::object{{"id",id},{"method",d->rule.method}});
            auto quota=quota_plan(p->quotas,QuotaAction::rpc);
            if (!quota) return std::unexpected(quota.error()==QuotaIssue::memory_limit?ProtocolIssue::resource_limit:ProtocolIssue::unsupported);
            return PreparedRpc{d->identity,*p,d->rule,std::move(id),std::move(message),std::move(*quota)};
        } catch (const std::bad_alloc&) { return std::unexpected(ProtocolIssue::resource_limit); }
    }
    RpcFrame classify_rpc_frame(const PreparedRpc& r,const bj::value& v) {
        if (!v.is_object()) return RpcFrame::malformed;
        if (!eq(field(v,"id"),r.request_id)) return RpcFrame::unrelated;
        const auto* status=field(v,"status");
        if (!integer(status)) return RpcFrame::malformed;
        const auto* result=field(v,"result"); const auto* error=field(v,"error");
        if (numeric_eq(status,200)) {
            if (error || !obj(result)) return RpcFrame::malformed;
            const auto* time=field(*result,"serverTime");
            return integer(time) && (time->is_uint64()?time->as_uint64()>0:time->as_int64()>0)?RpcFrame::success:RpcFrame::malformed;
        }
        const auto n=status->is_uint64()?status->as_uint64():status->as_int64()<0?0ULL:static_cast<std::uint64_t>(status->as_int64());
        return n>=400 && n<=599 && !result && obj(error) && integer(field(*error,"code")) && str(field(*error,"msg"))?
            RpcFrame::error:RpcFrame::malformed;
    }
    std::expected<PreparedStream,ProtocolIssue> prepare_stream(const ProtocolCatalog& catalog,
        std::string_view operation,const bj::value& params,StreamCommand command,StreamContext context) {
        try {
            const auto* d=catalog.stream(operation);
            if (!d) return std::unexpected(ProtocolIssue::unsupported);
            const auto* p=catalog.profile(d->identity.profile);
            if (!p || !read_stream(*p)) return std::unexpected(ProtocolIssue::unsupported);
            if(!params.is_object())return std::unexpected(ProtocolIssue::invalid_params);
            const bool binary=p->encoding==FrameEncoding::json_sbe;
            const bool bg=d->rule.wire==StreamWire::bitget_args;
            const auto topic=std::string_view(d->rule.channel);
            const bool bx=d->rule.wire==StreamWire::bingx_data_type;
            const bool by=d->rule.wire==StreamWire::bybit_args;
            const bool coin=bg&&!binary&&bg_coin(topic),kline=topic=="kline"&&((bg&&!binary)||bx||by);
            const bool option=by&&p->id=="v5-ws-option";
            const bool base_coin=option&&topic=="publicTrade";
            const bool pool=by&&(topic=="insurance"||topic=="adlAlert");
            const auto* symbol=field(params,(coin||pool)?"coin":base_coin?"base_coin":"symbol");
            const bool category_only=bg&&!binary&&(topic=="instruments"||(topic=="liquidation"&&!symbol));
            const auto* instrument=field(params,"instrument_type");
            const auto* interval=field(params,"interval");
            const auto symbol_valid=[&]{
                if(!str(symbol))return false;
                const auto text=sv(symbol->as_string());
                if(pool)return p->id=="v5-ws-inverse"?text=="inverse":
                    p->id=="v5-ws-linear"&&(text=="USDT"||text=="USDC");
                if(option&&!base_coin)return bybit_option_symbol(text);
                if(by&&(p->id=="v5-ws-linear"||p->id=="v5-ws-inverse")){
                    const auto split=text.find('-');
                    if(split!=text.npos&&!bybit_expiry(text.substr(split+1)))return false;
                }
                if(bg&&eq(instrument,"coin-futures"))return bitget_ws_symbol(text,"coin-futures");
                return symbol_ok(text,d->rule.symbol_format);
            };
            if((!category_only&&!symbol_valid())||
                (category_only&&symbol)||(!bg&&instrument)||(!kline&&interval)||
                params.as_object().size()!=static_cast<std::size_t>((category_only?0:1)+(instrument?1:0)+(kline?1:0)))return std::unexpected(ProtocolIssue::invalid_params);
            if((binary||category_only||bg_future(topic))&&!instrument)return std::unexpected(ProtocolIssue::invalid_params);
            if(bg&&bg_reality(topic)&&(!symbol||!sv(symbol->as_string()).starts_with("R")||(instrument&&!eq(instrument,"UTA"))))return std::unexpected(ProtocolIssue::invalid_params);
            if(coin&&instrument)return std::unexpected(ProtocolIssue::invalid_params);
            if(instrument&&!( (bg&&bg_reality(topic)&&eq(instrument,"UTA"))||eq(instrument,"spot")||eq(instrument,"usdt-futures")||eq(instrument,"coin-futures")||eq(instrument,"usdc-futures")))return std::unexpected(ProtocolIssue::invalid_params);
            if(bg_future(topic)&&eq(instrument,"spot"))return std::unexpected(ProtocolIssue::invalid_params);
            if(kline&&bx&&!bingx_interval(interval))return std::unexpected(ProtocolIssue::invalid_params);
            if(kline&&by&&!bybit_interval(interval))return std::unexpected(ProtocolIssue::invalid_params);
            if(kline&&bg&&!(eq(interval,"1m")||eq(interval,"3m")||eq(interval,"5m")||eq(interval,"15m")||eq(interval,"30m")||eq(interval,"1H")||eq(interval,"4H")||eq(interval,"6H")||eq(interval,"12H")||eq(interval,"1D")))return std::unexpected(ProtocolIssue::invalid_params);
            // 2^53-1 — совместимый с JSON consumers верхний предел ID,
            // не биржевая квота. Повтор ID/epoch контролирует менеджер.
            if (context.request_id==0 || context.request_id>9007199254740991ULL ||
                (command!=StreamCommand::subscribe && command!=StreamCommand::unsubscribe) ||
                (d->rule.wire==StreamWire::gate_channel && context.utc_seconds<=0)) return std::unexpected(ProtocolIssue::invalid_context);
            PreparedStream r{d->identity,*p,d->rule,command,symbol?std::string(sv(symbol->as_string())):std::string{},{},
                std::to_string(context.request_id),{},context.request_id};
            if(instrument)r.instrument_type=std::string(sv(instrument->as_string()));
            if(coin)r.instrument_type="uta";
            if(bg&&bg_reality(topic))r.instrument_type="UTA";
            if(kline)r.interval=std::string(sv(interval->as_string()));
            const auto op=std::string(verb(command));
            bj::object msg;
            switch (r.rule.wire) {
            case StreamWire::bitget_args:
                r.topic=r.rule.channel; msg={{"op",op},{"args",bj::array{bitget_arg(r)}}}; break;
            case StreamWire::binance_stream:
                r.topic=lower(r.symbol)+"@"+r.rule.channel;
                msg={{"method",command==StreamCommand::subscribe?"SUBSCRIBE":"UNSUBSCRIBE"},
                    {"params",bj::array{r.topic}},{"id",r.request_id}}; break;
            case StreamWire::bingx_data_type:
                r.topic=r.symbol+"@"+r.rule.channel;
                if(kline)r.topic+='_'+r.interval;
                msg={{"id",r.request_id},{"reqType",command==StreamCommand::subscribe?"sub":"unsub"},{"dataType",r.topic}}; break;
            case StreamWire::bybit_args:
                r.topic=kline?r.rule.channel+"."+r.interval+"."+r.symbol:r.rule.channel+"."+r.symbol;
                msg={{"req_id",r.request_id},{"op",op},{"args",bj::array{r.topic}}}; break;
            case StreamWire::gate_channel:
                r.topic=r.rule.channel;
                msg={{"time",context.utc_seconds},{"id",r.numeric_id},{"channel",r.topic},{"event",op},{"payload",bj::array{r.symbol}}}; break;
            default: return std::unexpected(ProtocolIssue::unsupported);
            }
            auto quota=quota_plan(p->quotas,command==StreamCommand::subscribe?QuotaAction::subscribe:QuotaAction::unsubscribe);
            if (!quota) return std::unexpected(quota.error()==QuotaIssue::memory_limit?ProtocolIssue::resource_limit:ProtocolIssue::unsupported);
            r.quota=std::move(*quota);
            r.message=bj::serialize(msg); return r;
        } catch (const std::bad_alloc&) { return std::unexpected(ProtocolIssue::resource_limit); }
    }
    bool bitget_ws_symbol(std::string_view symbol,std::string_view instrument_type){
        // Get Instruments UTA публикует coin-margined символы с суффиксом
        // _CM (например BTCUSD_CM). На wire символ остаётся неизменным.
        if(instrument_type=="coin-futures"&&symbol.size()<=64&&symbol.ends_with("_CM"))symbol.remove_suffix(3);
        return symbol_ok(symbol,SymbolFormat::upper_alnum);
    }
    bool bybit_full_snapshot(const bj::value& book){
        if(!obj(&book))return false;
        const auto* sym=field(book,"s");
        const auto* bids=field(book,"b");
        const auto* asks=field(book,"a");
        return str(sym)&&!sym->as_string().empty()&&
            positive_integer(field(book,"u"))&&positive_integer(field(book,"seq"))&&
            bybit_side(bids,100000,false,true,BybitBook::full)&&
            bybit_side(asks,100000,false,false,BybitBook::full)&&
            (!bids->as_array().empty()||!asks->as_array().empty());
    }
    std::optional<std::pair<std::uint64_t,std::uint64_t>> bitget_depth_sequence(const bj::value& v){
        const auto* data=field(v,"data");if(!arr(data)||data->as_array().size()!=1)return {};
        const auto& x=data->as_array().front();const auto seq=bg_uint(field(x,"seq")),prev=bg_uint(field(x,"pseq"));
        if(!seq||!*seq||!prev)return {};
        return std::pair{*seq,*prev};
    }
    FrameKind classify_stream_frame(const PreparedStream& r,const bj::value& v) {
        if (!v.is_object()) return FrameKind::malformed;
        const auto* id=field(v,"id"); const auto* code=field(v,"code");
        const auto* event=field(v,"event"); const auto* data=field(v,"data");
        const auto op=verb(r.command);
        switch (r.rule.wire) {
        case StreamWire::bitget_args:{
            const auto* arg=field(v,"arg");
            const auto* action=field(v,"action");
            const bool snapshot=eq(action,"snapshot"),update=eq(action,"update");
            // Bitget returns an uncorrelated whitelist rejection on the dedicated
            // signed Reality connection. The rejection applies to the credential.
            if(!arg&&r.profile.auth==SessionAuth::signed_login&&bg_reality(r.rule.channel)&&
                eq(event,"error")&&(numeric_eq(code,30035)||eq(code,"30035")))return FrameKind::access_denied;
            // Bitget опускает arg.coin в margin push, но возвращает его
            // в ACK. RAW можно маршрутизировать, только если все строки
            // относятся к монете этой подписки.
            const bool coin_from_rows=(snapshot||update)&&!event&&bg_coin(r.rule.channel)&&obj(arg)&&!field(*arg,"coin");
            const bool tier_from_data=(snapshot||update)&&!event&&r.rule.channel=="position-tier"&&obj(arg)&&!field(*arg,"symbol");
            if(!bg_arg(arg,r,coin_from_rows,tier_from_data))return FrameKind::unrelated;
            if(tier_from_data&&(!obj(data)||!eq(field(*data,"symbol"),r.symbol)))return FrameKind::unrelated;
            if(coin_from_rows&&(!arr(data)||data->as_array().empty()||
                !std::ranges::all_of(data->as_array(),[&](const auto& row){return eq(bg_push_coin(r.rule.channel,row),r.symbol);})))
                return FrameKind::unrelated;
            if (eq(event,op)) return code?FrameKind::malformed:FrameKind::ack;
            if (eq(event,"error")) return FrameKind::nack;
            // После отправки unsubscribe ещё могут прийти кадры data. Они
            // относятся к уже закрываемой подписке, не являются ACK и не
            // должны влиять на соседние подписки физического соединения.
            if(r.command==StreamCommand::unsubscribe&&!event&&(snapshot||update))return FrameKind::ignored;
            if(r.profile.encoding==FrameEncoding::json_sbe)return FrameKind::malformed;
            if(!snapshot&&!update)return FrameKind::unrelated;
            if(r.rule.channel=="reality-orderbook"||r.rule.channel=="reality-orderbook-segmented"){
                const auto width=r.rule.channel=="reality-orderbook"?2U:3U;
                return snapshot&&obj(data)&&bg_levels(field(*data,"a"),width,16384U)&&bg_levels(field(*data,"b"),width,16384U)?FrameKind::snapshot:FrameKind::malformed;
            }
            if(r.rule.channel=="position-tier"){
                const bool valid=obj(data)?bg_row(r,*data,update):
                    arr(data)&&data->as_array().size()==1&&bg_row(r,data->as_array().front(),update);
                if(!valid)return FrameKind::malformed;
                return snapshot?FrameKind::snapshot:FrameKind::event;
            }
            if(!arr(data)||data->as_array().empty()||(bg_depth(r.rule.channel)&&data->as_array().size()!=1)||!std::ranges::all_of(data->as_array(),[&](const auto& x){return bg_row(r,x,update);}))return FrameKind::malformed;
            if(r.rule.data==StreamData::delta){
                if(!bitget_depth_sequence(v))return FrameKind::malformed;
                return snapshot?FrameKind::snapshot:FrameKind::delta;
            }
            if(r.rule.data==StreamData::event)return FrameKind::event;
            return snapshot?FrameKind::snapshot:FrameKind::malformed;
        }
        case StreamWire::binance_stream:
            if (id) {
                if (!eq(id,r.request_id)) return FrameKind::unrelated;
                if (integer(code)) return FrameKind::nack;
                const auto* result=field(v,"result");
                return result && result->is_null()?FrameKind::ack:FrameKind::malformed;
            }
            // Используем документированный /stream (combined), а не
            // неявное переключение на raw mode. Оба идентификатора важны.
            if (!eq(field(v,"stream"),r.topic)) return FrameKind::unrelated;
            if (!obj(data) || !eq(field(*data,"s"),r.symbol)) return FrameKind::malformed;
            return integer(field(*data,"u")) && str(field(*data,"b")) && str(field(*data,"B")) &&
                str(field(*data,"a")) && str(field(*data,"A"))?data_kind(r):FrameKind::malformed;
        case StreamWire::bingx_data_type:
            if (id) {
                if (!eq(id,r.request_id)) return FrameKind::unrelated;
                if (integer(code) && !numeric_eq(code,0)) return FrameKind::nack;
                const auto* topic=field(v,"dataType");
                // Live capture (2026-12-11): успешный ACK BingX содержит
                // string id, code=0, msg="", dataType="", data=null.
                // Пустой topic в ACK означает отсутствие echo, а не
                // рыночные данные. Корреляция остаётся по точному ID
                // текущей команды; непустой topic обязан совпадать.
                // Для snapshot ниже по-прежнему требуется точный topic.
                if ((topic && !eq(topic,"") && !eq(topic,r.topic)) ||
                    (data && !data->is_null())) return FrameKind::malformed;
                return numeric_eq(code,0)?FrameKind::ack:FrameKind::malformed;
            }
            if (!eq(field(v,"dataType"),r.topic)) return FrameKind::unrelated;
            if(r.command==StreamCommand::unsubscribe)return FrameKind::ignored;
            return bingx_market_data(r,v,data)?data_kind(r):FrameKind::malformed;
        case StreamWire::bybit_args:
            if(eq(field(v,"type"),"COMMAND_RESP")){
                // Option COMMAND_RESP can omit both op and req_id. Only one
                // command per topic is outstanding on the ordered session.
                if(r.profile.id!="v5-ws-option"||(field(v,"req_id")&&!eq(field(v,"req_id"),r.request_id))||
                    (field(v,"op")&&!eq(field(v,"op"),op)))return FrameKind::unrelated;
                if(!obj(data)||!boolean(field(v,"success"))||field(v,"topic"))return FrameKind::malformed;
                const auto* ok=field(*data,"successTopics");
                const auto* fail=field(*data,"failTopics");
                if(!arr(ok)||!arr(fail)||ok->as_array().size()+fail->as_array().size()!=1)
                    return FrameKind::malformed;
                const bool accepted=fail->as_array().empty();
                const auto& topic=(accepted?ok:fail)->as_array().front();
                if(!str(&topic)||topic.as_string().empty())return FrameKind::malformed;
                if(!eq(&topic,r.topic))return FrameKind::unrelated;
                return accepted&&field(v,"success")->as_bool()?FrameKind::ack:FrameKind::nack;
            }
            if (const auto* req=field(v,"req_id")) {
                if (!eq(req,r.request_id) || !eq(field(v,"op"),op)) return FrameKind::unrelated;
                if(r.profile.id=="v5-ws-option"&&(data||field(v,"type")||field(v,"topic")))
                    return FrameKind::malformed;
                const auto* success=field(v,"success");
                return boolean(success)?(success->as_bool()?FrameKind::ack:FrameKind::nack):FrameKind::malformed;
            }
            if (!eq(field(v,"topic"),r.topic)) return FrameKind::unrelated;
            if (r.command==StreamCommand::unsubscribe) return FrameKind::ignored;
            if(r.rule.channel.starts_with("orderbook."))return bybit_book(r,v);
            if(r.rule.channel=="priceLimit"){
                return !field(v,"type")&&positive_integer(field(v,"ts"))&&bybit_price_limit(data,r.symbol)?
                    FrameKind::snapshot:FrameKind::malformed;
            }
            if(r.rule.channel=="adlAlert"){
                const auto* type=field(v,"type");
                return (eq(type,"snapshot")||eq(type,"delta"))&&positive_integer(field(v,"ts"))&&
                    bybit_adl(data,r.symbol)?FrameKind::event:FrameKind::malformed;
            }
            if(r.rule.channel=="insurance"){
                // Only changed isolated balances are published, not a complete pool baseline.
                const auto* type=field(v,"type");
                return (eq(type,"snapshot")||eq(type,"delta"))&&positive_integer(field(v,"ts"))&&
                    bybit_insurance(data,r.symbol)?FrameKind::event:FrameKind::malformed;
            }
            if (r.rule.channel=="publicTrade") {
                if (!eq(field(v,"type"),"snapshot")) return FrameKind::unrelated;
                const bool valid=r.profile.id=="v5-ws-option"?
                    bybit_option_trades(v,r.symbol):bybit_trades(data,r.symbol);
                return valid?data_kind(r):FrameKind::malformed;
            }
            if (r.rule.channel=="kline") {
                if (!eq(field(v,"type"),"snapshot")) return FrameKind::unrelated;
                return bybit_klines(data,r.interval)?data_kind(r):FrameKind::malformed;
            }
            if (r.rule.channel=="allLiquidation") {
                if (!eq(field(v,"type"),"snapshot")) return FrameKind::unrelated;
                return bybit_liquidations(data,r.symbol)?data_kind(r):FrameKind::malformed;
            }
            if (r.rule.channel=="tickers") {
                if (!obj(data) || !eq(field(*data,"symbol"),r.symbol)) return FrameKind::malformed;
                const auto* type=field(v,"type");
                const bool linear_or_inverse=r.profile.id=="v5-ws-linear"||r.profile.id=="v5-ws-inverse";
                const bool option=r.profile.id=="v5-ws-option";
                if (linear_or_inverse && eq(type,"delta")) {
                    const auto* last=field(*data,"lastPrice");
                    return (!last || str(last))?FrameKind::delta:FrameKind::malformed;
                }
                if (!(eq(type,"snapshot") || (option && !type))) return FrameKind::unrelated;
                return str(field(*data,"lastPrice"))?FrameKind::snapshot:FrameKind::malformed;
            }
            return FrameKind::malformed;
        case StreamWire::gate_channel:
            if (!eq(field(v,"channel"),r.topic)) return FrameKind::unrelated;
            if (id && eq(event,op)) {
                if (!numeric_eq(id,r.numeric_id)) return FrameKind::unrelated;
                const auto* error=field(v,"error");
                if (obj(error)) return FrameKind::nack;
                const auto* result=field(v,"result");
                return (!error || error->is_null()) && obj(result) && eq(field(*result,"status"),"success")?
                    FrameKind::ack:FrameKind::malformed;
            }
            if (!eq(event,"update")) return FrameKind::unrelated;
            const auto* result=field(v,"result");
            if (!obj(result)) return FrameKind::malformed;
            if (!eq(field(*result,"currency_pair"),r.symbol)) return FrameKind::unrelated;
            return str(field(*result,"last"))?data_kind(r):FrameKind::malformed;
        }
        return FrameKind::malformed;
    }
}
