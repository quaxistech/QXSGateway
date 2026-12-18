#include "exchanges/bingx/private_rest.hpp"
#include "exchanges/bingx/reviewed_rest.hpp"
#include <qxs/encoding.hpp>
#include <qxs/json.hpp>
#include <algorithm>
#include <openssl/crypto.h>

namespace quaxis::gateway::bingx {
    namespace {
        namespace bj = boost::json;
        using namespace std::chrono_literals;
        using Claims = std::set<std::string,std::less<>>;

        struct Credentials { std::string_view key, secret; };
        std::optional<Credentials> parse_credentials(qxs::crypto::ByteView bytes, bool demo) {
            if (bytes.empty() || bytes.size() > 4096) return {};
            std::string_view material(reinterpret_cast<const char*>(bytes.data()), bytes.size());
            const auto format = demo ? "QXG-BINGX-SWAP-VST-1\n" : "QXG-BINGX-SWAP-REST-1\n";
            if (!material.starts_with(format)) return {};
            material.remove_prefix(std::string_view(format).size());
            if (material.ends_with('\n')) material.remove_suffix(1);
            const auto split = material.find('\n');
            if (split == material.npos) return {};
            const auto key = material.substr(0, split);
            const auto secret = material.substr(split + 1);
            if (!valid_identifier(key,1024) || !valid_identifier(secret,1024)) return {};
            return Credentials{key, secret};
        }

        std::expected<access::SignedFields,Status> sign(const catalog::PreparedHttp& request,
            qxs::crypto::ByteView material, access::SigningTime time) {
            const bool demo = request.identity.environment == Environment::demo;
            const auto operation = std::ranges::find_if(signed_reads,[&](const auto& row){
                return request.identity.id == row.id && request.path == row.path;
            });
            if (request.identity.exchange != "bingx" || request.identity.access != Access::private_account ||
                request.identity.effect != Effect::read || request.method != catalog::Method::get ||
                request.identity.profile != (demo ? "swap-account-vst" : "swap-account") ||
                request.identity.environment != (demo ? Environment::demo : Environment::live) ||
                request.origin != (demo ? "https://open-api-vst.bingx.com" : "https://open-api.bingx.com") ||
                operation == std::end(signed_reads) || !request.headers.empty() ||
                !request.body.empty() || !request.content_type.empty() || request.query.size() > 4096)
                return std::unexpected(Status::config_error);
            if (time.timestamp_ms < 946684800000LL || time.timestamp_ms > 4102444800000LL ||
                time.uncertainty < 0ms || time.uncertainty > 2s)
                return std::unexpected(Status::unavailable);
            const auto credentials = parse_credentials(material, demo);
            if (!credentials) return std::unexpected(Status::auth_failed);

            // These reviewed GETs have only scalar unreserved query values. The
            // ascending signing string is also the exact transmitted query prefix.
            std::map<std::string_view,std::string_view,std::less<>> params;
            auto query = std::string_view(request.query);
            while (!query.empty()) {
                const auto end = query.find('&');
                const auto pair = query.substr(0,end);
                const auto split = pair.find('=');
                if (split == pair.npos) return std::unexpected(Status::invalid_request);
                const auto name = pair.substr(0,split), value = pair.substr(split+1);
                if (!valid_identifier(name) || !valid_identifier(value) || name == "signature" || name == "timestamp" ||
                    !params.emplace(name,value).second)
                    return std::unexpected(Status::invalid_request);
                if (end == query.npos) break;
                query.remove_prefix(end+1);
                if (query.empty()) return std::unexpected(Status::invalid_request);
            }
            const auto currency = demo ? "VST" : "USDT";
            if (operation->currency) {
                const auto [it, inserted] = params.try_emplace("currency", currency);
                if (!inserted && it->second != currency) return std::unexpected(Status::invalid_request);
            } else if (params.contains("currency")) return std::unexpected(Status::invalid_request);
            const auto timestamp = std::to_string(time.timestamp_ms);
            params.emplace("timestamp",timestamp);
            std::string canonical;
            for (const auto& [key,value] : params) {
                if (!canonical.empty()) canonical += '&';
                canonical += key;
                canonical += '=';
                canonical += value;
            }
            auto mac = qxs::crypto::hmac(qxs::crypto::Mac::hmac_sha256,
                qxs::encoding::bytes(credentials->secret), qxs::encoding::bytes(canonical));
            if (!mac) return std::unexpected(Status::auth_failed);
            auto encoded = qxs::encoding::hex_encode(*mac);
            OPENSSL_cleanse(mac->data(), mac->size());
            if (!encoded) return std::unexpected(Status::internal_error);
            canonical += "&signature=";
            canonical += *encoded;
            OPENSSL_cleanse(encoded->data(), encoded->size());
            return access::SignedFields{std::move(canonical),{},{{"X-BX-APIKEY",std::string(credentials->key)}}};
        }

        std::expected<Claims,Status> prove_account(const access::Account& account,
            const access::Account& master, const execution::HttpResult& result) {
            if (account.id != master.id) return std::unexpected(Status::access_denied);
            if (result.status != Status::ok || !result.payload || !result.payload->json_valid ||
                result.payload->raw.size() > 65536) return std::unexpected(Status::auth_failed);
            qxs::JsonLimits limits;
            limits.max_bytes = 65536;
            limits.max_depth = 8;
            limits.max_nodes = 1024;
            const auto doc = qxs::parse_json(result.payload->raw, limits);
            if (!doc || !doc->is_object()) return std::unexpected(Status::auth_failed);
            const auto* data = doc->as_object().if_contains("data");
            const auto* row = data ? data->if_object() : nullptr;
            const auto* uid = row ? row->if_contains("uid") : nullptr;
            if (!uid || (!uid->is_int64() && !uid->is_uint64()) ||
                (uid->is_int64() && uid->as_int64()<=0))
                return std::unexpected(Status::auth_failed);
            const auto value = uid->is_int64() ? std::to_string(uid->as_int64()) : std::to_string(uid->as_uint64());
            if (value != account.uid) return std::unexpected(Status::access_denied);
            return Claims{"signed-key", "bingx-swap-read"};
        }
    }

    void register_private_rest(access::PrivateContracts& contracts) {
        for (const auto& row : signed_reads) {
            const bool demo = std::string_view(row.id).starts_with("bingx.vst.");
            const std::string_view proof = demo ? "bingx.vst.account.uid" : "bingx.swap.account.uid";
            access::PrivateContract contract;
            contract.operation = row.id;
            contract.exchange = "bingx";
            contract.profile = demo ? "swap-account-vst" : "swap-account";
            contract.revision = revision;
            contract.auth = "bingx-rest-v1";
            contract.effect = Effect::read;
            contract.environment = demo ? Environment::demo : Environment::live;
            contract.path = row.path;
            contract.time_profile = demo ? "swap-vst" : "swap-v2";
            contract.time_operation = demo ? "bingx.vst.market.time" : "bingx.swap.market.time";
            contract.max_sample_age = 20s;
            contract.max_uncertainty = 1s;
            contract.sign = sign;
            contract.binding = access::AccountProofRule{std::string(proof),"/openApi/account/v1/uid",
                row.id == proof ? "signed-key" : "bingx-swap-read",prove_account};
            contracts.emplace(row.id,std::move(contract));
        }
    }
}
