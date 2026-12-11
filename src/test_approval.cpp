// test_approval.cpp - 三路验收之二: 装机舱单核准台
#include "approval.hpp"
#include <cstdio>
#include <string>

using namespace approval;

static int g_fail = 0;
static void check(bool ok, const std::string& msg) {
    printf("  [%s] %s\n", ok ? "PASS" : "FAIL", msg.c_str());
    if (!ok) ++g_fail;
}

int main() {
    printf("== 装机舱单核准台验收 ==\n");

    // 用磁盘临时库, 便于验证历史只读与重开回查.
    std::string dbfile = "/workspace/out/approval_test.db";
    std::remove(dbfile.c_str());

    {
        Station st(dbfile);
        const std::string F = "MU5101";   // 目标出港航班
        st.ensure_flight(F, 20000.0, 30);
        st.set_limit(F, 18000.0);          // 配载限重
        st.set_capacity(F, 30);            // 集装器箱位总数
        st.set_slots_used(F, 5);           // 剩余充足

        // 1) 上游合规总重 -> 准予装机
        check(st.load_upstream(F, 15000.0, 100), "上游 v100 合规总重(15000)已接收");
        Verdict v1 = st.evaluate(F);
        check(v1.code == "APPROVED", "合规总重 -> 准予装机 (" +
              std::string(verdict_label(v1.code)) + ")");

        // 2) 上游最新快照(新登机行李)越界 -> 超重扣留
        check(st.load_upstream(F, 18500.0, 101), "上游 v101 新快照(18500)已接收");
        Verdict v2 = st.evaluate(F);
        check(v2.code == "OVERWEIGHT_DETAINED", "总重越界 -> 超重扣留");

        // 3) 旧版倒灌被拒: 用低版本重放合规旧值, 结果仍应超重
        check(!st.load_upstream(F, 15000.0, 99), "旧版 v99 重放被上游入口拒收");
        Verdict v3 = st.evaluate(F);
        check(v3.code == "OVERWEIGHT_DETAINED" && v3.snap.weight_kg == 18500.0,
              "误挂历史旧版重演被阻断(仍超重, 重量未倒灌)");

        // 4) 下游单改限重: 仅靠核准台调低限重, 在上游合规旧版下使航班受阻
        const std::string G = "MU5102";
        st.ensure_flight(G, 20000.0, 30);
        st.set_capacity(G, 30); st.set_slots_used(G, 3);
        st.set_limit(G, 18000.0);
        st.load_upstream(G, 16000.0, 10);          // 合规旧版
        check(st.evaluate(G).code == "APPROVED", "邻航G 初始合规 -> 准予");
        st.set_limit(G, 15500.0);                   // 气象压舱下调限重
        check(st.evaluate(G).code == "OVERWEIGHT_DETAINED",
              "仅下游调低限重 -> 受阻(超重扣留)");

        // 5) 下游耗尽集装位: 上游合规仍受阻
        const std::string H = "MU5103";
        st.ensure_flight(H, 20000.0, 30);
        st.set_limit(H, 18000.0);
        st.set_capacity(H, 10); st.set_slots_used(H, 10);   // 空位扣光
        st.load_upstream(H, 12000.0, 10);                   // 合规
        check(st.evaluate(H).code == "DELAYED_NO_SLOT",
              "集装位耗尽 -> 受阻/延后(箱位不足)");

        // 6) 邻近航班: 余量充足 + 集装位空闲 -> 正常放行
        const std::string K = "MU5104";
        st.ensure_flight(K, 20000.0, 30);
        st.set_limit(K, 18000.0);
        st.set_capacity(K, 30); st.set_slots_used(K, 4);
        st.load_upstream(K, 11000.0, 7);
        check(st.evaluate(K).code == "APPROVED", "邻航K 余量足+箱位空 -> 正常放行");

        // 7) 历史舱单: 签发时快照封存
        long m1 = st.issue_manifest(F);   // F 当前超重
        long m2 = st.issue_manifest(K);   // K 正常
        check(m1 > 0 && m2 > 0, "两份舱单已签发");

        Snapshot s1; std::string vd1, ts1;
        check(st.lookup_manifest(m1, &s1, &vd1, &ts1), "按单号回查 m1 成功");
        check(s1.weight_kg == 18500.0 && vd1 == "OVERWEIGHT_DETAINED",
              "m1 快照=18500 且结论=超重扣留");

        Snapshot s2; std::string vd2, ts2;
        check(st.lookup_manifest(m2, &s2, &vd2, &ts2), "按单号回查 m2 成功");
        check(s2.weight_kg == 11000.0 && vd2 == "APPROVED", "m2 快照=11000 且结论=准予");

        // 8) 签发后上游再来新版本, 历史快照不得改变
        st.load_upstream(F, 17000.0, 105);   // 更新且合规
        check(st.evaluate(F).code == "APPROVED", "F 更新后当前状态转为准予");
        Snapshot s1b; std::string vd1b, ts1b;
        st.lookup_manifest(m1, &s1b, &vd1b, &ts1b);
        check(s1b.weight_kg == 18500.0 && vd1b == "OVERWEIGHT_DETAINED",
              "签发后历史舱单 m1 仍封存 18500/超重(不受新版本影响)");

        // 9) 历史舱单只读: 篡改被拒
        std::string err;
        check(st.tamper_blocked(m1, 1.0, &err), "篡改历史舱单被触发器拦截: " + err);
        Snapshot s1c; std::string vd1c, ts1c;
        st.lookup_manifest(m1, &s1c, &vd1c, &ts1c);
        check(s1c.weight_kg == 18500.0, "篡改后回查重量仍为 18500(未被改写)");
    }

    // 10) 重开数据库后回查仍一致(持久化)
    {
        Station st(dbfile);
        Snapshot s; std::string vd, ts;
        check(st.lookup_manifest(1, &s, &vd, &ts) && s.weight_kg == 18500.0 &&
              vd == "OVERWEIGHT_DETAINED",
              "重开库后 m1 历史快照仍为 18500/超重");
    }

    printf("== %s ==\n", g_fail == 0 ? "全部通过" : "存在失败");
    return g_fail ? 1 : 0;
}
