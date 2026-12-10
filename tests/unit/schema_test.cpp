#include "catalog/schema.hpp"
#include <boost/json.hpp>
#include <cstdlib>
#include <iostream>
#include <stdexcept>

namespace
{
    namespace cat=quaxis::gateway::catalog;
    namespace bj=boost::json;
    void check(bool ok,const char* label) { if (!ok) throw std::runtime_error(label); }
    cat::Schemas schema(std::string_view text) {
        cat::Documents docs;
        docs.emplace("test.json",bj::parse(text));
        auto s=cat::Schemas::compile(std::move(docs));
        check(s.has_value(),"compile failed"); return std::move(*s);
    }
    bool matches(const cat::Schemas& s,std::string_view text,cat::Verdict verdict) {
        return s.validate("test.json",bj::parse(text))==verdict;
    }
    void test() {
        using V=cat::Verdict;
        auto s=schema(R"({"$schema":"https://json-schema.org/draft/2020-12/schema","type":"object","properties":{"id":{"type":"string","minLength":2,"maxLength":2},"n":{"type":"integer","minimum":-1,"maximum":18446744073709551615},"kind":{"enum":["a","b"]},"nullable":{"type":["null","boolean"]}},"required":["id","n","kind"],"additionalProperties":false})");
        check(matches(s,R"({"id":"€x","n":18446744073709551615,"kind":"a","nullable":null})",V::valid),"uint64 and Unicode");
        check(matches(s,R"({"id":"xx","n":-2,"kind":"a"})",V::invalid),"minimum");
        check(matches(s,R"({"id":"xx","n":18446744073709551616,"kind":"a"})",V::indeterminate),"overflow must not round");
        check(matches(s,R"({"id":"xx","n":1.0,"kind":"a"})",V::indeterminate),"fractional lexical form not exact");
        check(matches(s,R"({"id":"x","n":0,"kind":"a"})",V::invalid),"string length");
        check(matches(s,R"({"id":"xx","n":0,"kind":"a","other":1})",V::invalid),"unknown property");
        check(matches(s,R"({"id":"xx","n":0})",V::invalid),"required property");
        check(matches(s,R"({"id":"xx","n":0,"kind":"c"})",V::invalid),"enum");
        check(matches(s,R"({"id":"xx","n":0,"kind":"a","nullable":0})",V::invalid),"type union");
        auto tuple=schema(R"({"type":"array","prefixItems":[{"type":"string"},{"type":"integer"}],"items":false,"minItems":2,"maxItems":2})");
        check(matches(tuple,R"(["a",1])",V::valid),"tuple");
        check(matches(tuple,R"([1,"a"])",V::invalid),"tuple positions");
        check(matches(tuple,R"(["a",1,2])",V::invalid),"tuple extra");
        auto variants=schema(R"({"oneOf":[{"type":"string"},{"type":"integer"},{"type":"integer","minimum":0}]})");
        check(matches(variants,"1",V::invalid),"oneOf ambiguity");
        check(matches(variants,"-1",V::valid),"oneOf unique");
        check(matches(variants,"1.0",V::indeterminate),"oneOf uncertainty");
        auto negated=schema(R"({"not":{"const":"00000"},"type":"string"})");
        check(matches(negated,R"("00000")",V::invalid),"not");
        check(matches(negated,R"("40017")",V::valid),"not success");
        auto extra=schema(R"({"type":"object","properties":{"x":{"type":"string"}},"additionalProperties":true})");
        check(matches(extra,R"({"x":"ok","unknown":99999999999999999999999})",V::valid),"unknown raw value not normalized");
        auto numeric=schema(R"({"type":"number"})");
        check(matches(numeric,"0.007",V::valid),"number type only; no arithmetic or reserialization");
        check(matches(numeric,R"("0.007")",V::invalid),"numeric string distinct");
        auto bound=schema(R"({"type":"integer","exclusiveMinimum":-1,"exclusiveMaximum":18446744073709551615})");
        check(matches(bound,"0",V::valid),"mixed signed bound");
        check(matches(bound,"18446744073709551615",V::invalid),"exclusive bound");
        cat::Documents refs;
        refs.emplace("test.json",bj::parse(R"({"$ref":"common.json","maxLength":3})"));
        refs.emplace("common.json",bj::parse(R"({"type":"string","minLength":2})"));
        auto compiled=cat::Schemas::compile(refs);
        check(compiled && matches(*compiled,R"("ab")",V::valid),"local ref");
        check(matches(*compiled,R"("abcd")",V::invalid),"ref sibling 2020-12");
        refs["common.json"]=bj::parse(R"({"$ref":"test.json"})");
        check(!cat::Schemas::compile(refs),"cycle");
        for (auto bad : {R"({"$ref":"https://example.com/a.json"})",R"({"$ref":"../common.json"})",
                R"({"$ref":"absent.json"})",R"({"pattern":".*"})",R"({"minimum":0.01})",
                R"({"$schema":"http://json-schema.org/draft-07/schema#"})",R"({"required":["a","a"]})",
                R"({"minItems":-1})",R"({"enum":[1,1]})",R"({"enum":[1.2]})",R"({"oneOf":[]})",
                R"({"properties":{"x":{"unsupported":1}}})"}) {
            cat::Documents invalid;
            invalid.emplace("test.json",bj::parse(bad));
            check(!cat::Schemas::compile(std::move(invalid)),"unsupported schema accepted");
        }
        // Повторяющиеся ветви и большая коллекция проверяют ограничение
        // работы, а не только глубину. Нельзя получить ложное valid.
        bj::array data;
        for (std::size_t i=0;i<100000;++i) data.emplace_back(1);
        auto costly=schema(R"({"type":"array","items":{"allOf":[{"type":"integer"},{"minimum":0},{"maximum":2}]}})");
        check(costly.validate("test.json",data)==V::resource_limit,"work bound");
    }
}
int main() {
    try { test(); std::cout << "Schema profile checks passed\n"; return EXIT_SUCCESS; }
    catch (const std::exception& e) { std::cerr << e.what() << '\n'; return EXIT_FAILURE; }
}
