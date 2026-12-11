// bench.cpp - 三路验收之三: 性能/内存压测
// 2 万件独立行李 + 逾 1 万条乱序重复报文; 单核 950ms 内; 峰值内存 < 128M.
#include "core.hpp"
#include "gen.hpp"
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <string>
#include <vector>
#include <sys/resource.h>

using namespace baggage;

static long peak_rss_kb() {
    struct rusage ru;
    getrusage(RUSAGE_SELF, &ru);
    return ru.ru_maxrss;   // Linux: KB
}

long peak_rss_kb();

int main(int argc, char** argv) {
    size_t distinct = 20000;
    if (argc > 1) distinct = (size_t)atol(argv[1]);

    gen::GenSpec spec;
    spec.distinct = distinct;
    spec.max_versions = 3;
    spec.flights = 40;
    spec.seed = 2026;
    spec.dup_ratio = 0.55;     // 约 1.1x 重复
    spec.inject_stale = true;

    std::map<std::string, BagRecord> truth;
    std::vector<BagRecord> arrival = gen::generate(spec, &truth);
    std::string stream = gen::encode_stream(arrival);
    // 释放生成阶段的临时, 仅保留流; 真值仅用于计数.
    std::vector<uint8_t> raw(stream.begin(), stream.end());

    size_t dup_reports = 0;
    // 重复投递(同码同序) + 迟到旧包 合计应逾 1 万条.
    (void)dup_reports;

    printf("== 压测规模 ==\n");
    printf("  独立行李 = %zu, 到达记录 = %zu, 流字节 = %zu\n",
           distinct, arrival.size(), stream.size());

    // 路线乙压测(逐字节状态机)
    auto b = run_pipeline_B(raw.data(), raw.size());
    printf("== 路线乙(B) ==\n");
    printf("  records_parsed=%llu accepted=%llu duplicate=%llu stale=%llu malformed=%llu\n",
           (unsigned long long)b.stats.records_parsed,
           (unsigned long long)b.stats.accepted,
           (unsigned long long)b.stats.duplicate,
           (unsigned long long)b.stats.stale,
           (unsigned long long)b.stats.malformed);
    printf("  parse=%.1f ms  dedup=%.1f ms  total(wall)=%.1f ms\n",
           b.timings.parse_ns / 1e6, b.timings.dedup_ns / 1e6, b.timings.total_ns / 1e6);

    // 路线甲压测(块切分 + 全局哈希)
    auto a = run_pipeline_A(raw.data(), raw.size());
    printf("== 路线甲(A) ==\n");
    printf("  records_parsed=%llu accepted=%llu duplicate=%llu stale=%llu malformed=%llu\n",
           (unsigned long long)a.stats.records_parsed,
           (unsigned long long)a.stats.accepted,
           (unsigned long long)a.stats.duplicate,
           (unsigned long long)a.stats.stale,
           (unsigned long long)a.stats.malformed);
    printf("  parse=%.1f ms  dedup=%.1f ms  total(wall)=%.1f ms\n",
           a.timings.parse_ns / 1e6, a.timings.dedup_ns / 1e6, a.timings.total_ns / 1e6);

    std::string dA = digest(a), dB = digest(b);
    size_t final_distinct = latest_map(b.ledger).size();
    printf("== 一致性 ==\n  digest A=%s  B=%s  %s\n",
           dA.c_str(), dB.c_str(), dA == dB ? "OK" : "MISMATCH");
    printf("  最终去重独立行李 = %zu (期望 %zu)\n", final_distinct, distinct);

    long rss = peak_rss_kb();
    printf("== 资源 ==\n  peak RSS = %.1f MB\n", rss / 1024.0);

    double total_b = b.timings.total_ns / 1e6;
    bool timed_ok = total_b < 950.0;
    bool mem_ok = (rss / 1024.0) < 128.0;
    bool dedup_ok = (dA == dB);
    bool dup_ok = b.stats.duplicate + b.stats.stale > 10000;
    bool count_ok = (final_distinct == distinct);
    printf("== 判定 ==\n  <950ms: %s   峰值<128M: %s   摘要一致: %s   重复+旧包>1万: %s   独立行李数正确: %s\n",
           timed_ok ? "PASS" : "FAIL", mem_ok ? "PASS" : "FAIL",
           dedup_ok ? "PASS" : "FAIL", dup_ok ? "PASS" : "FAIL",
           count_ok ? "PASS" : "FAIL");
    return (timed_ok && mem_ok && dedup_ok && dup_ok && count_ok) ? 0 : 1;
}
