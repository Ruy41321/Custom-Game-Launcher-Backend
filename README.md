# Custom Game Launcher: the server

**The API, database and file server behind the
[Custom Game Launcher](https://github.com/Ruy41321/Custom-Game-Launcher-Frontend), an open-source, self-hosted game
launcher for indie developers. Made with C++20, Drogon, PostgreSQL and nginx, and started with one Docker command.**

Developers publish builds, players install them, and every update sends only the files that changed. The server is meant
to run on a small, cheap VPS that belongs to you.

![A developer and a player talk to the API, files come from the file server, and the operator uses a private console](Documentation/images/overview.svg)

## Try it

| I want to | Start here |
|---|---|
| **See what it serves** | [The launcher's README](https://github.com/Ruy41321/Custom-Game-Launcher-Frontend#readme), with screenshots and a tour |
| **Run it on my PC** | [Quick start](#quick-start): Docker and a few commands |
| **Put it on a server** | [DISTRIBUTING.md](https://github.com/Ruy41321/Custom-Game-Launcher-Frontend/blob/main/DISTRIBUTING.md): server, TLS, mail, signing key and releases, step by step |
| **Change the code** | [CONTRIBUTING.md](CONTRIBUTING.md): the layers, the build loop, the traps |

**Status:** complete and in use. Every feature listed here is implemented. The Compose stack has **no TLS** of its own: a
public server needs a reverse proxy in front, and the
[deployment checklist](Documentation/hardening-and-deployment.md#6-what-a-deployment-has-to-do-and-this-repository-does-not)
says what else.

## What it does

**For players and developers**

- **Accounts**: registration, email verification, password recovery, and the pages those emails lead to.
- **Catalog**: games, versions, categories, tags, featured games, developers' pages, a library and a devlog.
- **Builds**: resumable uploads and downloads, small updates, Windows, Linux and Android.
- **Media**: covers, screenshots and trailers.
- **Developer tokens**: let a script or an AI assistant publish, with only the permissions you choose.

**For whoever runs it**

- **Operator console**: users, roles, storage quotas, download numbers, launcher crashes and an audit trail.
- **Limits**: requests per address and per account, request sizes, and storage per user.
- **Launcher updates**: signed releases of the launcher itself, served to every copy.
- **Privacy**: users can erase their account, and what they published keeps working for others.

## The operator console

| | |
|---|---|
| ![The list of users with roles, quota, space used and status](Documentation/images/admin-users.jpg) | ![Downloads per day, with full and delta downloads and the most downloaded games](Documentation/images/admin-downloads.jpg) |

![The audit trail: who did what, when, and with which token](Documentation/images/admin-audit.jpg)

*The real console, filled with invented data.*

It is off by default. When enabled, it answers on a second port that Docker publishes only on the server's own
`127.0.0.1`, so you reach it through an SSH tunnel. See [Administration](#administration).

## Engineering highlights

**A file is stored once, whoever uploads it.** Files are saved under their SHA-256 hash. Before an upload the server says
which files it lacks, and only those travel. Each one is hashed again on arrival, and thrown away if it does not match.
An interrupted upload continues from the last byte received.
→ [builds-and-uploads.md](Documentation/builds-and-uploads.md)

![Publishing: describe the files, ask which are missing, send them, check the hash, close the build](Documentation/images/publish.svg)

**Any old version reaches the newest in one step.** An update is the difference between two lists of files, computed when
it is asked for, so nobody downloads the versions in between. The API only answers with a plan and signed links that
expire. nginx sends the files, and checks the links without asking the API.
→ [downloads-and-deltas.md](Documentation/downloads-and-deltas.md)

![The API plans a download and returns signed links, and the file server sends the bytes](Documentation/images/download.svg)

**A stolen session does not last.** Each refresh token works once. If an old one comes back, the server cannot tell a
thief from a mistake, so it closes the whole session. Passwords use Argon2id, and tokens are stored only as hashes.
→ [authentication.md](Documentation/authentication.md)

![A used refresh token that is presented again revokes the whole session](Documentation/images/sessions.svg)

**A token for a program can do less than its owner.** Every request checks the token's permissions, what its account may
do at that moment, who owns the game, and which games the token covers. Routes are closed to tokens unless someone listed
them, so a new route is not open by accident.
→ [developer-tokens.md](Documentation/developer-tokens.md)

![A developer token passes four checks on every request, and any refusal stops it](Documentation/images/developer-token.svg)

**Breaking into the server does not give control of the launchers.** Releases of the launcher are signed on the
maintainer's PC, with a key that never reaches the server. The server checks the signature before storing a release, and
each launcher checks it again before installing.
→ [launcher-releases.md](Documentation/launcher-releases.md)

![The private key stays on the maintainer's PC, the server and the launcher only verify](Documentation/images/releases.svg)

**Deleting is safe when files are shared.** Deleting a build removes its records, not its files, because other builds may
use the same ones. A timer later removes the files nothing uses, and gives the space back to whoever uploaded them.
→ [storage-lifecycle.md](Documentation/storage-lifecycle.md)

![Deleting a build leaves its files until a collector finds that nothing uses them](Documentation/images/storage.svg)

**An action and its audit entry cannot be separated.** The console writes both in the same SQL statement: either both
happen or neither does. The same idea protects quotas, where two uploads that end together cannot both take the last free
space.
→ [administration.md](Documentation/administration.md)

## Architecture

```mermaid
flowchart LR
    launcher[Launcher] -->|REST, /api/v1| controllers
    operator[Operator] -->|SSH tunnel| controllers
    launcher -->|signed links| nginx[File server<br/>nginx]
    subgraph api [API, C++20 and Drogon]
        controllers[Controllers<br/>HTTP only] --> services[Services<br/>rules and permissions]
        services --> domain[Domain<br/>no I/O]
        services --> repositories[Repositories<br/>the only SQL]
        services --> storage[Storage<br/>files by hash]
    end
    repositories --> db[(PostgreSQL)]
    storage --> files[(Volumes)]
    nginx -->|read only| files
```

Services receive interfaces, so their rules are tested without a database, a network or HTTP. More in
[architecture.md](Documentation/architecture.md).

| Technology | Used for |
|---|---|
| [C++20](CMakeLists.txt) and [Drogon](https://github.com/drogonframework/drogon) | API, with coroutines |
| [PostgreSQL 17](migrations/) | Data, with numbered SQL migrations applied at start |
| [nginx](docker/fileserver/) | Builds, media and launcher releases |
| libsodium, OpenSSL, jwt-cpp | Passwords and random tokens, signatures, access tokens |
| libcurl, spdlog | Email over SMTP, structured logs |
| [CMake](CMakePresets.json), [vcpkg](vcpkg.json), Docker Compose | Build, dependencies, deployment |
| [GoogleTest](tests/) | About 900 unit and integration tests |

## Quick start

You only need **Docker** with Compose v2. In development every setting has a default, so there is nothing to configure.

```bash
docker compose up --build -d
```

The first build compiles Drogon and takes a while. Then check that the server answers:

```bash
curl -s http://localhost:8080/api/v1/health
```

| Address | What it is |
|---|---|
| `http://localhost:8080` | The API, for the launcher |
| `http://localhost:8081` | The file server |
| `http://localhost:8025` | A mail catcher: every email the server sends lands here |

To use it, start [the launcher](https://github.com/Ruy41321/Custom-Game-Launcher-Frontend#quick-start) and register. In
development no email confirmation is asked. To publish games, give your account the `dev` role:

```bash
docker compose exec api /app/launcher-api --grant-role you@example.com dev
```

<details>
<summary>Other useful commands</summary>

```bash
# Require a confirmed address, as a real deployment does
REQUIRE_VERIFIED_EMAIL=true docker compose up -d api

# Apply the migrations by hand (they already run at start)
docker compose exec api /app/launcher-api --migrate

# Open a database shell
docker compose exec db psql -U launcher -d launcher

# Stop everything. Adding -v also deletes the database and every file
docker compose down
```

</details>

These commands also load `docker-compose.override.yml`, which is for development only: it opens the database port and
adds the mail catcher. On a real server name the file, `docker compose -f docker-compose.yml up -d`, and follow
[DISTRIBUTING.md](https://github.com/Ruy41321/Custom-Game-Launcher-Frontend/blob/main/DISTRIBUTING.md).

## Configuration

Settings come from a `.env` file next to `docker-compose.yml`. In development write only the lines you want to change. For
a real server start from a copy of [.env.example](.env.example), which explains every setting. The files in
[`config/`](config/) hold the defaults, one per environment, and no secrets. Outside development the server refuses to
start when a secret is missing or is still the example one.

| Variable | Purpose |
|---|---|
| `LAUNCHER_ENV` | `development`, `staging` or `production` |
| `DB_NAME`, `DB_USER`, `DB_PASSWORD` | Database |
| `JWT_SECRET` | Signs access tokens, at least 32 characters outside development |
| `FILE_SECURE_LINK_SECRET` | Signs download links, shared with the file server |
| `ADMIN_ENABLED` | Turns the operator console on |
| `LOG_LEVEL`, `LOG_JSON` | Logs |

Outside development, generate the two secrets with `openssl rand -hex 32`.

## Administration

Set `ADMIN_ENABLED=true` in `.env` and start the stack again. Make yourself an administrator on the server, then open the
tunnel from your PC:

```bash
# On the server
docker compose exec api /app/launcher-api --grant-role you@example.com admin

# On your PC
ssh -L 9090:127.0.0.1:9090 user@your-vps
```

Then open `http://localhost:9090/admin`. On your own PC no tunnel is needed.

## Tests

Everything runs in a container with the full toolchain and a real PostgreSQL:

```bash
docker compose --profile tools run --rm api-build ctest --test-dir build --output-on-failure
```

Add `-L unit` for the unit tests alone, which need no database. On Windows, [`scripts/test.ps1`](scripts/test.ps1) does
the same, and `scripts/test.ps1 -Format` checks the formatting. CI runs on `main`.

To build without Docker you need a C++20 compiler, CMake 3.22 or later, Ninja, and `VCPKG_ROOT` pointing at
[vcpkg](https://github.com/microsoft/vcpkg). On Windows use the `windows-msvc` preset.

```bash
cmake --preset linux-debug && cmake --build --preset linux-debug && ctest --preset linux-debug
```

## Where to look

| Folder | Contents |
|---|---|
| [`src/controllers/`](src/controllers/) | HTTP routes, under `/api/v1` |
| [`src/services/`](src/services/) | Rules and permissions |
| [`src/repositories/`](src/repositories/) | Data access, the only place with SQL |
| [`src/domain/`](src/domain/) | Entities and pure logic, with no dependencies |
| [`src/storage/`](src/storage/) | Files by hash, signed links |
| [`src/filters/`](src/filters/) | Authentication and rate limits |
| [`src/admin/`](src/admin/) | The operator console's page |
| [`migrations/`](migrations/) | Numbered SQL files, never changed once merged |
| [`tests/`](tests/) | Unit and integration tests |

| Document | What it explains |
|---|---|
| [architecture.md](Documentation/architecture.md) | Layers, errors, configuration, logs |
| [authentication.md](Documentation/authentication.md) | Passwords, sessions, email, account erasure |
| [developer-tokens.md](Documentation/developer-tokens.md) | Tokens for scripts and AI assistants |
| [catalog.md](Documentation/catalog.md) | Games, versions, visibility, library |
| [builds-and-uploads.md](Documentation/builds-and-uploads.md) | Uploads, stored files, manifests, quotas |
| [downloads-and-deltas.md](Documentation/downloads-and-deltas.md) | Download plans, signed links, integrity |
| [artwork-and-devlog.md](Documentation/artwork-and-devlog.md) | Covers, screenshots, devlog |
| [storage-lifecycle.md](Documentation/storage-lifecycle.md) | Deletion, unused files, quota refunds |
| [administration.md](Documentation/administration.md) | Console, roles, audit |
| [crash-reports.md](Documentation/crash-reports.md) | Crashes sent by launchers, and how they are grouped |
| [launcher-releases.md](Documentation/launcher-releases.md) | Signed releases of the launcher |
| [hardening-and-deployment.md](Documentation/hardening-and-deployment.md) | Limits, headers, what a deployment must add |

Conventions and the reasons behind technical decisions are in [CLAUDE.md](CLAUDE.md).

## Contributing

Start with [CONTRIBUTING.md](CONTRIBUTING.md). Work happens on `dev`, and the maintainer merges it into `main`. Every
feature comes with its tests, and the whole suite must pass before a push.

## Credits

- **Luigi Pennisi** ([GitHub](https://github.com/Ruy41321)): author.
- **Claude** (Anthropic's AI), used as a tool for code, tests, documentation and the images on this page.
- **[Drogon](https://github.com/drogonframework/drogon)**, the C++ web framework the API is built on.

## License

[MIT](LICENSE) © 2026 Luigi Pennisi.
