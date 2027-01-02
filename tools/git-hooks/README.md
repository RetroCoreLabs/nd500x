# Git hooks

Tracked hooks for this repository. Git does not run hooks from a tracked
directory by default; enable them once per clone with:

    git config core.hooksPath tools/git-hooks

| Hook | What it does |
|---|---|
| `commit-msg` | Refuses a commit message that names an AI assistant, `Co-Authored-By` trailers included. |
