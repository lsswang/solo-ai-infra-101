// test_core.cpp - 三路验收之一: 解析/去重严格等价 + 旧析构反例重演
#include "core.hpp"
#include "gen.hpp"
#include <cstdio>
#include <cstring>
#include <random>
#include <algorithm>
#include <string>
#include <vector>

using namespace baggage;

static int g_fail = 0;
static void check(bool ok, const std::string& msg) {
    if (!ok) { printf("  [FAIL] %s\n", msg.c_str()); ++g_fail; }
}

// 用给定分段喂入路线, 返回最终账本.
static std::vector<BagRecord> run_frag(int route, const std::vector<std::string>& frags) {
    std::vector<BagRecord> out;
    if (route == 0) {
        RouteAStream s;
        for (auto& f : frags) s.feed((const uint8_t*)f.data(), f.size());
        s.finish();
        out = s.ledger();
    } else {
        RouteBStream s;
        for (auto& f : frags) s.feed((const uint8_t*)f.data(), f.size());
        s.finish();
        out = s.ledger();
    }
    return out;
}

static bool ledger_equal(const std::vector<BagRecord>& a, const std::vector<BagRecord>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i].barcode != b[i].barcode || a[i].seq != b[i].seq ||
            a[i].flight != b[i].flight || a[i].weight != b[i].weight ||
            a[i].note != b[i].note) return false;
    }
    return true;
}

int main() {
    printf("== 路线甲/乙 解析与去重严格等价验收 ==\n");

    // 构造一个适中规模、带转义/中文/乱序/重复/迟到旧包的流.
    gen::GenSpec spec;
    spec.distinct = 400;
    spec.max_versions = 4;
    spec.flights = 6;
    spec.seed = 777;
    spec.dup_ratio = 0.6;
    spec.inject_stale = true;
    std::map<std::string, BagRecord> truth;
    std::vector<BagRecord> arrival = gen::generate(spec, &truth);

    std::string stream = gen::encode_stream(arrival);
    std::vector<uint8_t> raw(stream.begin(), stream.end());

    // 基准: 整段各自路线.
    auto a_whole = run_pipeline_A(raw.data(), raw.size());
    auto b_whole = run_pipeline_B(raw.data(), raw.size());
    std::string da = digest(a_whole);
    std::string db = digest(b_whole);
    printf("  stream=%zu bytes, records arrived=%zu, distinct truth=%zu\n",
           stream.size(), arrival.size(), truth.size());
    printf("  digest A=%s\n  digest B=%s\n", da.c_str(), db.c_str());
    check(da == db, "路线甲/乙摘要一致");
    check(a_whole.stats.stale > 0, "确有迟到旧包被拒收");
    check(a_whole.stats.duplicate > 0, "确有重复被折叠");

    // 严格对照真值: 每条码最新版本应等于 truth.
    auto lm = latest_map(a_whole.ledger);
    bool truth_ok = (lm.size() == truth.size());
    for (auto& kv : truth) {
        auto it = lm.find(kv.first);
        if (it == lm.end() || it->second.seq != kv.second.seq ||
            it->second.weight != kv.second.weight ||
            it->second.note != kv.second.note) { truth_ok = false; break; }
    }
    check(truth_ok, "最新版本与真值完全一致(重量/备注未回退)");

    // ---- 逐字节慢滴 ----
    auto drip_frags = gen::drip(stream);
    auto a_drip = run_frag(0, drip_frags);
    auto b_drip = run_frag(1, drip_frags);
    check(digest(a_drip) == da, "路线甲逐字节慢滴 == 整段");
    check(digest(b_drip) == db, "路线乙逐字节慢滴 == 整段");
    check(ledger_equal(a_drip, a_whole.ledger), "路线甲慢滴账本逐条一致");
    check(ledger_equal(b_drip, b_whole.ledger), "路线乙慢滴账本逐条一致");

    // ---- 300+ 任意切点劈分 ----
    {
        std::mt19937_64 rng(999);
        std::vector<size_t> cuts;
        size_t remaining = stream.size();
        while (remaining > 0) {
            size_t c = 1 + rng() % 40;      // 1..40 字节碎块
            cuts.push_back(c);
            if (c >= remaining) break;
            remaining -= c;
        }
        auto frags = gen::fragment(stream, cuts);
        printf("  fragment count=%zu (>=300 expected=%s)\n",
               frags.size(), frags.size() >= 300 ? "yes" : "NO");
        check(frags.size() >= 300, "切点数量 >= 300");
        auto a_f = run_frag(0, frags);
        auto b_f = run_frag(1, frags);
        check(digest(a_f) == da, "路线甲 300+切点 == 整段");
        check(digest(b_f) == db, "路线乙 300+切点 == 整段");
        check(ledger_equal(a_f, a_whole.ledger), "路线甲切点账本一致");
        check(ledger_equal(b_f, b_whole.ledger), "路线乙切点账本一致");
    }

    // ---- 空帧扰动: 在"真实"记录边界(未转义分号)后插入空帧/空字段 ----
    {
        std::string noisy;
        bool esc = false;
        unsigned r = 123;
        for (char c : stream) {
            noisy.push_back(c);
            if (esc) { esc = false; continue; }
            if (c == '\\') { esc = true; continue; }
            if (c == ';') {
                r = r * 1103515245u + 12345u;
                if ((r >> 16) % 3 == 0) noisy.push_back(';');
                if ((r >> 8) % 5 == 0) noisy += ",,=;";
            }
        }
        std::vector<uint8_t> nraw(noisy.begin(), noisy.end());
        auto a_n = run_pipeline_A(nraw.data(), nraw.size());
        auto b_n = run_pipeline_B(nraw.data(), nraw.size());
        check(digest(a_n) == da, "路线甲 空帧扰动后账本摘要不变");
        check(digest(b_n) == db, "路线乙 空帧扰动后账本摘要不变");
        check(ledger_equal(a_n.ledger, a_whole.ledger), "路线甲 空帧扰动账本一致");
    }

    // ---- 断连续传: 以记录边界切分, 续接时带重叠区段重放 ----
    {
        // 收集所有未转义 ';' 之后的位置(记录边界)
        std::vector<size_t> bounds;
        { bool esc = false;
          for (size_t i = 0; i < stream.size(); ++i) {
              char c = stream[i];
              if (esc) { esc = false; continue; }
              if (c == '\\') { esc = true; continue; }
              if (c == ';') bounds.push_back(i + 1);
          } }
        size_t bi = bounds.size() * 55 / 100;
        size_t rj = bounds.size() * 40 / 100;
        size_t cut1 = bounds[bi], resume = bounds[rj];
        std::string part1 = stream.substr(0, cut1);
        std::string part2 = stream.substr(resume);   // 从更早边界重叠重放
        for (int route = 0; route < 2; ++route) {
            std::vector<BagRecord> out;
            if (route == 0) {
                RouteAStream s;
                s.feed((const uint8_t*)part1.data(), part1.size());
                s.feed((const uint8_t*)part2.data(), part2.size());
                s.finish();
                out = s.ledger();
            } else {
                RouteBStream s;
                s.feed((const uint8_t*)part1.data(), part1.size());
                s.feed((const uint8_t*)part2.data(), part2.size());
                s.finish();
                out = s.ledger();
            }
            std::string d = digest(out);
            check(d == (route == 0 ? da : db), "重叠续传后摘要收敛一致");
            check(ledger_equal(out, (route == 0 ? a_whole.ledger : b_whole.ledger)),
                  "重叠续传后账本逐条一致");
        }
    }

    // ---- 旧析构反例重演(无转义硬切 + 盲目覆盖) ----
    {
        // 取一条含转义控制字符的备注, 旧工具按 ',' 和 ';' 硬切会劈碎.
        BagRecord r;
        r.barcode = "BCLEGACY1"; r.seq = 5; r.flight = "MU0101";
        r.weight = "12.5"; r.note = "易碎,轻放=勿压;向上";
        BagRecord r2 = r; r2.seq = 7; r2.weight = "13.9";  // 复称更重(更新)
        BagRecord r3 = r; r3.seq = 3; r3.weight = "9.0";   // 迟到旧称重
        std::string s = gen::encode_stream({r2, r});
        s += gen::encode_stream({r3});   // 旧包最后到达
        std::vector<uint8_t> raw2(s.begin(), s.end());
        auto good = run_pipeline_A(raw2.data(), raw2.size());
        auto lm2 = latest_map(good.ledger);
        check(lm2["BCLEGACY1"].seq == 7 && lm2["BCLEGACY1"].weight == "13.9",
              "新解析器: 最新复称13.9胜出, 旧称重9.0被拒");
        check(lm2["BCLEGACY1"].note == "易碎,轻放=勿压;向上",
              "新解析器: 转义备注完整还原");

        // 模拟旧工具: 直接按未转义控制字符硬切 + 后到覆盖.
        // 把整段拆成以 ';' 分记录, ',' 分字段, 不处理反斜杠.
        std::vector<std::string> hard_recs;
        {
            std::string cur;
            for (char c : s) { if (c == ';') { hard_recs.push_back(cur); cur.clear(); } else cur.push_back(c); }
            if (!cur.empty()) hard_recs.push_back(cur);
        }
        std::map<std::string, std::string> legacy_weight;  // 后到覆盖
        bool note_shattered = false;
        bool legacy_ignored_seq = false;
        for (auto& rec : hard_recs) {
            std::string bc, w, note; long seq = -1;
            std::vector<std::string> fields;
            std::string f;
            for (char c : rec) { if (c == ',') { fields.push_back(f); f.clear(); } else f.push_back(c); }
            fields.push_back(f);
            for (auto& kvp : fields) {
                auto eq = kvp.find('=');
                if (eq == std::string::npos) continue;
                std::string k = kvp.substr(0, eq), v = kvp.substr(eq + 1);
                if (k == "barcode") bc = v;
                else if (k == "seq") seq = atol(v.c_str());
                else if (k == "weight") w = v;
                else if (k == "note") note = v;
            }
            if (bc.empty()) continue;
            if (!note.empty() && note != "易碎,轻放=勿压;向上") note_shattered = true;
            // 旧工具盲区: seq 解析出来后根本不参与覆盖判定(后到即覆盖).
            if (seq >= 0) legacy_ignored_seq = true;
            if (!w.empty()) legacy_weight[bc] = w;
        }
        printf("  [旧工具] BCLEGACY1 最终重量=%s (期望13.9), 备注被劈碎=%s\n",
               legacy_weight["BCLEGACY1"].c_str(), note_shattered ? "是" : "否");
        check(legacy_ignored_seq, "旧工具复现: 虽解析出 seq 却完全忽略序号比对");
        check(legacy_weight["BCLEGACY1"] == "9.0",
              "旧工具复现: 旧称重9.0倒灌覆盖13.9(错误)");
        check(note_shattered, "旧工具复现: 转义备注被硬切劈成残片");
    }

    if (g_fail == 0) printf("== 全部通过 ==\n");
    else printf("== 失败 %d 项 ==\n", g_fail);
    return g_fail ? 1 : 0;
}
