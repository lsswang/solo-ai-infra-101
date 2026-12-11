// approval.hpp - 装机舱单核准台(轻量关系库 = SQLite)
#pragma once
#include <string>
#include <cstdint>

namespace approval {

struct Snapshot {
    double weight_kg = 0;
    double limit_kg = 0;
    int    slots_total = 0;
    int    slots_used = 0;
    double margin_kg = 0;
    std::string flight_no;
};

struct Verdict {
    std::string code;        // APPROVED / OVERWEIGHT_DETAINED / DELAYED_NO_SLOT
    Snapshot snap;
};

class Station {
public:
    // path = ":memory:" 或磁盘文件
    explicit Station(const std::string& path);
    ~Station();

    // 上游去重后的航班货舱总重快照; version 为上游高水位序号.
    // 返回 true 表示已接受(版本更高), false 表示旧版本重放被拒收.
    bool load_upstream(const std::string& flight, double total_kg, uint64_t version);

    // 核准台自身掌管的配载限重阈值与集装器箱位余量.
    void set_limit(const std::string& flight, double max_weight_kg);
    void set_capacity(const std::string& flight, int slots_total);
    void set_slots_used(const std::string& flight, int slots_used);
    // 确保基础行存在(限重/箱位), 无则给默认.
    void ensure_flight(const std::string& flight, double default_limit, int default_slots);

    // 计算当前核准结论(不落档).
    Verdict evaluate(const std::string& flight);

    // 按当前结论签发舱单, 落档为只读; 返回 manifest_no.
    long issue_manifest(const std::string& flight);

    // 按单号回查历史舱单(始终返回签发时快照).
    bool lookup_manifest(long manifest_no, Snapshot* snap, std::string* verdict,
                         std::string* issued_at);

    // 只读性自检: 尝试篡改历史舱单, 期望失败. 返回 true 表示被成功拦截.
    bool tamper_blocked(long manifest_no, double new_weight, std::string* err);

    std::string last_error() const { return err_; }

private:
    struct Impl;
    Impl* p_;
    std::string err_;

    void exec(const std::string& sql);
};

const char* verdict_label(const std::string& code);

} // namespace approval
