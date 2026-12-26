#pragma once
#include "base.hpp"

namespace vtepilot {
inline constexpr string_view deepseek_api = "https://api.deepseek.com";

struct Service {
    string id, name, endpoint, model;
    int context = 16384, max_tokens = 0;
    string auth = "none", key;
    // Empty runtime keeps the launcher from the original configuration.
    string runtime, harness, box, image;

    bool operator==(const Service&) const = default;
};

string api_endpoint(string address);
void configure(Settings& s, bool interactive = false);

// The first row always represents the unmodified launch configuration.
// Saved services are scoped to that config and shared by both frontends.
class Services {
    Settings base;
    SettingsFile file{"services.json", "模型服务设置"};
    string scope;
    J original;

public:
    vector<Service> items;
    size_t active = 0;
    explicit Services(const Settings& current);
    Settings resolve(const Service& entry) const;
    Settings probe(Service entry) const;
    Service draft(size_t index) const;
    Service create(const string& preset) const;
    void save();
    void select(size_t index, Service entry);
};
} // namespace vtepilot
