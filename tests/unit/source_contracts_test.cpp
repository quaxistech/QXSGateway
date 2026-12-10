#include "catalog/schema.hpp"
#include <filesystem>
#include <iostream>
#include <map>
#include <stdexcept>
#include <tuple>
#include <utility>

namespace {
namespace bj = boost::json;
using namespace quaxis::gateway::catalog;
using Key = std::tuple<std::string,std::string,std::string,std::size_t>;

void require(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}
std::string str(const bj::value& v) {
    const auto& s = v.as_string();
    return {s.data(),s.size()};
}
std::size_t size(const bj::value& v) {
    if (v.is_int64() && std::in_range<std::size_t>(v.as_int64()))
        return static_cast<std::size_t>(v.as_int64());
    if (v.is_uint64() && std::in_range<std::size_t>(v.as_uint64()))
        return static_cast<std::size_t>(v.as_uint64());
    throw std::runtime_error("invalid count");
}
bj::value read(const std::filesystem::path& path) {
    qxs::JsonLimits limits;
    limits.max_depth = 64;
    limits.max_nodes = 300000;
    auto result = qxs::load_json(path,limits);
    require(result.has_value(),"cannot read " + path.string());
    return std::move(*result);
}
}
int main(int argc, char** argv) {
    try {
        require(argc == 2,"expected source corpus directory");
        const std::filesystem::path root(argv[1]);
        const auto manifest = read(root / "manifest.json");
        const auto audit = read(root / "structural-audit.json");
        require(str(manifest.at("kind")) == "BITGET_SOURCE_CONTRACTS" &&
            !manifest.at("activated").as_bool(),"source corpus must not be executable");
        require(!audit.at("semantic_approval").as_bool() && audit.at("schema_errors").as_array().empty(),"invalid audit");
        std::map<Key,std::string> expected;
        for (const auto& entry : audit.at("examples").as_array()) {
            require(expected.emplace(Key{str(entry.at("group")),str(entry.at("id")),
                str(entry.at("case")),size(entry.at("example_index"))},str(entry.at("verdict"))).second,
                "duplicate audit key");
        }
        std::size_t operations=0,schemas=0,valid=0,invalid=0;
        std::set<std::pair<std::string,std::string>> seen;
        std::set<std::tuple<std::string,std::string,std::string>> unique_endpoints;
        std::size_t uta_records=0,classic_records=0,uta_valid=0,uta_invalid=0;
        for (const auto& group : manifest.at("groups").as_array()) {
            const auto name = str(group.at("group"));
            const auto file = str(group.at("file"));
            require(name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-") == std::string::npos &&
                !name.empty() && file == "groups/"+name+".json","invalid group filename");
            const auto records = read(root / file);
            require(records.as_array().size() == size(group.at("contracts")),"group count mismatch");
            for (const auto& record : records.as_array()) {
                const auto id = str(record.at("id"));
                require(str(record.at("group")) == name && seen.emplace(name,id).second &&
                    !record.at("executable").as_bool() && str(record.at("state")) == "SOURCE_EXTRACTED_NOT_REVIEWED",
                    "invalid source record");
                ++operations;
                const auto profile=str(record.at("profile"));
                const auto path=str(record.at("path"));
                const bool uta=profile=="uta-v3";
                require(uta || profile=="classic-v2","unknown source profile");
                if (uta) { ++uta_records; require(path.starts_with("/api/v3/"),"UTA path"); }
                else ++classic_records;
                unique_endpoints.emplace(profile,str(record.at("method")),path);
                for (const auto& c : record.at("structural_cases").as_array()) {
                    const auto cid = str(c.at("name"));
                    Documents docs;
                    docs.emplace("source.json",c.at("schema"));
                    auto compiled = Schemas::compile(std::move(docs));
                    require(compiled.has_value(),"schema compiler rejected: "+name+"/"+id+"/"+cid);
                    ++schemas;
                    std::size_t index = 0;
                    for (const auto& ex : c.at("examples").as_array()) {
                        const auto it = expected.find(Key{name,id,cid,index++});
                        require(it != expected.end(),"example without independent audit");
                        const auto verdict = compiled->validate("source.json",ex.at("value"));
                        // Независимая reference-проверка фиксирует также ошибки
                        // документации. Никакого преобразования invalid в valid.
                        if (it->second == "valid" && verdict == Verdict::valid) { ++valid; if (uta) ++uta_valid; }
                        else if (it->second == "invalid" && verdict == Verdict::invalid) { ++invalid; if (uta) ++uta_invalid; }
                        else throw std::runtime_error("verdict mismatch: "+name+"/"+id+"/"+cid+
                            " expected "+it->second+" actual "+std::to_string(static_cast<int>(verdict)));
                        expected.erase(it);
                    }
                }
            }
        }
        require(expected.empty(),"unmatched audit examples");
        // Неподвижный regression fixture — не результат текущего live discovery.
        require(operations == 676 && schemas == 1352 && valid == 685 && invalid == 63 &&
            uta_records == 342 && classic_records == 334 && unique_endpoints.size() == 672 &&
            uta_valid == 350 && uta_invalid == 36,
            "source snapshot regression counts changed");
        std::cout << "Source contracts: " << operations << "; schemas: " << schemas
                  << "; valid examples: " << valid << "; source contradictions: " << invalid
                  << "; UTA records: " << uta_records << "; UTA source contradictions: " << uta_invalid << '\n';
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
