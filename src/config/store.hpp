#pragma once

#include "config/config.hpp"

#include <functional>
#include <mutex>
#include <string>

namespace ttb
{
// CONFIG_DIR/bridge.json (the settings the platform saves and restores) and CONFIG_DIR/bridge-token
// (the per-bridge token, mode 0600, never exported). Writes are atomic (temp file, sync, rename).
class SettingsStore
{
public:
    SettingsStore(std::string dir, int channels);
    // Loads bridge.json (or defaults) and the token; creates a bridge id when there is none.
    // False with `error` on an unreadable or invalid file (exit 78).
    bool load(std::string* error);
    [[nodiscard]] BridgeSettings get() const;
    // Applies `change` and saves; false when saving failed.
    bool update(std::function<void(BridgeSettings&)> const& change, std::string* error = nullptr);
    // The same for a change that can be refused (web API): it counts only when `change` returned an
    // empty string (else the reason) and the file was saved. Otherwise nothing changes.
    bool tryUpdate(std::function<std::string(BridgeSettings&)> const& change, std::string* error);
    [[nodiscard]] std::string token() const;
    void setToken(std::string const& token);
    // A key set in the UI, kept in CONFIG_DIR/talktome-api-key (0600); env and file win over it.
    [[nodiscard]] std::string storedApiKey() const;
    bool setStoredApiKey(std::string const& key);
    [[nodiscard]] std::string const& dir() const { return dir_; }

private:
    bool save(BridgeSettings const& settings, std::string* error) const;

    std::string dir_;
    int channels_;
    std::mutex saveMu_; // held over an update and its save
    mutable std::mutex mu_;
    BridgeSettings settings_;
    std::string token_;
};

// Writes `text` to `path` through a temp file and rename; `mode` for the new file.
bool writeFileAtomic(std::string const& path, std::string const& text, unsigned mode, std::string* error);
} // namespace ttb
