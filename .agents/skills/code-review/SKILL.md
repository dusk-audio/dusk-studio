---
name: code-review
description: Review a Dusk Studio diff, branch, or pull request using the project's de-JUCE, native hosting, session restore, audio engine, and regression test checks.
---

# Dusk Studio code review

Use Codex to review the requested change. Apply the relevant checks in
[Reviewing changes](../../../CLAUDE.md#reviewing-changes) as you trace each
affected path. The Git section in the same file identifies which diff to
inspect for a commit, push or pull request.

Apply the De-JUCE check to every diff, whatever it touches. JUCE written under
another spelling (an alias, a typedef, `decltype` or `auto` in place of a JUCE
type, a JUCE object passed as `void*`, code moved where `tools/juce-gate.sh`
does not scan) is new JUCE even when the gate passes. A lowered allowlist count
or a claim that JUCE was replaced must match JUCE types and calls that were
really deleted. Report any mismatch as a finding.

When the private project tooling is installed, the local
`.claude/skills/code-review/SKILL.md` also records examples of past defects.
Verify each example against today's source and build configuration before
using it as a finding.
