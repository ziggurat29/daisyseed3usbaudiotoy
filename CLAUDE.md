# viewer — project conventions

## Conventions
- **Text**: UTF-8 everywhere.

## Line endings (LF, enforced)
All tracked text is **LF** in both the object store and the working tree.
`.gitattributes` owns the policy — do NOT rely on `core.autocrlf`.

- **Every generator/writer must emit `\n`.** (Python text mode defaults to
  `newline=None`, turning `\n` into `\r\n` on Windows — pass `newline="\n"`.)
- On this NTFS/MSYS setup a mass rewrite can leave **phantom ` M` entries** in
  `git status`. Trust the diff: `git diff --numstat` / `git diff --stat HEAD`
  show real content changes; if they report nothing, nothing changed.

## Python environment
- Python 3.12 virtual environment lives in a **sibling** directory `../venv`
  (i.e. `kooky013/venv`, alongside this repo — deliberately OUTSIDE the git repo).
- The venv is already on PATH. Invoke the interpreter as plain `python`
  (never a full/explicit path, and do not re-create or re-activate it).
