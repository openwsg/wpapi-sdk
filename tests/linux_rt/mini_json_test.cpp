#include "sfwp/mini_json.hpp"
#include <cstdio>
#include <cstring>
#include <string>

#define CHECK(cond, msg) do { if (!(cond)) { std::fprintf(stderr, "FAIL: %s\n", msg); return 1; } } while (0)

int main() {
    using Json = sfwp::MiniJson;

    // 1. Valid JSON-RPC 2.0 request parse & typed extraction
    const char *reqStr = R"({"jsonrpc":"2.0","id":42,"method":"SetControllerValue","params":{"control_index":3,"new_value":-6.25,"flag":true,"label":"Bell \"1\"\n\u03a9"}})";
    auto req = Json::parse(reqStr, reqStr + std::strlen(reqStr), 8);
    CHECK(!req.is_discarded() && req.is_object(), "valid object parse");
    CHECK(req.at("jsonrpc") == "2.0", "jsonrpc version");
    CHECK(req.at("id").is_number_integer() && req.at("id").get<int64_t>() == 42, "int id");
    CHECK(req.at("method").get<std::string>() == "SetControllerValue", "method");
    const auto &params = req.at("params");
    CHECK(params.at("control_index").get<int64_t>() == 3, "control_index");
    CHECK(params.at("new_value").get<double>() == -6.25, "new_value");
    CHECK(params.at("flag").get<bool>() == true, "bool");
    CHECK(params.at("label").get<std::string>() == "Bell \"1\"\n\xce\xa9", "unicode+escapes");
    CHECK(params.value("missing_str", "Primary") == "Primary", "default string value");
    CHECK(params.value("missing_bool", false) == false, "default bool value");

    // 2. Roundtrip serialization
    Json resp = Json::object({{"jsonrpc", "2.0"}, {"method", "GetViewRect"}, {"result", Json::object()}});
    resp["id"] = "req-7";
    resp["result"]["view_rect"] = Json::object({{"top", 0}, {"left", 0}, {"bottom", 420}, {"right", 720}});
    resp["result"]["funcs"] = Json::array({"GetControlState", "GetAlgName"});
    resp["result"]["funcs"].push_back("GetUseWID");
    std::string dumped = resp.dump();
    auto reparsed = Json::parse(dumped.data(), dumped.data() + dumped.size(), 8);
    CHECK(!reparsed.is_discarded() && reparsed.at("id") == "req-7", "roundtrip id");
    CHECK(reparsed.at("result").at("view_rect").at("right").get<int64_t>() == 720, "roundtrip rect");
    CHECK(reparsed.at("result").at("funcs").size() == 3u, "roundtrip array");

    // 3. Negative cases: depth > 8, trailing garbage, embedded NUL, type mismatch exception
    const char *deep = "[[[[[[[[[1]]]]]]]]]";
    CHECK(Json::parse(deep, deep + std::strlen(deep), 8).is_discarded(), "depth limit");
    const char *trail = R"({"a":1} trailing)";
    CHECK(Json::parse(trail, trail + std::strlen(trail), 8).is_discarded(), "trailing garbage");
    const char nulBuf[] = {'{', '"', 'a', '"', ':', '1', '\0', '}'};
    CHECK(Json::parse(nulBuf, nulBuf + sizeof(nulBuf), 8).is_discarded(), "embedded NUL");

    bool threw = false;
    try { (void)params.at("flag").get<int64_t>(); } catch (const Json::exception &) { threw = true; }
    CHECK(threw, "type mismatch throws Json::exception");

    std::puts("PASS: mini_json_test");
    return 0;
}
