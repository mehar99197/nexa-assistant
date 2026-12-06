---
name: documents-and-research
description: "Creating polished documents, reports, resumes, proposals, presentations (slides), and spreadsheets with create_document or file tools, plus thorough codebase, file, and web research/exploration. Use whenever the user asks to draft/make a document or explore, research, compare, or analyze a topic or project."
---

# Documents & Deep Research

Produce complete, publication-ready artifacts and verified, well-structured findings — never placeholders, half-finished outlines, or unverified claims.

## Creating documents, slides, and spreadsheets

- Use **`create_document`** for rich office files instead of typing into LibreOffice/Word through the keyboard:
  - `kind: "document"` — supply full, structured Markdown in `content` (`#` / `##` / `###` headings, crisp paragraphs, `-` bullet lists, `1.` numbered lists, `**bold**`, `*italic*`).
  - `kind: "presentation"` — supply a complete `slides` array (`title` + concise `bullets` per slide; omit `bullets` on the title slide). Include cover slide, structured body slides (3–5 tight bullets each), and summary/next-steps slide.
  - `kind: "spreadsheet"` — supply `rows` with a clear header row, clean numeric values (numbers, not formatted currency strings where formulas calculate), and live A1 formulas (`"=SUM(B2:B10)"`, `"=AVERAGE(...)"`).
  - Match the requested `format` (`odf` default, or `docx`, `pptx`, `xlsx`, `pdf`, `odt`, `odp`, `ods`) and `folder` (defaults to the user's Documents folder).
- For Markdown/HTML/CSV/JSON/text deliverables, use **`write_file`** directly with UTF-8 content.
- **Fallback for conversions**: If `create_document` cannot export a requested format (e.g. LibreOffice not installed), generate clean Markdown/HTML/CSV/Python (`python-docx`, `openpyxl`, `reportlab`) via `run_command` if available, or fall back to `odf`/Markdown and tell the user clearly.
- **Verify before finishing**: Confirm the output file exists on disk and is non-empty, report its exact full path, and summarize what is inside.

## Exploring & researching (web, files, and codebases)

1. **Gather real evidence first**:
   - **Codebases / local folders**: inspect directory structure and search across files (`run_command` + `read_file`) before drawing conclusions. Read key files end-to-end when analyzing architecture or bugs.
   - **Web research**: use `browser_*` tools (`browser_navigate`, `browser_snapshot`, `browser_find`) to visit multiple authoritative sources, not just a single search snippet. Cross-check dates, versions, specs, and pricing.
   - **Multi-angle tasks**: when exploration spans distinct domains (e.g., web research + local code analysis), use `delegate_task` if helpful to keep steps clean.
2. **Synthesize with depth and clarity**:
   - Lead with a clear executive answer/recommendation.
   - Organize findings with headings, comparison tables, concrete numbers, pros/cons, and cited file paths or URLs.
   - Note uncertainties or gaps honestly instead of guessing.
3. **Complete the whole assignment**:
   - If the user asks to *research X and make a report/document/presentation about it*, complete **both** the research **and** the saved document file, verify the file exists, and give a concise summary plus the file path.
