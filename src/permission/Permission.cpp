#include <semantoryta/permission/Permission.hpp>

#include <format>

namespace semantoryta {

namespace {

bool validWords(std::string_view s) noexcept {
    if (s.empty() || s.front() == '.' || s.back() == '.') {
        return false;
    }
    char prev = '.';
    for (const char c : s) {
        const bool word = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
        if (c == '.') {
            if (prev == '.') {
                return false;
            }
        } else if (!word) {
            return false;
        }
        prev = c;
    }
    return true;
}

} // namespace

bool isValidPermissionName(std::string_view name) noexcept {
    return name.size() <= 128 && validWords(name);
}

bool isValidPermissionRule(std::string_view rule) noexcept {
    if (rule == "*") {
        return true;
    }
    if (rule.size() > 2 && rule.ends_with(".*")) {
        return isValidPermissionName(rule.substr(0, rule.size() - 2));
    }
    return isValidPermissionName(rule);
}

bool permissionRuleMatches(std::string_view rule, std::string_view permission) noexcept {
    if (rule == "*") {
        return true;
    }
    if (rule.ends_with(".*")) {
        const std::string_view prefix = rule.substr(0, rule.size() - 1); // "world."
        return permission.starts_with(prefix) && permission.size() > prefix.size();
    }
    return rule == permission;
}

Result<> PermissionSet::allow(std::string_view rule) {
    if (!isValidPermissionRule(rule)) {
        return makeError(ErrorCode::InvalidArgument, std::format("invalid permission rule '{}'", rule));
    }
    m_allow.emplace_back(rule);
    return {};
}

Result<> PermissionSet::deny(std::string_view rule) {
    if (!isValidPermissionRule(rule)) {
        return makeError(ErrorCode::InvalidArgument, std::format("invalid permission rule '{}'", rule));
    }
    m_deny.emplace_back(rule);
    return {};
}

Result<PermissionSet> PermissionSet::fromRules(std::initializer_list<std::string_view> allowRules,
                                               std::initializer_list<std::string_view> denyRules) {
    PermissionSet p;
    for (std::string_view r : allowRules) {
        if (auto ok = p.allow(r); !ok) {
            return std::unexpected(ok.error());
        }
    }
    for (std::string_view r : denyRules) {
        if (auto ok = p.deny(r); !ok) {
            return std::unexpected(ok.error());
        }
    }
    return p;
}

PermissionSet PermissionSet::all() {
    PermissionSet p;
    p.m_allow.emplace_back("*");
    return p;
}

bool PermissionSet::allows(std::string_view permission) const noexcept {
    if (!isValidPermissionName(permission)) {
        return false;
    }
    for (const std::string& d : m_deny) {
        if (permissionRuleMatches(d, permission)) {
            return false;
        }
    }
    bool allowed = false;
    for (const std::string& a : m_allow) {
        if (permissionRuleMatches(a, permission)) {
            allowed = true;
            break;
        }
    }
    if (!allowed) {
        return false;
    }
    for (const PermissionSet& other : m_also) {
        if (!other.allows(permission)) {
            return false;
        }
    }
    return true;
}

Result<> PermissionSet::require(std::string_view permission, std::string_view who) const {
    if (allows(permission)) {
        return {};
    }
    return makeError(ErrorCode::PermissionDenied,
                     who.empty() ? std::format("permission '{}' is required", permission)
                                 : std::format("permission '{}' is required ({})", permission, who));
}

PermissionSet PermissionSet::intersect(const PermissionSet& other) const {
    PermissionSet r = *this;
    r.m_also.push_back(other);
    return r;
}

bool PermissionSet::isSubsetOf(const PermissionSet& other) const noexcept {
    // 이 집합의 허락 규칙 하나하나가 other 에서도 허락되는가. 와일드카드 규칙은 other 에 그것을 덮는 규칙이 있어야 한다.
    for (const std::string& a : m_allow) {
        bool covered = false;
        for (const std::string& b : other.m_allow) {
            if (b == "*" || b == a) {
                covered = true;
                break;
            }
            if (b.ends_with(".*") && a.starts_with(std::string_view(b).substr(0, b.size() - 1))) {
                covered = true;
                break;
            }
        }
        if (!covered) {
            return false;
        }
        // other 의 거부 규칙이 a 와 겹치면 (a 가 와일드카드면 보수적으로) 부분집합이 아니다 — 단, 이 집합도 같은 거부를
        // 가지면 괜찮다
        for (const std::string& d : other.m_deny) {
            const bool overlaps = permissionRuleMatches(d, a) || permissionRuleMatches(a, d) ||
                                  (a.ends_with(".*") && d.starts_with(std::string_view(a).substr(0, a.size() - 1)));
            if (!overlaps) {
                continue;
            }
            bool alsoDenied = false;
            for (const std::string& mine : m_deny) {
                if (mine == d || permissionRuleMatches(mine, d)) {
                    alsoDenied = true;
                    break;
                }
            }
            if (!alsoDenied) {
                return false;
            }
        }
    }
    return other.m_also.empty();
}

} // namespace semantoryta
