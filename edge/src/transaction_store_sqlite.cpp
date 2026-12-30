#include "smart_cat/transaction_store.hpp"

#include "sqlite3_minimal.h"

#include <stdexcept>
#include <string>
#include <utility>

namespace smart_cat {
namespace {

void check(int code, sqlite3* database, const char* operation) {
    if (code != SQLITE_OK) {
        const std::string reason = database == nullptr ? "unknown" : sqlite3_errmsg(database);
        throw std::runtime_error(std::string(operation) + ": " + reason);
    }
}

void exec(sqlite3* database, const char* sql) {
    char* error = nullptr;
    const int result = sqlite3_exec(database, sql, nullptr, nullptr, &error);
    if (result != SQLITE_OK) {
        const std::string reason = error == nullptr ? "unknown" : error;
        if (error != nullptr) sqlite3_free(error);
        throw std::runtime_error(std::string("SQLite exec failed: ") + reason);
    }
}

class Statement {
public:
    Statement(sqlite3* database, const char* sql) {
        const int result = sqlite3_prepare_v2(database, sql, -1, &statement_, nullptr);
        check(result, database, "sqlite3_prepare_v2");
    }
    ~Statement() { if (statement_ != nullptr) sqlite3_finalize(statement_); }
    sqlite3_stmt* get() const noexcept { return statement_; }
private:
    sqlite3_stmt* statement_ = nullptr;
};

void bind_text(sqlite3_stmt* statement, int index, const std::string& value) {
    check(sqlite3_bind_text(statement, index, value.c_str(), -1, SQLITE_TRANSIENT), nullptr, "sqlite3_bind_text");
}

}  // namespace

struct TransactionStore::Impl {
    explicit Impl(std::string value) : path(std::move(value)) {}
    std::string path;
    sqlite3* database = nullptr;
};

TransactionStore::TransactionStore(std::string path) : impl_(std::make_unique<Impl>(std::move(path))) {}
TransactionStore::~TransactionStore() { close(); }

void TransactionStore::open() {
    close();
    check(sqlite3_open_v2(impl_->path.c_str(), &impl_->database,
                          SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr),
          impl_->database, "sqlite3_open_v2");
    exec(impl_->database, "PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL;");
}

void TransactionStore::close() noexcept {
    if (impl_->database != nullptr) (void)sqlite3_close(impl_->database);
    impl_->database = nullptr;
}

bool TransactionStore::is_open() const noexcept { return impl_->database != nullptr; }

void TransactionStore::initialize_schema() {
    if (!is_open()) throw std::runtime_error("SQLite store is not open");
    exec(impl_->database,
         "CREATE TABLE IF NOT EXISTS transactions ("
         "transaction_id TEXT PRIMARY KEY, created_at TEXT NOT NULL, status TEXT NOT NULL,"
         "product_id TEXT NOT NULL, confidence REAL NOT NULL, weight_g REAL NOT NULL,"
         "total_price REAL NOT NULL, payload_json TEXT NOT NULL);"
         "CREATE TABLE IF NOT EXISTS outbox ("
         "id INTEGER PRIMARY KEY AUTOINCREMENT, transaction_id TEXT NOT NULL UNIQUE,"
         "topic TEXT NOT NULL, payload_json TEXT NOT NULL, attempts INTEGER NOT NULL DEFAULT 0,"
         "published_at TEXT);"
         "CREATE INDEX IF NOT EXISTS outbox_pending_idx ON outbox(published_at, id);");
}

bool TransactionStore::commit_transaction(const TransactionRecord& record, const std::string& topic) {
    if (!is_open()) throw std::runtime_error("SQLite store is not open");
    exec(impl_->database, "BEGIN IMMEDIATE;");
    try {
        Statement transaction(impl_->database,
            "INSERT OR IGNORE INTO transactions(transaction_id,created_at,status,product_id,confidence,weight_g,total_price,payload_json) VALUES(?,?,?,?,?,?,?,?);");
        bind_text(transaction.get(), 1, record.transaction_id);
        bind_text(transaction.get(), 2, record.created_at);
        bind_text(transaction.get(), 3, record.status);
        bind_text(transaction.get(), 4, record.product_id);
        check(sqlite3_bind_double(transaction.get(), 5, record.confidence), nullptr, "sqlite3_bind_double");
        check(sqlite3_bind_double(transaction.get(), 6, record.weight_g), nullptr, "sqlite3_bind_double");
        check(sqlite3_bind_double(transaction.get(), 7, record.total_price), nullptr, "sqlite3_bind_double");
        bind_text(transaction.get(), 8, record.payload_json);
        if (sqlite3_step(transaction.get()) != SQLITE_DONE) throw std::runtime_error("insert transaction failed");

        Statement message(impl_->database,
            "INSERT OR IGNORE INTO outbox(transaction_id,topic,payload_json) VALUES(?,?,?);");
        bind_text(message.get(), 1, record.transaction_id);
        bind_text(message.get(), 2, topic);
        bind_text(message.get(), 3, record.payload_json);
        if (sqlite3_step(message.get()) != SQLITE_DONE) throw std::runtime_error("insert outbox failed");
        exec(impl_->database, "COMMIT;");
        return true;
    } catch (...) {
        try { exec(impl_->database, "ROLLBACK;"); } catch (...) {}
        throw;
    }
}

std::vector<OutboxMessage> TransactionStore::pending_messages(std::size_t limit) {
    if (!is_open()) throw std::runtime_error("SQLite store is not open");
    Statement statement(impl_->database,
        "SELECT id,transaction_id,topic,payload_json,attempts FROM outbox WHERE published_at IS NULL ORDER BY id LIMIT ?;");
    check(sqlite3_bind_int64(statement.get(), 1, static_cast<long long>(limit)), nullptr, "sqlite3_bind_int64");
    std::vector<OutboxMessage> result;
    while (sqlite3_step(statement.get()) == SQLITE_ROW) {
        OutboxMessage message;
        message.id = static_cast<std::int64_t>(sqlite3_column_int64(statement.get(), 0));
        message.transaction_id = reinterpret_cast<const char*>(sqlite3_column_text(statement.get(), 1));
        message.topic = reinterpret_cast<const char*>(sqlite3_column_text(statement.get(), 2));
        message.payload_json = reinterpret_cast<const char*>(sqlite3_column_text(statement.get(), 3));
        message.attempts = static_cast<std::int64_t>(sqlite3_column_int64(statement.get(), 4));
        result.push_back(std::move(message));
    }
    return result;
}

void TransactionStore::mark_published(std::int64_t message_id) {
    Statement statement(impl_->database, "UPDATE outbox SET published_at=strftime('%Y-%m-%dT%H:%M:%fZ','now') WHERE id=?;");
    check(sqlite3_bind_int64(statement.get(), 1, message_id), nullptr, "sqlite3_bind_int64");
    if (sqlite3_step(statement.get()) != SQLITE_DONE) throw std::runtime_error("mark outbox published failed");
}

void TransactionStore::mark_attempt_failed(std::int64_t message_id) {
    Statement statement(impl_->database, "UPDATE outbox SET attempts=attempts+1 WHERE id=?;");
    check(sqlite3_bind_int64(statement.get(), 1, message_id), nullptr, "sqlite3_bind_int64");
    if (sqlite3_step(statement.get()) != SQLITE_DONE) throw std::runtime_error("mark outbox attempt failed");
}

std::size_t TransactionStore::pending_count() {
    if (!is_open()) throw std::runtime_error("SQLite store is not open");
    Statement statement(impl_->database, "SELECT COUNT(*) FROM outbox WHERE published_at IS NULL;");
    if (sqlite3_step(statement.get()) != SQLITE_ROW) throw std::runtime_error("count outbox failed");
    return static_cast<std::size_t>(sqlite3_column_int64(statement.get(), 0));
}

std::size_t flush_outbox(TransactionStore& store, const PublishCallback& publish, std::size_t max_messages) {
    std::size_t published = 0;
    for (const auto& message : store.pending_messages(max_messages)) {
        if (publish && publish(message)) {
            store.mark_published(message.id);
            ++published;
        } else {
            store.mark_attempt_failed(message.id);
        }
    }
    return published;
}

}  // namespace smart_cat
