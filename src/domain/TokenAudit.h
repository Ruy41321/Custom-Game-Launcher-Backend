#pragma once

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "domain/Actor.h"
#include "domain/AuditEntry.h"

namespace launcher::domain {

/// The audit entry for a change made with a developer token, or nothing when a person made it
/// from a session. A person's own edits were never recorded and still are not; a program's are,
/// because its owner may have to find out afterwards which one did what.
inline std::optional<NewAuditEntry> tokenAudit(const Actor& actor,
                                               const char* action,
                                               const char* entityType,
                                               std::vector<AuditField> metadata = {}) {
    if (!actor.token.has_value()) {
        return std::nullopt;
    }
    NewAuditEntry entry;
    entry.actorUserId = actor.userId;
    entry.action = action;
    entry.entityType = entityType;
    entry.metadata = std::move(metadata);
    entry.metadata.emplace_back("tokenId", actor.token->id);
    entry.metadata.emplace_back("tokenName", actor.token->name);
    return entry;
}

} // namespace launcher::domain
