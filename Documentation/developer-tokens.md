# Developer tokens

A credential a publisher gives to a program: a script, or an AI assistant. A session is a password and
an access token that lasts minutes, which suits a person and is useless to a tool. A developer token
lasts for months, so it carries less than its account does.

Implemented in `src/domain/DeveloperToken.*`, `src/filters/{JwtAuthFilter,TokenRoutePolicy}.*`,
`src/services/DeveloperTokenService.*` and `PgDeveloperTokenRepository`, over migration `0012`. What
uses it is the launcher repository's
[developer-tools.md](../../Custom-Game-Launcher-Frontend/Documentation/developer-tools.md).

---

## Endpoints

| Method | Path | Auth | Purpose |
|---|---|---|---|
| GET | `/api/v1/me/developer-tokens` | session | The account's tokens, never their secrets |
| POST | `/api/v1/me/developer-tokens` | session + `game.publish` | Create one. The only answer that has `secret` |
| DELETE | `/api/v1/me/developer-tokens/{id}` | session | Revoke one |
| GET | `/api/v1/me/token` | developer token | What the calling token is and may do |

```json
{ "name": "Build script", "scopes": ["read", "builds.upload"],
  "allGames": false, "gameIds": ["…"], "expiresInDays": 90 }
```

90 days when absent, 366 at most, 20 active per account. A bad request is a 422. `/capabilities`
carries `developerTokens` with the scopes and these numbers, and a client offers nothing without it.

The secret is `gldev_` and 256 random bits. The prefix makes a leaked one recognisable to a person and
to a scanner. **Only its SHA-256 is stored**, with the first characters as a hint, so that the owner can
tell which file holds which token. It is sent as `Authorization: Bearer`.

## What a token may do

The intersection of four things, asked again on every request:

1. its **scopes**;
2. its account's **current** permissions, read from the database and not from a claim;
3. **ownership**, by the same rule a session gets;
4. its **games**, all or a list.

| Scope | Covers |
|---|---|
| `read` | Own games with drafts, versions, builds, quota |
| `profile` | Public description and picture |
| `games.create` | New games |
| `games.edit` | Title, texts, tags, category, date |
| `games.visibility` | Visibility, at creation included |
| `media`, `devlog` | Everything about them, deletion included |
| `builds.upload` | Draft versions and builds |
| `versions.publish` | Publish, withdraw, and change what is published, a replaced build included |
| `delete` | Builds, versions, games |

`admin.*` permissions are dropped from a token whoever its owner is, so an operator's token is a
publisher's.

### Two layers

**The filter refuses by default.** `TokenRoutePolicy` lists each route a token may use with the scopes
that open it. A route that is not listed answers 403 `token_not_accepted`, so a route added later is
closed until somebody decides. Not listed on purpose: featuring, the admin surface, the password, the
erasure, the library, downloads and the tokens themselves.

**The services ask again**, where the answer depends on the body or on the row:

| Case | Needs |
|---|---|
| Creating a version with `publish: true` | `versions.publish` too |
| Creating a game that is not a draft | `games.visibility` too |
| A PATCH of a game with details and visibility | both |
| Editing or adding a build to a published version | `versions.publish` too |
| A chunk of an upload session | the session's game among the token's |
| Deleting a build | `delete`, or `builds.upload` if it never finished |

A missing scope is a 403 `token_scope_missing` that names it. A game outside the token's list is a
**404**, as somebody else's draft is.

A game created by a token that is limited to some games joins its list, or it could not work on it. A
token whose only game is deleted is left with none, not with all: `all_games` is a column, not the
absence of rows.

## When it stops

| Event | Effect |
|---|---|
| It expires or is revoked | 401 |
| The password changes, by its owner or by an operator | every token revoked: whoever had the password could have made one |
| The account is disabled | every token revoked, and enabling it does not bring them back |
| The `dev` role is removed | refused from the next request |
| The account is erased | rows deleted |

Finished tokens stay in the list for 30 days, so that "why did it stop" has an answer, and are then
deleted by the sweep that deletes old sessions.

## Audit and limits

Creating and revoking are audited, and so is **every change made with a token**, with `tokenId` and
`tokenName`, in the statement that makes the change. A person's own edits still are not: the entry
exists so that an owner can find out which program did something.

A token draws on its **account's** rate limit and quota, so ten tokens are not ten allowances.
`last_used_at` is written at most once a minute.

## What the server cannot promise

It cannot tell whether a person agreed to a request. The confirmation in `gldev mcp` is a courtesy of
that program. The guarantee is the scopes: a token without `versions.publish` does not publish.

## Testing

`tests/integration/DeveloperTokenEndpointTest.cpp` and `tests/unit/DeveloperTokenTest.cpp`: every
scope missing, every closed route, another game, expired, revoked, a disabled account and a removed role.

## Related documents

- [authentication.md](authentication.md): sessions
- [catalog.md](catalog.md), [builds-and-uploads.md](builds-and-uploads.md): the routes themselves
