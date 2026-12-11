// core.hpp - 转义键值流式解析与序号去重核心
//
// 数据流语法:
//   记录以 ';' 结束, 字段以 ',' 分隔, 键值以 '=' 区分.
//   反斜杠 '\' 保护正文中的控制字符(逗号/等号/分号/反斜杠).
//   键: barcode(条码)  seq(递增值机序号)  flight(航班号)
//       weight(称重)  note(中文特殊处置备注)
//
// 乱序/重复语义:
//   同一条码同一 seq 的重复上报折叠一次;
//   seq 低于当前高水位的迟到旧包直接拒收, 严禁重量/滑槽状态向旧版本回退.
#pragma once
#include <cstdint>
#include <cstddef>
#include <string>
#include <vector>
#include <map>
#include <unordered_map>
#include <functional>

namespace baggage {

struct BagRecord {
    std::string barcode;
    uint64_t    seq    = 0;
    std::string flight;
    std::string weight;   // 保留原始文本: 原文还原"别无二致"
    std::string note;     // 已解转义的中文备注
    bool has_barcode = false;
    bool has_seq     = false;
    bool has_flight  = false;
    bool has_weight  = false;
    bool has_note    = false;

    bool has_any() const {
        return has_barcode || has_seq || has_flight || has_weight || has_note;
    }
};

struct Watermark {
    bool     seen = false;
    uint64_t high = 0;   // 已接受的最大 seq(高水位)
};

struct DedupStats {
    uint64_t records_parsed = 0;  // 有效(含 barcode 与 seq)的记录数
    uint64_t accepted       = 0;  // 接受并落账的版本数(含更新)
    uint64_t duplicate      = 0;  // 同条码同序号被折叠
    uint64_t stale          = 0;  // 迟到低水位被拒收
    uint64_t malformed      = 0;  // 缺 barcode/seq 的记录
};

struct Timings {
    uint64_t parse_ns = 0;
    uint64_t dedup_ns = 0;
    uint64_t total_ns = 0;
};

struct PipelineResult {
    std::vector<BagRecord> ledger;   // 接受版本序列(含被更新取代的中间快照)
    DedupStats stats;
    Timings timings;
};

// ---------------- 流式解码器(两路线各自持久状态, 支持逐字节/任意切点/断连续传) ----------------

// 路线甲: 转义感知的块级记录切分 -> 全局哈希表高水位去重.
class RouteAStream {
public:
    RouteAStream();
    ~RouteAStream();
    void feed(const uint8_t* data, size_t len);
    void finish();
    const std::vector<BagRecord>& ledger() const;
    const DedupStats& stats() const;
    uint64_t parse_ns() const;
    uint64_t dedup_ns() const;
    std::string digest() const;
private:
    struct Impl;
    Impl* p_;
};

// 路线乙: 零整条拷贝的逐字节键值状态机 -> 按航班分桶去重.
class RouteBStream {
public:
    RouteBStream();
    ~RouteBStream();
    void feed(const uint8_t* data, size_t len);
    void finish();
    const std::vector<BagRecord>& ledger() const;
    const DedupStats& stats() const;
    uint64_t parse_ns() const;
    uint64_t dedup_ns() const;
    std::string digest() const;
private:
    struct Impl;
    Impl* p_;
};

// 一次性整段处理(用于性能压测, 析出解析/去重两段用时).
PipelineResult run_pipeline_A(const uint8_t* data, size_t len);
PipelineResult run_pipeline_B(const uint8_t* data, size_t len);

// 便捷整段解析(路线乙语义), 仅收集记录不去重.
void parse_stream(const uint8_t* data, size_t len,
                  const std::function<void(BagRecord&)>& on_record,
                  uint64_t* parse_ns = nullptr);

// 摘要与账本比对工具.
std::string digest(const std::vector<BagRecord>& ledger);
std::string digest(const PipelineResult& r);
std::map<std::string, BagRecord> latest_map(const std::vector<BagRecord>& ledger);

} // namespace baggage
