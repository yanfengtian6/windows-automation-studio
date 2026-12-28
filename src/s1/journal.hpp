#pragma once

#include "local.hpp"

namespace s1 {

std::string utc();
int64_t processCreation(HANDLE process);

class Journal {
public:
    explicit Journal(std::wstring directory);
    void migrate(const std::wstring& root, const std::wstring& desktop);
    void recover();
    void persist(const Json& record);
    void archive(const Json& record);
    Json find(const std::string& id) const;
    const Json& isolation() const { return isolation_; }
    Json isolationStatus() const;
    bool quarantined() const;
    void hold(const Json& record);
    Json release(const Json& evidence);
    static void requireProductionIdle(const std::wstring& directory);

private:
    std::wstring taskPath(const std::string& id, bool archive) const;
    void storeIsolation(const Json& next);
    std::wstring directory_;
    s0::Handle writer_;
    Json isolation_;
};

} // namespace s1
