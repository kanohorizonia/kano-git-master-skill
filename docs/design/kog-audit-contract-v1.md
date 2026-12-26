# KOG Audit Contract v1

KOG is an agent-first Git execution layer normally driven by KOA. Its audit
contract records what KOG can prove about one run without duplicating KOA's
dispatch, queue, approval, or policy authority.

The native `kano::git_audit` facade is the authoritative parser, validator, and
canonical serializer. It is a leaf of `kano_git_core`, so commit-plan,
converge, journal, provider, and read-only TUI consumers can share the same
types without private cross-module includes.

## Published contracts

| Contract | Discriminator | Published schema |
|---|---|---|
| Closed producer capability | `schemaName=kog.auditCapability`, `schemaVersion=1` | `assets/audit/schemas/kog.auditCapability.v1.schema.json` |
| One semantic action event | `schemaName=kog.auditEvent`, `schemaVersion=1` | `assets/audit/schemas/kog.auditEvent.v1.schema.json` |
| One terminal run receipt | `schemaName=kog.runReceipt`, `schemaVersion=1` | `assets/audit/schemas/kog.runReceipt.v1.schema.json` |
| Path-free verification result | `schemaName=kog.auditVerification`, `schemaVersion=1` | `assets/audit/schemas/kog.auditVerification.v1.schema.json` |
| Discovery-only run catalog | `schemaName=kog.auditRunCatalog`, `schemaVersion=1` | `assets/audit/schemas/kog.auditRunCatalog.v1.schema.json` |

The combined names `kog.auditEvent.v1` and `kog.runReceipt.v1` identify the
frozen v1 contracts. Name and numeric version are separate JSON fields so
version negotiation remains explicit.

## Run catalog

`catalog-v1` is a workspace-local discovery index beside the audit anchor. It
publishes immutable, hash-named generations and a single atomically replaced
`current.json` pointer. Catalog rows may report `pending`, `incomplete`, or
`final`, but they are not receipts and grant no verification authority. A
cursor binds the immutable generation hash, its typed filter fingerprint, and
an expiry; it never silently advances to a newer generation. Selection always
calls the separate pinned run reader with the catalog receipt hash as an
expected identity. Writers never enumerate audit roots; publication is rebuilt
from the prior generation plus one supplied row, and a catalog fault cannot
change the durable truth of a receipt.

### Catalog row and lifecycle contract

Each closed row has the run/parent/attempt identity, closed `inputKind` and
route pair, plan hash, source SHA-256 and source byte count (at most 4 MiB),
lifecycle state, nullable terminal outcome and receipt hash, bounded
repository-after-commit projections, a correlation-envelope SHA-256, observed
and nullable finish UTC times, and count-only redaction/truncation summaries.
Final rows additionally carry `repositoryIdentityHeadSha256`, the SHA-256 of
the complete sorted `(repositoryId, afterHeadSha)` receipt projection before
the catalog's 64-row repository cap. It is required for `final` and exactly
the empty string for `pending` and `incomplete`; it therefore binds both the
retained repository prefix and any omitted repository identities/heads.
`afterHeadSha` is a Git object ID: it is lowercase 40-hex for SHA-1
repositories or lowercase 64-hex for SHA-256 repositories. It is deliberately
not a SHA-256 digest of catalog content. All other fields whose names end in
`Sha256` are exactly lowercase 64-hex SHA-256 digests.
The `commit-plan` kind permits only the three plan routes;
`operation-descriptor` permits the four converge routes and `audit.lease.recover`. It also
contains an opaque confined audit-root selector: exactly `plan-` or
`operation-` followed by the lowercase 64-hex input-identity digest. This is
a leaf name, not a location, and its prefix must match `inputKind`. The reader
resolves it only below the trusted audit-anchor directory derived from the
query spec, then binds the resolved
trusted absolute root with `auditRootSha256`. A slash, backslash, `..`, or
selector/anchor digest mismatch fails closed. Rows never expose a repository
location, input location, command, argv, evidence body, raw correlation
identifier, diagnostic body, or another locator.

The non-Git audit-location fallback changes only the trusted anchor derived
from the selected spec. It does not introduce a fallback selector form:
`auditRootSelector` remains exactly the kind-bound `plan-` or `operation-`
leaf above, and a fallback path, absolute path, or relative path is never an
accepted selector.

`pending` means reservation was observed but no terminal publication is
claimed. `incomplete` means a bounded incomplete marker was observed; it has
no terminal outcome or receipt identity (both are explicitly `null`) but does
retain the non-null UTC time at which incomplete publication was observed.
`pending` alone has all three terminal fields explicitly `null`. `final` means a receipt publication was observed and
therefore requires non-null outcome, receipt SHA-256, and finalization time.
The row is a discoverability assertion only: it cannot verify anything by
itself. Selection requires both a trusted catalog-anchor spec and a caller-
supplied selected-run spec containing the actual source and frozen bytes. It
derives the trusted anchor, resolves the confined selector, checks workspace,
run/attempt, kind/route, plan, source hash/size, frozen-plan hash,
correlation, selector, and root binding, then pins the named run/attempt once
through the unchanged public reader. Any mismatch is a typed, data-less
binding failure. A missing, changed, or mismatched receipt fails closed and
never promotes the row to verified data.

The document, every row, and both summary objects are closed. A reader rejects
unknown fields, duplicate `(runId, attempt)` rows, a conflicting receipt or
identity binding, unsupported schema/version, malformed hashes/times, torn
pointers, missing generations, or nonregular/link-like catalog files. It
returns no partial rows or cursor for these failures.
Nested repository and summary objects are closed as well; duplicate logical
repository IDs within one row are invalid. UTC syntax is only the schema's
first gate: catalog UTC fields are exactly 20-byte whole-second
`YYYY-MM-DDTHH:MM:SSZ` values (fractional seconds are not admitted), and the
native validator checks real calendar values. Route, input kind,
and selector prefix are one closed matrix, so a `commit-plan` row must use a
`plan-<inputIdentitySha256>` selector and an `operation-descriptor` row an
`operation-<inputIdentitySha256>` selector.

### Query, cursor, and bounded recovery contract

Queries require positive caller caps for rows, serialized result bytes, and
deadline. A limit/deadline result is data-less: it returns neither rows nor a
cursor. Results are newest-first by `observedAtUtc`, then `runId`, then
positive `attempt`, all descending. The only admitted filters are typed
`state`, terminal `outcome`, logical `repositoryId`, correlation SHA-256,
run/plan identity, and half-open observation-time bounds. Filters neither
accept raw KOA values nor trigger audit-root discovery. Repository filtering
never treats a truncated repository preview as a complete membership set: if
the requested ID is absent from a row with omitted repositories, the query is
data-less with the typed `Unsupported` code rather than returning a false
negative.

An opaque cursor contains the catalog schema/version, immutable generation
name and digest, filter fingerprint, issued time, immutable expiry, and next
offset. The cursor's expiry is selected at issuance from a positive lifetime
no greater than the fixed ten-minute maximum, and is integrity-bound with its
generation/filter/offset; later-page requests ignore their supplied lifetime
and therefore cannot extend an unchanged cursor. The cursor is an opaque
pass-through token, not an authentication boundary: its SHA-256 `integrity`
field detects malformed or accidental mutation but does not stop a caller
that can deliberately recompute it. It is bound
to its original filter and generation: appended generations do not alter later
pages. Cursor parsing, field type/schema, filter binding, generation digest,
offset, and expiry are all fail-closed; an expired cursor is distinct from a
malformed cursor and returns no rows. Each admitted generation has the fixed
per-generation entry and byte bounds. Physical immutable-generation retention
and garbage collection are outside this v1 contract; bounded recovery may
consult only the named `current.json` and `previous.json` pointers.

Publication uses an exclusive writer lock, writes a new hash-named generation,
then atomically replaces only the small pointer. Repeated publication of the
same row is idempotent; a state/content/receipt conflict is rejected. A writer
may reconcile only the current generation plus its supplied row and a bounded
known-generation retention list. It must never scan the audit root or infer
legacy rows. Missing/corrupt/torn catalog state therefore remains unknown
until an explicitly bounded repair path can prove a replacement; it never
causes root enumeration.

Writer-lock contention is one-shot best effort: Reserve or Finalize never
waits for a catalog publisher. A contended lifecycle row may remain unindexed
until a later lifecycle publication reconciles it; the durable attempt receipt
remains the source of truth.

Cursor schema v2 adds the integrity-bound `expiresAtEpoch`; exact legacy v1
cursor shapes are rejected as `InvalidCursor` and callers restart pagination.

Publication has deterministic test seams at `before-generation`,
`before-pointer`, and `after-pointer`. A restart observes either the old
pointer or a fully hash-checked new pointer; it never treats an orphaned
generation as current. Repair may read only `current.json` and the single
retained `previous.json` pointer, with a bounded visit counter. It never lists
the catalog directory, audit-root directory, or workspace root.

## Identity and correlation

Every event and receipt carries the same:

- `runId`, required nullable `parentRunId`, and positive `attempt`;
- immutable `planId` and lowercase SHA-256 `planSha256`;
- strict UTC timing;
- explicit `correlation`.

`runId` and `attempt` are the canonical identities shared with KOA. They are
not duplicated inside the correlation envelope.

Correlation has two modes:

- `standalone`: every KOA-specific identifier is explicitly `null`;
- `koa`: product, item, work order, request, producer, and route IDs are
  required. Topic and agent IDs remain explicit nullable fields.

Correlation is provenance, never authorization. Policy and approval decisions
remain opaque hash-bound references.

Stable correlation, run, event, plan, artifact, policy, and approval IDs are
1..128 ASCII bytes. The first byte is alphanumeric; every remaining byte is
`[A-Za-z0-9._:@-]`. `..` is forbidden, as are secret-like prefixes.
The case-insensitive rejected prefixes are `sk-`, `ghp_`, `github_pat_`,
`glpat-`, `bearer`, and `akia`. MIME content types use separately bounded
printable ASCII. Human-facing branch names remain valid bounded Unicode.

## Events

An AuditEvent is one completed semantic KOG action. It contains:

- positive contiguous `sequence`, starting at one;
- bounded `phase` and `action` tokens such as `mutation` and `commit.apply`;
- one logical repository ID and typed before/after state;
- one typed outcome;
- bounded policy, approval, and artifact reference arrays.

`action` is semantic data. It must never contain argv, a shell command, or raw
console text.

Repository state distinguishes `clean`, `dirty`, and `unknown`; absent facts
are never interpreted as clean. Known worktree state requires a SHA-256 dirty
fingerprint. Head and branch are nullable for unborn or detached repositories.
Upstream head, ahead, and behind are either all present or all null.

## Terminal receipt

A RunReceipt is the single terminal truth source for a run. It binds:

- terminal outcome and enclosing start/finish timestamps;
- first/last sequence and exact event count;
- SHA-256 of the canonical JSONL event bytes;
- per-repository aggregate before/after state;
- bounded policy, approval, and artifact references.

A zero-event receipt is valid only for explicit crash-before-first-event
recovery with terminal outcome `unknown`. Missing terminal state is invalid.

When validating a receipt with its event stream, KOG rejects identity drift,
duplicate event IDs, gaps, duplicate or non-monotonic sequence, broken
repository transition chains, invented or omitted repositories, count/range
mismatch, events outside run time, evidence equivocation, and a successful
receipt containing any non-success event. Receipt policy, approval, and
artifact arrays are the exact canonical union of a non-empty event stream.

A zero-event crash receipt binds the SHA-256 of empty bytes and cannot claim a
repository transition.

## Outcome truth table

The only outcome authority is `status`:

| Status | Successful | Required `reasonCode` | Exit-code rule |
|---|---:|---:|---|
| `succeeded` | yes | no; must be `null` | `null` or `0` |
| `failed` | no | yes | `null` or non-zero |
| `partial` | no | yes | `null` or non-zero |
| `blocked` | no | yes | normally `null`; never `0` |
| `cancelled` | no | yes | normally `null`; never `0` |
| `timed-out` | no | yes | `null` or non-zero |
| `unknown` | no | yes | `null` or non-zero |

`succeeded` also requires `retryable=false`. There is no separate `ok`,
`success`, or `failed` boolean that can contradict the status.

## Evidence and redaction boundary

Artifacts contain only:

- opaque ID and semantic kind;
- SHA-256 and byte size;
- content type;
- redaction status: `not-required`, `redacted`, or `withheld`.

There are no artifact bodies, paths, commands, argv, environment, stdout,
stderr, secrets, or free-form error messages in v1. Hash and size identify the
persisted post-redaction bytes. A withheld artifact refers to the persisted
withholding tombstone, not to unretained sensitive bytes.

The schema bounds references, strings, repositories, events, and all JSON
integer fields. The native parser additionally caps one JSON document at
4 MiB and one JSONL stream at 64 MiB. Integers do not exceed JavaScript's
exact `2^53-1` range; `attempt` is further bounded to an unsigned 32-bit value.

## Canonical JSON and JSONL

Canonical serialization is:

- UTF-8 without BOM;
- compact JSON with lexicographically ordered object keys;
- no floats;
- every nullable contract field emitted explicitly as `null`;
- policy/approval references and artifacts sorted by ID;
- receipt repositories sorted by logical repository ID.

JSON serialization adds no newline. JSONL is exactly one canonical AuditEvent
per line with one LF after every record, including the last. CRLF, blank
records, multiline records, and a missing final LF are invalid.

## Compatibility boundary

Parsers reject an unknown schema name, version, enum, field, or
safety-driving value. Every v1 object, including the document root, is closed.
Producers that need additional data must publish a new schema version instead
of relying on a reader to silently discard unauthenticated metadata.

Raw or conflicting fields such as `command`, `argv`, `environment`, `stdout`,
`stderr`, `secret`, `body`, `payload`, `path`, `ok`, and `success` are outside
the closed contract. Incompatible changes require a new schema version; v1
includes no migration layer.

The schemas describe one JSON object. Stream framing, real-calendar timestamp
validation, cross-event ordering, and receipt/event reconciliation remain
native-validator responsibilities.

## Scope boundary

The core `kano::git_audit` facade defines and validates evidence objects; it
does not populate KOA context, execute Git, authorize approvals, or render the
TUI. KG-TSK-0125's command runtime does persist the current attempt's frozen
input, events, terminal receipt, and incomplete marker. Broader journal
retention, indexing, recovery, and lifecycle policy remain the KG-TSK-0126
slice. A timestamp, event, or receipt is evidence only when the validator
accepts the complete trace and the referenced hashes match persisted bytes.

## Closed producer capability

`kog audit capability --json` returns the closed, path-free capability object.
The v1 route/input matrix is exact:

| Route | Frozen input kind |
|---|---|
| `commit.plan` | `commit-plan` |
| `commit-push.plan` | `commit-plan` |
| `plan.apply` | `commit-plan` |
| `converge.repos` | `operation-descriptor` |
| `converge.branches.apply` | `operation-descriptor` |
| `converge.branches.recover` | `operation-descriptor` |
| `converge.branches.retire` | `operation-descriptor` |
| `audit.lease.recover` | `operation-descriptor` |

Every listed route reserves before its first mutation, retains one active
owner, appends ordered internal per-repository mutation events, and publishes
one terminal receipt. Nested plan execution borrows the active owner and may
add a hash-bound supplemental frozen-plan artifact; it never publishes a
nested receipt. A route/input mismatch is rejected before reservation.

Run `kog audit lease inspect --json` to review an existing v1 execution lease
in the common Git directory. Run `kog audit lease recover --confirm
--expected-metadata-sha256 <digest> --json` only after reviewing the orphan.
The descriptor freezes exactly `confirm` (boolean) and `expectedMetadataSha256`
(64 lowercase hex digits). The command requires affirmative confirmation.
Optional `--correlation-file` supplies provenance, and `--timeout-ms` bounds
the native lock wait to 0 through 30000 ms (default 0).

Recovery requires exclusive native ownership and matching canonical v1 bytes
for this repository. Only `held` or `release-prepared` records may be settled.
KOG flushes a reviewed `released` record containing the prior digest and the
recovery run identity. It holds the native lock through terminal publication.
A failed publication can leave the lease settled with incomplete evidence.
Reinspect before any further action. This route neither creates missing leases
nor grants permission to run Git mutations.

Each converge route freezes a closed, typed operation descriptor. Descriptor
options contain only bounded booleans, integer job counts, closed strategy
enums, required commit SHA-1 evidence, nullable SHA-256 selector digests, and
the correlation envelope. Raw remotes, URLs, filesystem paths, branches,
targets, commit messages, and review text are never persisted in the frozen
descriptor. Selector digests are evidence bindings, not reversible locators or
authority.

Mutation selectors are admitted before correlation-file loading, audit
reservation, workflow-state writes, or Git mutation. Branch selectors are
bounded, reject control, option-like, absolute, traversal, and Windows-path
shapes, and must round-trip through `git check-ref-format --branch`. Remote
selectors use a closed logical-name grammar of ASCII alphanumerics plus `.`,
`_`, and `-`; leading `-`, `.`/`..`, paths, URLs, controls, and overlong names
are rejected.

Legacy synthetic `kog commit -m` is not advertised as `commit.plan`.
`amend.plan` is also outside the closed set: an amend request carrying
`mode=koa` is rejected before provider bootstrap, staging, or Git mutation.
Provenance does not grant authority (`provenanceGrantsAuthority=false`).

`kog audit verify --plan-file P --run-id R --attempt N --json` resolves the
private evidence location from the plan identity and returns no locator path.
A successful closed result binds the exact frozen bytes and their SHA-256,
plan/event-stream hashes, `receiptSha256`, run/parent/attempt correlation,
terminal outcome, typed repository transitions, and hash-bound artifacts.
The currently admitted plan bytes must exactly match either the initial source
artifact or an explicitly frozen post-stamp source-state artifact; verification
does not normalize, reconstruct, or heuristically ignore changed fields. The
admitted plan ID must also equal the receipt plan ID.
Missing, malformed, contradictory, tampered, overflowed, or incomplete
evidence produces a closed failure result and non-zero exit.

`kog audit export --plan-file P --run-id R --attempt N --json` emits one
`kog.auditHandoff` v1 document to stdout. Optional `--max-bytes`, `--max-events`,
`--max-repositories`, and `--max-evidence-references` arguments set the outer
output limits. It invokes this same pinned reader exactly once; callers cannot
supply a projection or catalog row. The handoff includes bounded run/attempt/
receipt/correlation identity, source integrity hashes, repository HEAD
transitions, event previews, hashed event/evidence-reference identities,
redaction/withheld counts, exact total/reader-retained/handoff-retained/omitted
counts, and all reader/output generation limits. Reader-omitted and
handoff-omitted counts are reported separately and summed exactly. It excludes
repository branch text, raw/opaque event and evidence IDs, reason-code free
text, evidence bodies, and all filesystem paths. The result API's SHA-256 is
computed over the exact serialized stdout bytes.

There is deliberately no file-output option: the existing runtime has no shared
confined writer contract for a handoff destination, and stdout avoids inventing
a filesystem publication framework or exposing an arbitrary path surface.
Consumers that persist stdout own that destination policy. See
`assets/audit/schemas/kog.auditHandoff.v1.schema.json` for the closed Draft
2020-12 wire schema.

## Commit-plan correlation handoff

`kog plan new --correlation-file <closed-envelope.json>` snapshots explicit
standalone or KOA provenance in `meta.correlation`. KOA mode requires product,
item, work-order, request, run, producer, route, and a positive attempt; topic
and parent run are nullable. Standalone mode requires every identity field,
including topic and parent run, to be `null`. The envelope is a closed object:
unknown, missing, duplicate, wrongly typed, non-printable, overlong, or
contradictory fields are rejected before execution. A parent run cannot equal
its child run.

The correlation file reader is bounded to 64 KiB and accepts only a stable
regular file opened without following links; identity, size, and timestamps
must remain stable across the read. `plan prepare` and `plan verify` preserve
an existing envelope byte-for-semantic-value. A legacy plan with no
`meta.correlation` remains compatible: execution treats it as unbound
standalone and materializes the closed standalone envelope plus newly generated
run ID only in `frozen-plan.json`. It never injects that generated run into the
caller's source plan.

Correlation identifiers use the new 128-byte stable-ID grammar. This does not
narrow the existing v1 audit ABI: non-correlation opaque IDs in v1 events and
receipts retain their original 256-byte printable-ASCII contract.

Plan-backed execution snapshots and validates the exact source bytes, then
reserves this immutable attempt directory before creating the persistent plan
execution lock or performing any Git mutation. Once the lock is held, KOG
immediately performs a second bounded no-follow read and compares both the
SHA-256 and exact admitted bytes before any later action. Lock acquisition and
failure are recorded as audit events. Malformed correlation therefore creates
neither the execution-lock path nor plan/Git state. A stale shared agent plan
fails closed with a separate preparation instruction; audited execution never
refreshes or rewrites it. For a plan
inside a Git worktree, evidence is stored below the absolute Git directory so
the writer cannot perturb the worktree it is measuring:

`<git-dir>/kog/audit/plan-<sha256(canonicalPlanPath)>/run-<sha256(runId)>/attempt-<attempt>/`

For a non-Git workspace (including contract tests), the fallback is
`<plan>.audit/run-<sha256(runId)>/attempt-<attempt>/`.

This source-adjacent fallback remains the compatible physical evidence
location for a non-Git `sourcePath`. It is distinct from discovery metadata:
every catalog, regardless of the physical evidence location, is rooted at
`<workspace>/.kano/tmp/git/catalog-v1`, and its row selector is still only the
canonical kind plus input-identity hash (`plan-…` or `operation-…`), never a
physical-path fallback selector.

The directory contains `frozen-plan.json`, and every plan-driven safety or
mutation phase reads that snapshot. Source and frozen SHA-256 values are bound
separately because standalone run materialization can intentionally make their
bytes differ. The original plan path is used only for ownership-checked stage
stamps; compare-and-swap uses the captured source bytes (or the explicitly
owned updated source), never the derived frozen bytes. Failure cleanup changes
only a stamp still owned by the same run.

Schema-v3 source-plan stamping remains a mutable compatibility path. After the
exclusive audit attempt is reserved, the persistent execution lock serializes
cooperating KOG writers from admission recheck through Git mutation, source
stamp, and terminal verification. Windows additionally holds an exclusive
no-follow source handle while conditionally rewriting the plan. On POSIX,
source mutation and exact owned-stamp restoration require every plan writer to
cooperate with the advisory `flock`; bounded byte, identity, metadata, and path
checks fail closed when they observe drift, but do not claim a linearizable
compare-and-swap against a hostile writer that ignores that lock.

For a Git worktree, persistent plan locks live under the absolute common Git
metadata directory at `<git-common-dir>/kog/plan-execution-locks/`. They never
appear below the consumer worktree or affect raw dirty-state admission. Lock
files remain in place after unlock so concurrent processes cannot split
exclusion across old and newly created inodes. Non-Git execution retains the
workspace-local `.kano/tmp/git/plan-execution-locks/` fallback. Both locations
use the same anchored traversal: each directory component is opened without
following links before the next component or lock file is created.
The lock name is derived from the opened plan file identity (device/inode on
POSIX; volume/file index on Windows), not from caller-controlled path spelling,
so hard-link and case aliases converge on the same lock. POSIX creation and file
open remain anchored to directory handles, while Windows pins verified
non-reparse directory handles until the regular lock handle is open.

After admission and safety checks, each `commit-push.plan` attempt
conditionally clears any prior `meta.executed_at_utc` value and records
`plan.stamp.clear` before its first Git mutation. The exact cleared bytes become
the attempt-owned source state for later compare-and-swap and rollback. A
completion timestamp is published only after push succeeds. A clear that cannot
be audited is conditionally rolled back to the admitted bytes; after a
successful audited clear, any later failed attempt remains uncompleted instead
of reviving the prior timestamp.

The raw run ID is retained in every event and receipt but is never used as a
filesystem segment. KOA reservation is exclusive, so a repeated explicit
run/attempt cannot overwrite earlier evidence; a retry of the same KOA run must
carry the next explicit attempt. Each independent standalone execution creates
a fresh internal run ID, so two ordinary standalone invocations do not collide.
`events.jsonl` is append-only and contains observed reservation, safety, commit,
sync, post-sync, push, and plan-stamp actions as those actions actually run.
Each append is flushed to stable storage. `receipt.json` is written through an
exclusively reserved temporary handle, atomically published without replacement,
reopened and file-flushed, and directory-synced only after the event stream is
durable. Reservation first creates and flushes `publication-pending.json` and
syncs its attempt directory. Verification rejects the attempt while that
sentinel exists, including the interval where `receipt.json` is already visible.
After flushing the receipt, sentinel and attempt directory, KOG commits
publication by unlinking the sentinel
(`publicationCommitPoint=pending-unlink-after-required-flushes`). Failure
before unlink fails finalization and cannot be retried by destruction.
A failed directory sync after unlink yields `CommittedWithCleanupUncertainty`,
emits `audit-publication-cleanup-uncertain`, and leaves the catalog unpromoted.
This committed result must never trigger source rollback. If pending reappears
after restart, verification rejects the receipt until reconciliation
(`postCommitCleanup=typed-uncertainty-conservative-restart`). Every newly created audit
hierarchy directory entry also syncs its parent. On POSIX each directory sync
is required. On Windows, KOG first verifies a non-reparse directory handle,
then attempts a separate directory flush; only documented unsupported-directory-
flush errors are best effort, while file flushes remain required.

`receipt.json` alone is not sufficient terminal proof. A failure before
publication writes `incomplete.json`; a failure after the receipt became
visible but before its directory durability was proven writes an incomplete
marker with `receiptPublished=true` and
`reasonCode=receipt-durability-uncertain`. Verification checks the marker both
before and after reading evidence and fails closed whenever it is present.
Verification likewise checks the publication-pending sentinel before and after
the evidence reads. A
post-reservation execution exit therefore yields either a truthful terminal
receipt or explicit incomplete evidence.

Every phase record and the terminal receipt retain the frozen plan hash, KOA
identity chain, run/parent linkage, and attempt. Writer preflight or publication
failure is fail-closed. A failed execution never publishes a new completion
stamp; once its audited pre-mutation clear succeeds, the source plan remains
uncompleted. Correlation remains provenance only and never grants authority.

Git-reported path collections use NUL framing throughout scoped commit and
secret-gate discovery. Tabs and newlines in filenames remain data and cannot
become record separators.
