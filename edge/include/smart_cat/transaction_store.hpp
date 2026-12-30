#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace smart_cat {

struct TransactionRecord {
    std::string transaction_id;
    std::string created_at;
    std::string status;
    std::string product_id;
    double confidence = 0.0;
    double weight_g = 0.0;
    double total_price = 0.0;
    std::string payload_json;
};

struct OutboxMessage {
    std::int64_t id = 0;
    std::string transaction_id;
    std::string topic;
    std::string payload_json;
    std::int64_t attempts = 0;
};

class TransactionStore {
public:
    explicit TransactionStore(std::string path);
    ~TransactionStore();

    TransactionStore(const TransactionStore&) = delete;
    TransactionStore& operator=(const TransactionStore&) = delete;

    void open();
    void close() noexcept;
    bool is_open() const noexcept;
    void initialize_schema();
    bool commit_transaction(const TransactionRecord& record, const std::string& topic);
    std::vector<OutboxMessage> pending_messages(std::size_t limit = 100);
    void mark_published(std::int64_t message_id);
    void mark_attempt_failed(std::int64_t message_id);
    std::size_t pending_count();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

using PublishCallback = std::function<bool(const OutboxMessage&)>;
std::size_t flush_outbox(TransactionStore& store, const PublishCallback& publish,
                         std::size_t max_messages = 100);

}  // namespace smart_cat
