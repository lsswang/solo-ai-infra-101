// approval.cpp - 装机舱单核准台实现(SQLite)
#include "approval.hpp"
#include <sqlite3.h>
#include <cstdio>
#include <cstring>
#include <ctime>

namespace approval {

const char* verdict_label(const std::string& code) {
    if (code == "APPROVED")            return "准予装机";
    if (code == "OVERWEIGHT_DETAINED") return "超重扣留";
    if (code == "DELAYED_NO_SLOT")     return "箱位不足/延后";
    return "未知";
}

struct Station::Impl {
    sqlite3* db = nullptr;
};

static void throw_sql(const std::string& what) {
    // 内部错误走 stderr; 对外用 last_error.
    fprintf(stderr, "[sqlite] %s\n", what.c_str());
}

Station::Station(const std::string& path) : p_(new Impl()) {
    int rc = sqlite3_open(path.c_str(), &p_->db);
    if (rc != SQLITE_OK) {
        err_ = std::string("open failed: ") + sqlite3_errmsg(p_->db);
        throw_sql(err_);
    }
    sqlite3_exec(p_->db, "PRAGMA journal_mode=WAL;", nullptr, nullptr, nullptr);
    // 上游航班货舱总重快照(带版本, 旧版拒绝倒灌)
    exec("CREATE TABLE IF NOT EXISTS upstream ("
         " flight TEXT PRIMARY KEY,"
         " total_kg REAL NOT NULL,"
         " version INTEGER NOT NULL);");
    // 核准台自身: 限重阈值与集装器箱位
    exec("CREATE TABLE IF NOT EXISTS flight_cfg ("
         " flight TEXT PRIMARY KEY,"
         " limit_kg REAL NOT NULL,"
         " slots_total INTEGER NOT NULL,"
         " slots_used INTEGER NOT NULL DEFAULT 0);");
    // 历史舱单(只读档案): 快照 + 结论 + 签发时间
    exec("CREATE TABLE IF NOT EXISTS manifests ("
         " manifest_no INTEGER PRIMARY KEY AUTOINCREMENT,"
         " flight TEXT NOT NULL,"
         " total_kg REAL NOT NULL,"
         " limit_kg REAL NOT NULL,"
         " slots_total INTEGER NOT NULL,"
         " slots_used INTEGER NOT NULL,"
         " verdict TEXT NOT NULL,"
         " issued_at TEXT NOT NULL);");
    // 锁死历史舱单: 任何 UPDATE / DELETE 一律拒绝.
    exec("CREATE TRIGGER IF NOT EXISTS manifests_no_update "
         "BEFORE UPDATE ON manifests BEGIN "
         " SELECT RAISE(ABORT, 'manifest is read-only'); END;");
    exec("CREATE TRIGGER IF NOT EXISTS manifests_no_delete "
         "BEFORE DELETE ON manifests BEGIN "
         " SELECT RAISE(ABORT, 'manifest is read-only'); END;");
}

Station::~Station() {
    if (p_->db) sqlite3_close(p_->db);
    delete p_;
}

void Station::exec(const std::string& sql) {
    char* e = nullptr;
    int rc = sqlite3_exec(p_->db, sql.c_str(), nullptr, nullptr, &e);
    if (rc != SQLITE_OK) {
        err_ = e ? e : "exec failed";
        throw_sql(err_);
        sqlite3_free(e);
    }
}

bool Station::load_upstream(const std::string& flight, double total_kg, uint64_t version) {
    // 只在 version >= 现有版本时接受; 让"旧版倒灌"被拒收.
    // (来包 version 严格小于已有版本 -> 拒绝.)
    sqlite3_stmt* st = nullptr;
    const char* q = "SELECT version FROM upstream WHERE flight=?1;";
    sqlite3_prepare_v2(p_->db, q, -1, &st, nullptr);
    sqlite3_bind_text(st, 1, flight.c_str(), -1, SQLITE_TRANSIENT);
    bool exists = false; uint64_t cur_ver = 0;
    if (sqlite3_step(st) == SQLITE_ROW) { exists = true; cur_ver = (uint64_t)sqlite3_column_int64(st, 0); }
    sqlite3_finalize(st);
    if (exists && version < cur_ver) return false;   // 旧版重放, 拒收

    const char* up =
        "INSERT INTO upstream(flight,total_kg,version) VALUES(?1,?2,?3) "
        "ON CONFLICT(flight) DO UPDATE SET total_kg=excluded.total_kg, version=excluded.version;";
    sqlite3_prepare_v2(p_->db, up, -1, &st, nullptr);
    sqlite3_bind_text(st, 1, flight.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_double(st, 2, total_kg);
    sqlite3_bind_int64(st, 3, (sqlite3_int64)version);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE) { err_ = sqlite3_errmsg(p_->db); return false; }
    return true;
}

void Station::ensure_flight(const std::string& flight, double default_limit, int default_slots) {
    sqlite3_stmt* st = nullptr;
    const char* q =
        "INSERT INTO flight_cfg(flight,limit_kg,slots_total,slots_used) VALUES(?1,?2,?3,0) "
        "ON CONFLICT(flight) DO NOTHING;";
    sqlite3_prepare_v2(p_->db, q, -1, &st, nullptr);
    sqlite3_bind_text(st, 1, flight.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_double(st, 2, default_limit);
    sqlite3_bind_int(st, 3, default_slots);
    sqlite3_step(st);
    sqlite3_finalize(st);
}

static void set_cfg_num(Station*, sqlite3* db, const std::string& flight,
                        const char* col, double v, bool is_int) {
    std::string sql = std::string("UPDATE flight_cfg SET ") + col + "=?1 WHERE flight=?2;";
    sqlite3_stmt* st = nullptr;
    sqlite3_prepare_v2(db, sql.c_str(), -1, &st, nullptr);
    if (is_int) sqlite3_bind_int(st, 1, (int)v);
    else        sqlite3_bind_double(st, 1, v);
    sqlite3_bind_text(st, 2, flight.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_step(st);
    sqlite3_finalize(st);
}

void Station::set_limit(const std::string& flight, double max_weight_kg) {
    set_cfg_num(this, p_->db, flight, "limit_kg", max_weight_kg, false);
}
void Station::set_capacity(const std::string& flight, int slots_total) {
    set_cfg_num(this, p_->db, flight, "slots_total", slots_total, true);
}
void Station::set_slots_used(const std::string& flight, int slots_used) {
    set_cfg_num(this, p_->db, flight, "slots_used", slots_used, true);
}

Verdict Station::evaluate(const std::string& flight) {
    Verdict v;
    v.snap.flight_no = flight;
    sqlite3_stmt* st = nullptr;
    // 上游总重(要求已存在)
    double total = 0; bool has_up = false;
    sqlite3_prepare_v2(p_->db, "SELECT total_kg,version FROM upstream WHERE flight=?1;", -1, &st, nullptr);
    sqlite3_bind_text(st, 1, flight.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(st) == SQLITE_ROW) { has_up = true; total = sqlite3_column_double(st, 0); }
    sqlite3_finalize(st);

    double limit = 0; int total_slots = 0, used = 0;
    sqlite3_prepare_v2(p_->db,
        "SELECT limit_kg,slots_total,slots_used FROM flight_cfg WHERE flight=?1;", -1, &st, nullptr);
    sqlite3_bind_text(st, 1, flight.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(st) == SQLITE_ROW) {
        limit = sqlite3_column_double(st, 0);
        total_slots = sqlite3_column_int(st, 1);
        used = sqlite3_column_int(st, 2);
    }
    sqlite3_finalize(st);

    v.snap.weight_kg = total;
    v.snap.limit_kg = limit;
    v.snap.slots_total = total_slots;
    v.snap.slots_used = used;
    v.snap.margin_kg = limit - total;

    if (!has_up) { v.code = "DELAYED_NO_SLOT"; return v; }
    if (total > limit) { v.code = "OVERWEIGHT_DETAINED"; return v; }
    if (used >= total_slots) { v.code = "DELAYED_NO_SLOT"; return v; }
    v.code = "APPROVED";
    return v;
}

long Station::issue_manifest(const std::string& flight) {
    Verdict v = evaluate(flight);
    // 签发时间
    char ts[32];
    std::time_t t = std::time(nullptr);
    std::strftime(ts, sizeof(ts), "%Y-%m-%dT%H:%M:%SZ", std::gmtime(&t));
    sqlite3_stmt* st = nullptr;
    const char* q =
        "INSERT INTO manifests(flight,total_kg,limit_kg,slots_total,slots_used,verdict,issued_at)"
        " VALUES(?1,?2,?3,?4,?5,?6,?7);";
    sqlite3_prepare_v2(p_->db, q, -1, &st, nullptr);
    sqlite3_bind_text(st, 1, flight.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_double(st, 2, v.snap.weight_kg);
    sqlite3_bind_double(st, 3, v.snap.limit_kg);
    sqlite3_bind_int(st, 4, v.snap.slots_total);
    sqlite3_bind_int(st, 5, v.snap.slots_used);
    sqlite3_bind_text(st, 6, v.code.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 7, ts, -1, SQLITE_TRANSIENT);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE) { err_ = sqlite3_errmsg(p_->db); return -1; }
    return (long)sqlite3_last_insert_rowid(p_->db);
}

bool Station::lookup_manifest(long no, Snapshot* snap, std::string* verdict,
                              std::string* issued_at) {
    sqlite3_stmt* st = nullptr;
    const char* q =
        "SELECT flight,total_kg,limit_kg,slots_total,slots_used,verdict,issued_at"
        " FROM manifests WHERE manifest_no=?1;";
    sqlite3_prepare_v2(p_->db, q, -1, &st, nullptr);
    sqlite3_bind_int64(st, 1, no);
    bool ok = false;
    if (sqlite3_step(st) == SQLITE_ROW) {
        ok = true;
        if (snap) {
            snap->flight_no = (const char*)sqlite3_column_text(st, 0);
            snap->weight_kg = sqlite3_column_double(st, 1);
            snap->limit_kg  = sqlite3_column_double(st, 2);
            snap->slots_total = sqlite3_column_int(st, 3);
            snap->slots_used  = sqlite3_column_int(st, 4);
            snap->margin_kg = snap->limit_kg - snap->weight_kg;
        }
        if (verdict) *verdict = (const char*)sqlite3_column_text(st, 5);
        if (issued_at) *issued_at = (const char*)sqlite3_column_text(st, 6);
    }
    sqlite3_finalize(st);
    return ok;
}

bool Station::tamper_blocked(long no, double new_weight, std::string* err) {
    sqlite3_stmt* st = nullptr;
    const char* q = "UPDATE manifests SET total_kg=?1 WHERE manifest_no=?2;";
    sqlite3_prepare_v2(p_->db, q, -1, &st, nullptr);
    sqlite3_bind_double(st, 1, new_weight);
    sqlite3_bind_int64(st, 2, no);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE) {
        if (err) *err = sqlite3_errmsg(p_->db);
        return true;  // 被拦截
    }
    return false;     // 未被拦截(不应发生)
}

} // namespace approval
