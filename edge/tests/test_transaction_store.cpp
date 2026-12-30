#include "smart_cat/transaction_store.hpp"
#include "smart_cat/mqtt_publisher.hpp"

#include <cassert>
#include <cstdio>
#include <string>

int main() {
    assert(smart_cat::mqtt_encode_remaining_length(0) == std::vector<std::uint8_t>({0}));
    assert(smart_cat::mqtt_encode_remaining_length(128) == std::vector<std::uint8_t>({0x80, 0x01}));
    const std::string path = "/tmp/smart_cat_transaction_store_test.db";
    std::remove(path.c_str());
    smart_cat::TransactionStore store(path);
    store.open();
    store.initialize_schema();
    smart_cat::TransactionRecord record;
    record.transaction_id = "tx-001";
    record.created_at = "2026-12-25T00:00:00Z";
    record.status = "accepted";
    record.product_id = "apple";
    record.confidence = 0.94;
    record.weight_g = 650.0;
    record.total_price = 12.87;
    record.payload_json = R"({"transaction_id":"tx-001","status":"accepted"})";
    assert(store.commit_transaction(record, "smart-cat/transactions"));
    assert(store.pending_count() == 1);
    assert(store.commit_transaction(record, "smart-cat/transactions"));
    assert(store.pending_count() == 1);

    auto messages = store.pending_messages();
    assert(messages.size() == 1 && messages.front().transaction_id == "tx-001");
    assert(smart_cat::flush_outbox(store, [](const smart_cat::OutboxMessage&) { return false; }) == 0);
    assert(store.pending_messages().front().attempts == 1);
    assert(smart_cat::flush_outbox(store, [](const smart_cat::OutboxMessage&) { return true; }) == 1);
    assert(store.pending_count() == 0);
    store.close();
    std::remove(path.c_str());
    return 0;
}
