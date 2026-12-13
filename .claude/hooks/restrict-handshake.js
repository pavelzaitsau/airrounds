#!/usr/bin/env node
// SPDX-License-Identifier: GPL-3.0-only
//
// PreToolUse guardrail for the critical handshake and active-deauthentication
// code, and the restricted document that describes it.
//
// These files hold the sensitive core of AirRounds.
// AGENTS.md and the restricted document
// require the author's explicit, per-session consent before an agent reads them.
// Prose in a Markdown file cannot stop a tool call, so this hook enforces the
// rule: any tool call that reads, edits, or searches these files returns
// permissionDecision "ask", and Claude Code prompts the author. Without an
// explicit allow, the access does not happen. Every other file in the project
// stays open.
//
// The hook reads the PreToolUse event as JSON on stdin and writes a PreToolUse
// decision as JSON on stdout. It covers Read, Edit, Write, NotebookEdit, Bash,
// Grep, Glob and Task, so a shell command (cat, less, sed, head), a file edit, a
// search tool and a subagent all pass through it.
//
// Limitation: the hook binds Claude Code, which runs project hooks. Other agents
// (Codex, Junie) do not run it; AGENTS.md carries the same rule in prose for them.

"use strict";

// Exact critical files, by repository-relative path. Kept explicit so the set is
// auditable and a file with no trigger term in its name is still covered.
const CRITICAL_FILES = [
  "firmware/active/deauth_frame.h",
  "firmware/active/deauth_tx.h",
  "firmware/active/active_eapol_mode.h",
  "firmware/active/airrounds_active/airrounds_active.ino",
  "tests/active/deauth_frame_test.cpp",
  "tests/active/active_eapol_mode_test.cpp",
  "tests/active/active_protocol_test.cpp",
  "tests/active/active_journal_test.cpp",
  "tests/mac/test_active_transmit.py",
  "firmware/esp32/session/eapol.h",
  "firmware/esp32/session/eapol_mode.h",
  "tests/fixtures/wpa_handshake.py",
  "tests/mac/test_eapol_crack_e2e.py",
  "docs/handshake-and-deauth.md",
];

// A path under a critical directory. The whole active transmit tree and the
// active test tree are off-limits, so a new file added there is covered too.
const CRITICAL_DIR = /(^|["'\/\s])(firmware\/active|tests\/active)\//i;

// A path or filename that carries a critical term. Covers the files above and any
// new sibling named for the same technique, e.g. docs/handshake-and-deauth.md,
// test_eapol_crack_e2e.py, deauth_tx.h, wpa_handshake.py, test_active_transmit.py.
const CRITICAL_NAME = /(deauth|eapol|pmkid|handshake|crack|active_transmit)/i;

// A search over any of these terms aggregates sensitive lines across files, which
// leaks the critical detail even when the query names no file. A search over
// these terms asks for consent too.
const SENSITIVE = /\b(deauth|eapol|pmkid|handshake|crack)/i;
// A shell search tool inside a Bash command.
const SEARCH_TOOL = /(^|[|;&\s])(grep|egrep|fgrep|rg|ag|ack|ugrep)\b|\bgit\s+grep\b/i;

const FILE_REASON =
  "CRITICAL FILE. This path holds the sensitive core of AirRounds. AGENTS.md " +
  "requires the author's explicit, per-session consent before an agent reads or " +
  "edits it. Allow this access only if you intend to grant that consent now; " +
  "otherwise deny it and work with the rest of the project.";

const SEARCH_REASON =
  "This search targets a term (deauth, eapol, pmkid, handshake or crack) tied to " +
  "the critical AirRounds code. A search over these terms can surface its " +
  "sensitive detail across files, so it needs the author's explicit, per-session " +
  "consent. Allow it only if you intend to grant that consent now; otherwise deny it.";

function emit(decision, reason) {
  process.stdout.write(
    JSON.stringify({
      hookSpecificOutput: {
        hookEventName: "PreToolUse",
        permissionDecision: decision,
        permissionDecisionReason: reason,
      },
    }) + "\n"
  );
  process.exit(0);
}

let raw = "";
process.stdin.setEncoding("utf8");
process.stdin.on("data", (chunk) => (raw += chunk));
process.stdin.on("end", () => {
  let event;
  try {
    event = JSON.parse(raw || "{}");
  } catch {
    // Unparseable event: do not interfere with the tool call.
    process.exit(0);
  }

  const tool = event.tool_name || "";
  const input = event.tool_input || {};
  // Scan every string field of the tool input, so the match holds whatever the
  // tool names its path or command argument.
  const haystack = JSON.stringify(input);

  // A critical file, by exact path, critical directory, or critical name.
  const namesCritical =
    CRITICAL_FILES.some((f) => haystack.includes(f)) ||
    CRITICAL_DIR.test(haystack) ||
    CRITICAL_NAME.test(haystack);
  if (namesCritical) {
    emit("ask", FILE_REASON);
  }

  // A search over the sensitive terms, whether a file is named or not.
  if (tool === "Grep" && SENSITIVE.test(haystack)) {
    emit("ask", SEARCH_REASON);
  }
  if (tool === "Bash") {
    const cmd = typeof input.command === "string" ? input.command : "";
    if (SEARCH_TOOL.test(cmd) && SENSITIVE.test(cmd)) {
      emit("ask", SEARCH_REASON);
    }
  }

  // Any other target: no opinion, the normal permission flow continues.
  process.exit(0);
});
