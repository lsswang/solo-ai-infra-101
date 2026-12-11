// gen.hpp - 确定性行李键值流生成与分片工具
#pragma once
#include <string>
#include <vector>
#include <cstdint>
#include <cstddef>
#include "core.hpp"

namespace baggage {
namespace gen {

// 生成一条记录的转义编码文本(不含结尾 ';').
std::string encode_record(const BagRecord& r);

// 记录 -> 整段流(以分号连接, 末尾带分号).
std::string encode_stream(const std::vector<BagRecord>& recs);

// 把文本按"任意切点"切成若干块. cut 为每块长度序列(总和可小于全长, 余下为末块).
std::vector<std::string> fragment(const std::string& s, const std::vector<size_t>& cuts);

// 逐字节切片.
std::vector<std::string> drip(const std::string& s);

// 生成一个"逻辑正确"的记录集合: distinct 个条码, 每个条码 1..maxver 个版本,
// seq 单调递增; 然后按指定乱序度打乱到达顺序, 并注入 dup_factor 比例的重复投递.
struct GenSpec {
    size_t distinct = 20000;
    size_t max_versions = 3;     // 每条码版本数上限
    size_t flights = 12;
    uint32_t seed = 12345;
    double dup_ratio = 0.55;     // 重复投递比例(相对总记录数)
    bool inject_stale = true;    // 注入迟到旧包(低序号)
};
// 返回到达顺序的记录序列(含重复); 同时给出每条码应有的"最新版本"真值.
std::vector<BagRecord> generate(const GenSpec& spec,
                                std::map<std::string, BagRecord>* truth);

// 转义一个正文: 对 , = ; \ 加反斜杠.
std::string escape_body(const std::string& s);

} // namespace gen
} // namespace baggage
