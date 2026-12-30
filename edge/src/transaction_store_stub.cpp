#include "smart_cat/transaction_store.hpp"

#include <stdexcept>
#include <utility>

namespace smart_cat {

struct TransactionStore::Impl { explicit Impl(std::string value) : path(std::move(value)) {} std::string path; };
TransactionStore::TransactionStore(std::string path) : impl_(std::make_unique<Impl>(std::move(path))) {}
TransactionStore::~TransactionStore() = default;
void TransactionStore::open() { throw std::runtime_error("SQLite backend is disabled in this build"); }
void TransactionStore::close() noexcept {}
bool TransactionStore::is_open() const noexcept { return false; }
void TransactionStore::initialize_schema() { throw std::runtime_error("SQLite backend is disabled in this build"); }
bool TransactionStore::commit_transaction(const TransactionRecord&, const std::string&) { throw std::runtime_error("SQLite backend is disabled in this build"); }
std::vector<OutboxMessage> TransactionStore::pending_messages(std::size_t) { throw std::runtime_error("SQLite backend is disabled in this build"); }
void TransactionStore::mark_published(std::int64_t) { throw std::runtime_error("SQLite backend is disabled in this build"); }
void TransactionStore::mark_attempt_failed(std::int64_t) { throw std::runtime_error("SQLite backend is disabled in this build"); }
std::size_t TransactionStore::pending_count() { throw std::runtime_error("SQLite backend is disabled in this build"); }
std::size_t flush_outbox(TransactionStore&, const PublishCallback&, std::size_t) { throw std::runtime_error("SQLite backend is disabled in this build"); }

}  // namespace smart_cat
