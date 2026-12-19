#include "exchanges/bybit/rest_signing.hpp"
#include <qxs/encoding.hpp>
#include <openssl/crypto.h>

namespace quaxis::gateway::bybit {
    namespace {
        using namespace std::chrono_literals;
        constexpr std::string_view origin="https://api.bybit.com";
        constexpr std::string_view format="QXG-BYBIT-V5-LIVE-1\n";
        constexpr std::string_view recv_window="5000";

        struct Credentials {
            std::string_view key,secret;
            bool rsa;
        };

        std::optional<Credentials> parse(qxs::crypto::ByteView bytes) {
            if (bytes.empty()||bytes.size()>16384) return {};
            std::string_view text(reinterpret_cast<const char*>(bytes.data()),bytes.size());
            if (!text.starts_with(format)) return {};
            text.remove_prefix(format.size());
            const auto algorithm_end=text.find('\n');
            if (algorithm_end==text.npos) return {};
            const auto algorithm=text.substr(0,algorithm_end);
            const bool rsa=algorithm=="RSA-SHA256";
            if (!rsa&&algorithm!="HMAC-SHA256") return {};
            text.remove_prefix(algorithm_end+1);
            const auto key_end=text.find('\n');
            if (key_end==text.npos) return {};
            const auto key=text.substr(0,key_end);
            auto secret=text.substr(key_end+1);
            if (!valid_identifier(key,256)||secret.empty()) return {};
            if (!rsa) {
                if (secret.ends_with('\n')) secret.remove_suffix(1);
                if (secret.empty()||secret.size()>1024||
                    !std::ranges::all_of(secret,[](unsigned char c){return c>=0x21&&c<=0x7e;})) return {};
            }
            return Credentials{key,secret,rsa};
        }

        qxs::Result<qxs::crypto::Bytes> sign_bytes(const Credentials& credentials,std::string_view preimage) {
            if (!credentials.rsa) return qxs::crypto::hmac(qxs::crypto::Mac::hmac_sha256,
                qxs::encoding::bytes(credentials.secret),qxs::encoding::bytes(preimage));
            const auto key=qxs::crypto::Key::private_pem(credentials.secret);
            if (!key||key->kind()!=qxs::crypto::KeyKind::rsa||!key->has_private())
                return std::unexpected(std::make_error_code(std::errc::invalid_argument));
            return key->sign(qxs::crypto::Signature::rsa_pkcs1_sha256,qxs::encoding::bytes(preimage));
        }

        template<class Buffer> struct Wipe {
            Buffer& value;
            ~Wipe(){if(!value.empty())OPENSSL_cleanse(value.data(),value.size());}
        };
    }

    std::expected<access::SignedFields,Status> sign_rest(const catalog::PreparedHttp& request,
        qxs::crypto::ByteView material,access::SigningTime time) {
        try {
            const auto& id=request.identity;
            const bool get=request.method==catalog::Method::get&&request.body.empty()&&request.content_type.empty();
            const bool post=request.method==catalog::Method::post&&request.query.empty()&&
                !request.body.empty()&&request.content_type=="application/json";
            if (id.exchange!="bybit"||id.profile!="v5"||id.environment!=Environment::live||
                id.kind!=OperationKind::rest||id.access!=Access::private_account||id.effect!=Effect::read||
                request.origin!=origin||!request.path.starts_with("/v5/")||!request.headers.empty()||(!get&&!post))
                return std::unexpected(Status::config_error);
            if (time.timestamp_ms<946684800000LL||time.timestamp_ms>4102444800000LL||
                time.uncertainty<0ms||time.uncertainty>500ms)
                return std::unexpected(Status::unavailable);
            const auto credentials=parse(material);
            if (!credentials) return std::unexpected(Status::auth_failed);

            const auto timestamp=std::to_string(time.timestamp_ms);
            const auto& payload=get?request.query:request.body;
            std::string preimage;
            preimage.reserve(timestamp.size()+credentials->key.size()+recv_window.size()+payload.size());
            Wipe wipe_preimage{preimage};
            preimage.append(timestamp).append(credentials->key).append(recv_window).append(payload);
            auto signature=sign_bytes(*credentials,preimage);
            if (!signature) return std::unexpected(Status::auth_failed);
            Wipe wipe_signature{*signature};
            auto encoded=credentials->rsa?qxs::encoding::base64_encode(*signature):qxs::encoding::hex_encode(*signature);
            if (!encoded) return std::unexpected(Status::auth_failed);
            Wipe wipe_encoded{*encoded};

            access::SignedFields fields{request.query,request.body,{}};
            fields.headers.reserve(4);
            fields.headers.emplace_back("X-BAPI-API-KEY",credentials->key);
            fields.headers.emplace_back("X-BAPI-TIMESTAMP",timestamp);
            fields.headers.emplace_back("X-BAPI-RECV-WINDOW",recv_window);
            fields.headers.emplace_back("X-BAPI-SIGN",*encoded);
            return fields;
        } catch (const std::bad_alloc&) {
            return std::unexpected(Status::overloaded);
        }
    }
}
