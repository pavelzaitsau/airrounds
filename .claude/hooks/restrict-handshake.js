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
// permissionDecision "deny", and Claude Code blocks the call outright. The
// author grants the explicit per-session consent by setting the environment
// variable AIRROUNDS_ALLOW_CRITICAL=1 for the session; the hook then steps aside
// and the normal permission flow runs. Every other file in the project stays
// open.
//
// The hook reads the PreToolUse event as JSON on stdin and writes a PreToolUse
// decision as JSON on stdout. It covers Read, Edit, Write, NotebookEdit, Bash,
// Grep, Glob, Agent, Task and the shell-exec MCP tools, so a shell command (cat,
// less, sed, head), a file edit, a search tool and a subagent all pass through
// it. The matcher in .claude/settings.json decides which tool names reach the
// hook; a tool name absent from that matcher never runs this hook, so keep the
// two in step.
//
// Limitation: the hook binds Claude Code, which runs project hooks. Other agents
// (Codex, Junie) do not run it; AGENTS.md carries the same rule in prose for them.
// A file-reading MCP tool that is neither a shell nor in the matcher (for
// example a remote drive connector) also bypasses it; the matcher lists the
// local-access tools an agent reaches these source files through.

"use strict";

// Explicit per-session consent. With this set, the author has granted the
// consent AGENTS.md requires, so the hook does not interfere.
const UNLOCK = process.env.AIRROUNDS_ALLOW_CRITICAL === "1";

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
  "docs/restricted-capture.md",
];

// A path under a critical directory. The whole active transmit tree and the
// active test tree are off-limits, so a new file added there is covered too.
const CRITICAL_DIR = /(^|["'\/\s])(firmware\/active|tests\/active)\//i;

// A path or filename that carries a critical term. Covers the files above and any
// new sibling named for the same technique, e.g. test_eapol_crack_e2e.py,
// deauth_tx.h, wpa_handshake.py, test_active_transmit.py.
const CRITICAL_NAME = /(deauth|eapol|pmkid|handshake|crack|active_transmit)/i;

// A search over any of these terms aggregates sensitive lines across files, which
// leaks the critical detail even when the query names no file. A search over
// these terms asks for consent too.
const SENSITIVE = /\b(deauth|eapol|pmkid|handshake|crack)/i;
// A shell search tool inside a shell command.
const SEARCH_TOOL = /(^|[|;&\s])(grep|egrep|fgrep|rg|ag|ack|ugrep)\b|\bgit\s+grep\b/i;
// Tools that run an arbitrary shell command, so `cat`/`grep` through them reads a
// critical file just as Bash does. Keep this in step with the settings matcher.
const SHELL_TOOLS = new Set([
  "Bash",
  "mcp__terminal__run_in_terminal",
  "mcp__MacOS-MCP__Shell",
]);

const FILE_REASON =
  "CRITICAL FILE. This path holds the sensitive core of AirRounds. AGENTS.md " +
  "requires the author's explicit, per-session consent before an agent reads or " +
  "edits it. The hook denies this access. To grant consent now, the author sets " +
  "AIRROUNDS_ALLOW_CRITICAL=1 for the session and retries; otherwise work with " +
  "the rest of the project.";

const SEARCH_REASON =
  "This search targets a term (deauth, eapol, pmkid, handshake or crack) tied to " +
  "the critical AirRounds code. A search over these terms can surface its " +
  "sensitive detail across files, so it needs the author's explicit, per-session " +
  "consent. The hook denies it. To grant consent now, the author sets " +
  "AIRROUNDS_ALLOW_CRITICAL=1 for the session and retries.";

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

// Deny the access, unless the author granted explicit per-session consent.
function gate(reason) {
  if (UNLOCK) process.exit(0);
  emit("deny", reason);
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
    gate(FILE_REASON);
  }

  // A search over the sensitive terms, whether a file is named or not.
  if (tool === "Grep" && SENSITIVE.test(haystack)) {
    gate(SEARCH_REASON);
  }
  if (SHELL_TOOLS.has(tool)) {
    const cmd = typeof input.command === "string" ? input.command : haystack;
    if (SEARCH_TOOL.test(cmd) && SENSITIVE.test(cmd)) {
      gate(SEARCH_REASON);
    }
  }

  // Any other target: no opinion, the normal permission flow continues.
  process.exit(0);
});
