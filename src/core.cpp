// core.cpp - 转义感知流式解析 + 序号去重(路线甲/乙)
#include "core.hpp"
#include <chrono>
#include <cstdio>
#include <algorithm>

namespace baggage {

namespace {
inline uint64_t now_ns() {
    using namespace std::chrono;
    return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
}

static uint64_t parse_u64(const std::string& s) {
    uint64_t v = 0;
    for (char ch : s) {
        if (ch < '0' || ch > '9') continue;
        v = v * 10 + (uint64_t)(ch - '0');
    }
    return v;
}

// 反斜杠解码: "\x" -> x; 末尾孤立反斜杠保留.
static std::string unescape(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '\\' && i + 1 < raw.size()) { out.push_back(raw[i + 1]); ++i; }
        else out.push_back(raw[i]);
    }
    return out;
}

// 把一对键值写入记录(两路线共享同一字段语义).
static void apply_kv(BagRecord& r, const std::string& key, std::string&& val) {
    if (key == "barcode")      { r.barcode = std::move(val); r.has_barcode = true; }
    else if (key == "seq")     { r.seq = parse_u64(val); r.has_seq = true; }
    else if (key == "flight")  { r.flight = std::move(val); r.has_flight = true; }
    else if (key == "weight")  { r.weight = std::move(val); r.has_weight = true; }
    else if (key == "note")    { r.note = std::move(val); r.has_note = true; }
}

// 去重推进: 先到先得 + 高水位拒回退. 返回是否接受.
static inline void dedup_apply(std::unordered_map<std::string, Watermark>& tbl,
                               BagRecord& r, std::vector<BagRecord>& ledger,
                               DedupStats& st) {
    if (!r.has_barcode || !r.has_seq) { st.malformed++; return; }
    st.records_parsed++;
    auto it = tbl.find(r.barcode);
    if (it == tbl.end()) {
        Watermark w; w.seen = true; w.high = r.seq;
        tbl.emplace(r.barcode, w);
        ledger.push_back(std::move(r));
        st.accepted++;
        return;
    }
    Watermark& w = it->second;
    if (r.seq > w.high)      { w.high = r.seq; ledger.push_back(std::move(r)); st.accepted++; }
    else if (r.seq == w.high) st.duplicate++;
    else                      st.stale++;
}
} // namespace

// =====================================================================
// 路线甲: 转义感知的块级记录切分 + 全局哈希表高水位去重
// 以 ';' 为界把输入切成记录块(转义感知), 再对块做键值解析.
// =====================================================================
struct RouteAStream::Impl {
    std::string block;          // 当前记录块的原始字节(含转义)
    bool in_escape = false;
    std::unordered_map<std::string, Watermark> table;  // 全局去重表
    std::vector<BagRecord> ledger;
    DedupStats stats;
    uint64_t parse_ns = 0, dedup_ns = 0;

    void feed(const uint8_t* data, size_t len) {
        size_t start = 0;
        for (size_t i = 0; i < len; ++i) {
            uint8_t c = data[i];
            if (in_escape) { in_escape = false; continue; } // 该字节受保护
            if (c == '\\') { in_escape = true; continue; }
            if (c == ';') {
                block.append((const char*)data + start, i - start);
                uint64_t t0 = now_ns();
                BagRecord rec;
                bool any = parse_block(block, rec);
                uint64_t t1 = now_ns();
                parse_ns += t1 - t0;
                if (any) { dedup_apply(table, rec, ledger, stats); }
                dedup_ns += now_ns() - t1;
                block.clear();
                start = i + 1;
            }
        }
        block.append((const char*)data + start, len - start);
    }

    void finish() {
        if (block.empty() && !in_escape) return;
        BagRecord rec;
        uint64_t t0 = now_ns();
        bool any = parse_block(block, rec);
        parse_ns += now_ns() - t0;
        if (any) { uint64_t t1 = now_ns(); dedup_apply(table, rec, ledger, stats); dedup_ns += now_ns() - t1; }
        block.clear();
    }

private:
    // 解析一个记录块: 未转义 ',' 分字段, 首个未转义 '=' 分键值.
    bool parse_block(const std::string& b, BagRecord& rec) {
        std::string field;
        size_t n = b.size();
        bool any = false;
        bool in_esc = false;
        size_t fis = 0;   // 字段起点
        auto flush = [&](size_t end) {
            field.assign(b, fis, end - fis);
            if (!field.empty()) {
                // 拆分首个未转义 '='
                std::string rawkey, rawval;
                bool esc = false, split = false;
                for (size_t k = 0; k < field.size(); ++k) {
                    char ch = field[k];
                    if (esc) { (split ? rawval : rawkey).push_back('\\'); (split?rawval:rawkey).push_back(ch); esc=false; continue; }
                    if (ch == '\\') { esc = true; continue; }
                    if (ch == '=' && !split) { split = true; continue; }
                    (split ? rawval : rawkey).push_back(ch);
                }
                if (esc) (split ? rawval : rawkey).push_back('\\');
                if (split) {
                    std::string key = unescape(rawkey);
                    std::string val = unescape(rawval);
                    apply_kv(rec, key, std::move(val));
                    any = true;
                }
            }
        };
        for (size_t i = 0; i < n; ++i) {
            char c = b[i];
            if (in_esc) { in_esc = false; continue; }
            if (c == '\\') { in_esc = true; continue; }
            if (c == ',') { flush(i); fis = i + 1; }
        }
        flush(n);
        return any || rec.has_any();
    }
};

RouteAStream::RouteAStream() : p_(new Impl()) {}
RouteAStream::~RouteAStream() { delete p_; }
void RouteAStream::feed(const uint8_t* d, size_t n) { p_->feed(d, n); }
void RouteAStream::finish() { p_->finish(); }
const std::vector<BagRecord>& RouteAStream::ledger() const { return p_->ledger; }
const DedupStats& RouteAStream::stats() const { return p_->stats; }
uint64_t RouteAStream::parse_ns() const { return p_->parse_ns; }
uint64_t RouteAStream::dedup_ns() const { return p_->dedup_ns; }

// =====================================================================
// 路线乙: 零整条拷贝的逐字节键值状态机 + 按航班分桶去重
// 边读边装字段, 不缓存整条记录; 去重状态按 flight 分桶, 便于载联回收.
// =====================================================================
struct RouteBStream::Impl {
    BagRecord cur;
    std::string key;
    std::string val;
    bool in_escape = false;
    bool have_key = false;
    bool dirty = false;

    std::unordered_map<std::string, std::unordered_map<std::string, Watermark>> buckets;
    std::vector<BagRecord> ledger;
    DedupStats stats;
    uint64_t parse_ns = 0, dedup_ns = 0;
    uint64_t seg_dedup = 0;   // 当前 feed 段内已计入 dedup_ns 的时长

    void reset() { cur = BagRecord{}; key.clear(); val.clear(); in_escape=false; have_key=false; dirty=false; }

    void feed(const uint8_t* data, size_t len) {
        uint64_t t0 = now_ns();
        for (size_t i = 0; i < len; ++i) {
            uint8_t c = data[i];
            if (in_escape) {
                (have_key ? val : key).push_back((char)c);
                in_escape = false; dirty = true; continue;
            }
            switch (c) {
                case '\\': in_escape = true; dirty = true; break;
                case '=':
                    if (!have_key) have_key = true;
                    else val.push_back('=');
                    dirty = true; break;
                case ',':
                    if (have_key) apply_kv(cur, key, std::move(val));
                    key.clear(); val.clear(); have_key = false; dirty = true; break;
                case ';':
                    if (have_key) apply_kv(cur, key, std::move(val));
                    key.clear(); val.clear(); have_key = false;
                    commit();
                    break;
                default:
                    (have_key ? val : key).push_back((char)c);
                    dirty = true; break;
            }
        }
        // parse_ns 为纯解析净耗时: 扣掉本段内联执行的去重时间(见 commit()).
        uint64_t dt = now_ns() - t0;
        parse_ns += (dt > seg_dedup ? dt - seg_dedup : 0);
        seg_dedup = 0;
    }

    void finish() {
        if (in_escape) { (have_key ? val : key).push_back('\\'); in_escape = false; dirty = true; }
        if (have_key) apply_kv(cur, key, std::move(val));
        key.clear(); val.clear(); have_key = false;
        if (dirty || cur.has_any()) commit();
    }

    void commit() {
        if (!(dirty || cur.has_any())) { reset(); return; }
        uint64_t t0 = now_ns();
        auto& tbl = buckets[cur.flight];
        dedup_apply(tbl, cur, ledger, stats);
        uint64_t dt = now_ns() - t0;
        dedup_ns += dt;
        seg_dedup += dt;   // 供 feed() 从 parse_ns 中扣除
        reset();
    }
};

RouteBStream::RouteBStream() : p_(new Impl()) {}
RouteBStream::~RouteBStream() { delete p_; }
void RouteBStream::feed(const uint8_t* d, size_t n) { p_->feed(d, n); }
void RouteBStream::finish() { p_->finish(); }
const std::vector<BagRecord>& RouteBStream::ledger() const { return p_->ledger; }
const DedupStats& RouteBStream::stats() const { return p_->stats; }
uint64_t RouteBStream::parse_ns() const { return p_->parse_ns; }
uint64_t RouteBStream::dedup_ns() const { return p_->dedup_ns; }

// ---------------- 摘要 ----------------

std::map<std::string, BagRecord> latest_map(const std::vector<BagRecord>& ledger) {
    std::map<std::string, BagRecord> m;
    for (const auto& b : ledger) {
        auto it = m.find(b.barcode);
        if (it == m.end() || b.seq >= it->second.seq) m[b.barcode] = b;
    }
    return m;
}

std::string digest(const std::vector<BagRecord>& ledger) {
    uint64_t h = 1469598103934665603ULL;
    auto fnv = [&](const std::string& s) {
        for (unsigned char c : s) { h ^= c; h *= 1099511628211ULL; }
    };
    auto num = [&](uint64_t v) {
        char buf[32]; int n = snprintf(buf, sizeof(buf), "%llu", (unsigned long long)v);
        for (int i = 0; i < n; ++i) { h ^= (unsigned char)buf[i]; h *= 1099511628211ULL; }
    };
    auto m = latest_map(ledger);
    for (const auto& kv : m) {
        const BagRecord& b = kv.second;
        fnv(b.barcode); num(b.seq); fnv(b.flight); fnv(b.weight); fnv(b.note);
    }
    char out[32];
    snprintf(out, sizeof(out), "%016llx", (unsigned long long)h);
    return std::string(out);
}

std::string digest(const PipelineResult& r) { return digest(r.ledger); }
std::string RouteAStream::digest() const { return baggage::digest(p_->ledger); }
std::string RouteBStream::digest() const { return baggage::digest(p_->ledger); }

// ---------------- 一次性压测入口 ----------------
PipelineResult run_pipeline_A(const uint8_t* data, size_t len) {
    PipelineResult res;
    uint64_t t0 = now_ns();
    RouteAStream s;
    s.feed(data, len);
    s.finish();
    uint64_t t1 = now_ns();
    res.ledger = s.ledger();
    res.stats = s.stats();
    res.timings.parse_ns = s.parse_ns();
    res.timings.dedup_ns = s.dedup_ns();
    res.timings.total_ns = t1 - t0;
    return res;
}

PipelineResult run_pipeline_B(const uint8_t* data, size_t len) {
    PipelineResult res;
    uint64_t t0 = now_ns();
    RouteBStream s;
    s.feed(data, len);
    s.finish();
    uint64_t t1 = now_ns();
    res.ledger = s.ledger();
    res.stats = s.stats();
    res.timings.parse_ns = s.parse_ns();
    res.timings.dedup_ns = s.dedup_ns();
    res.timings.total_ns = t1 - t0;
    return res;
}

void parse_stream(const uint8_t* data, size_t len,
                  const std::function<void(BagRecord&)>& on_record,
                  uint64_t* parse_ns) {
    BagRecord cur; std::string key, val; bool in_esc=false, have_key=false, dirty=false;
    uint64_t t0 = now_ns();
    auto commit = [&]() {
        if (dirty || cur.has_any()) on_record(cur);
        cur = BagRecord{}; key.clear(); val.clear(); have_key=false; dirty=false;
    };
    for (size_t i = 0; i < len; ++i) {
        uint8_t c = data[i];
        if (in_esc) { (have_key?val:key).push_back((char)c); in_esc=false; dirty=true; continue; }
        switch (c) {
            case '\\': in_esc=true; dirty=true; break;
            case '=': if(!have_key) have_key=true; else val.push_back('='); dirty=true; break;
            case ',': if(have_key) apply_kv(cur,key,std::move(val)); key.clear(); val.clear(); have_key=false; dirty=true; break;
            case ';': if(have_key) apply_kv(cur,key,std::move(val)); key.clear(); val.clear(); have_key=false; commit(); break;
            default: (have_key?val:key).push_back((char)c); dirty=true; break;
        }
    }
    if (in_esc) { (have_key?val:key).push_back('\\'); in_esc=false; dirty=true; }
    if (have_key) apply_kv(cur,key,std::move(val));
    key.clear(); val.clear(); have_key=false;
    if (dirty || cur.has_any()) on_record(cur);
    if (parse_ns) *parse_ns = now_ns() - t0;
}

} // namespace baggage
