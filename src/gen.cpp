// gen.cpp - 确定性行李键值流生成
#include "gen.hpp"
#include <random>
#include <algorithm>

namespace baggage {
namespace gen {

std::string escape_body(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        if (c == ',' || c == '=' || c == ';' || c == '\\') out.push_back('\\');
        out.push_back(c);
    }
    return out;
}

static std::string escape_key(const std::string& s) {
    // 键通常不含控制字符; 仍走同一转义器保持鲁棒.
    return escape_body(s);
}

std::string encode_record(const BagRecord& r) {
    std::string out;
    out += "barcode="; out += escape_key(r.barcode);
    out += ",seq=";    out += std::to_string(r.seq);
    out += ",flight="; out += escape_key(r.flight);
    out += ",weight="; out += escape_body(r.weight);
    out += ",note=";   out += escape_body(r.note);
    return out;
}

std::string encode_stream(const std::vector<BagRecord>& recs) {
    std::string out;
    for (const auto& r : recs) { out += encode_record(r); out.push_back(';'); }
    return out;
}

std::vector<std::string> fragment(const std::string& s, const std::vector<size_t>& cuts) {
    std::vector<std::string> parts;
    size_t pos = 0;
    for (size_t c : cuts) {
        if (pos >= s.size()) break;
        size_t n = std::min(c, s.size() - pos);
        parts.push_back(s.substr(pos, n));
        pos += n;
    }
    if (pos < s.size()) parts.push_back(s.substr(pos));
    if (parts.empty()) parts.push_back(std::string());
    return parts;
}

std::vector<std::string> drip(const std::string& s) {
    std::vector<std::string> parts;
    parts.reserve(s.size());
    for (char c : s) parts.emplace_back(1, c);
    return parts;
}

std::vector<BagRecord> generate(const GenSpec& spec,
                                std::map<std::string, BagRecord>* truth) {
    std::mt19937_64 rng(spec.seed);
    static const char* note_parts[] = {
        "易碎", "轻放", "向上", "勿压", "内含电池", "超规", "急件",
        "转机", "贵重", "冷藏", "含液体,限运", "需人工=复核", "标签;补打"
    };
    static const char* weight_forms[] = { "%.1f", "%.2f" };

    std::vector<BagRecord> base;
    base.reserve(spec.distinct);
    if (truth) truth->clear();

    std::uniform_int_distribution<size_t> udist(0, spec.distinct - 1);
    (void)udist;
    for (size_t i = 0; i < spec.distinct; ++i) {
        std::string barcode = "BC";
        // 条码: 字母数字, 避免控制字符.
        char buf[32];
        snprintf(buf, sizeof(buf), "%08zu", i);
        barcode += buf;
        std::string flight = "MU";
        snprintf(buf, sizeof(buf), "%04zu", (i * 7919) % spec.flights + 1);
        flight += "0";
        flight += buf;

        size_t nver = 1 + (rng() % spec.max_versions);
        BagRecord latest;
        for (size_t v = 0; v < nver; ++v) {
            BagRecord r;
            r.barcode = barcode;
            r.seq = 100 + v + (rng() % 3);       // 版本序号, 大体递增
            r.flight = flight;
            char wbuf[32];
            snprintf(wbuf, sizeof(wbuf), weight_forms[rng() % 2],
                     3.0 + (double)(rng() % 2500) / 100.0);
            r.weight = wbuf;
            // 备注: 1..3 个中文片段, 可能含需转义的控制字符.
            std::string note;
            size_t np = 1 + (rng() % 3);
            for (size_t k = 0; k < np; ++k) {
                if (k) note += "，";
                note += note_parts[rng() % (sizeof(note_parts)/sizeof(note_parts[0]))];
            }
            r.note = note;
            r.has_barcode = r.has_seq = r.has_flight = r.has_weight = r.has_note = true;
            r.seq = 100 + v;  // 严格递增, 保证 latest 是最大 seq
            base.push_back(r);
            if (v == nver - 1 || r.seq > latest.seq) latest = r;
        }
        // 保证 last 记录是最大 seq(上面已强制 r.seq=100+v, 单调).
        // 重新计算真值 = 该条码最大 seq 的记录.
        if (truth) (*truth)[barcode] = latest;
    }

    // 到达顺序: 先整体打乱, 再注入重复与迟到旧包.
    std::vector<BagRecord> arrival = base;
    std::shuffle(arrival.begin(), arrival.end(), rng);

    size_t ndup = (size_t)(arrival.size() * spec.dup_ratio);
    std::vector<BagRecord> extra;
    extra.reserve(ndup);
    for (size_t i = 0; i < ndup; ++i) {
        const BagRecord& src = base[rng() % base.size()];
        extra.push_back(src);   // 完全重复(同条码同 seq)
    }
    if (spec.inject_stale && base.size() > 4) {
        // 迟到旧包: 取每条码除最新外的旧版本, 再打乱插入, 制造"旧序号晚到".
        std::vector<BagRecord> old;
        for (const auto& b : base) if (b.seq > 100) old.push_back(b);
        for (size_t i = 0; i < old.size(); ++i) {
            BagRecord s = old[rng() % old.size()];
            // 将其 seq 再压低, 确保是"低于当前高水位"的旧包.
            s.seq = (s.seq > 101) ? s.seq - 1 : 100;
            extra.push_back(s);
        }
    }
    arrival.insert(arrival.end(), extra.begin(), extra.end());
    std::shuffle(arrival.begin(), arrival.end(), rng);
    return arrival;
}

} // namespace gen
} // namespace baggage
