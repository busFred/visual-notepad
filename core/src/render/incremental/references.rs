//! Comrak drops definitions from its tree. Keep its ordered definition and
//! lookup records, keyed by the source line of the paragraph (or other inline
//! host). A clean window boundary can never split one of these hosts.

use super::*;
use comrak::ResolvedReference;
use std::ops::Range;

type Map = HashMap<String, ResolvedReference>;

fn winners(trace: &ReferenceTrace) -> Map {
    let mut map = Map::new();
    for (_, label, value) in &trace.definitions {
        map.entry(label.clone()).or_insert_with(|| value.clone());
    }
    map
}

pub(super) struct References {
    pub trace: ReferenceTrace,
    definitions: Arc<Map>,
    remaining: usize,
}

impl References {
    /// Read definitions from the changed region first. Nothing in the
    /// inline phase can change which definitions the block phase found.
    pub fn update(
        prev: &Document,
        text: &str,
        starts: &[usize],
        old: Range<usize>,
        new: Range<usize>,
        options: &comrak::Options,
    ) -> Option<Self> {
        let mut trace = ReferenceTrace::default();
        let defs = &mut trace.definitions;
        for (line, label, value) in &prev.references.definitions {
            if !old.contains(line) {
                let shifted = if *line < old.start {
                    *line
                } else {
                    line - old.end + new.end
                };
                defs.push((shifted, label.clone(), value.clone()));
            }
        }
        let end = starts.get(new.end).copied().unwrap_or(text.len());
        let slice = &text[starts[new.start]..end];
        if slice.contains("]:") {
            let arena = Arena::new();
            let mut local = ReferenceTrace::default();
            let source = if new.start == 0 {
                slice.to_owned()
            } else {
                format!("\n{slice}")
            };
            parse_document_with_references(&arena, &source, options, None, &mut local);
            for (line, label, value) in local.definitions {
                defs.push((line + new.start.saturating_sub(1), label, value));
            }
            // Stable for consecutive definitions in one paragraph.
            defs.sort_by_key(|d| d.0);
        }
        let definitions = Arc::new(winners(&trace));
        // Comrak 0.59, finalize_document: front matter is removed before
        // measuring the input. RefMap charges URL + title for each success.
        let remaining = text
            .len()
            .checked_sub(prev.front_matter_end.unwrap_or(0))?
            .min(100_000);
        Some(Self {
            trace,
            definitions,
            remaining,
        })
    }

    /// A changed winner also invalidates previously *failed* lookups.
    /// Bound each affected block by the same clean breaks as the main edit.
    pub fn windows(&self, prev: &Document, edit: Range<usize>) -> Option<Vec<Range<usize>>> {
        let old = winners(&prev.references);
        let mut windows = vec![edit.clone()];
        if old == *self.definitions {
            return Some(windows);
        }
        let blocks = &prev.blocks;
        let mut covered = 0;
        for (line, label, _) in &prev.references.lookups {
            if old.get(label) == self.definitions.get(label) {
                continue;
            }
            let index = blocks
                .partition_point(|b| b.first_line <= *line)
                .checked_sub(1)?;
            if blocks[index].last_line < *line {
                return None;
            }
            if index < covered || edit.contains(&index) {
                continue;
            }
            let mut start = index;
            while start > 0 && !is_boundary(prev, start, blocks[start].first_line) {
                start -= 1;
            }
            let mut end = index + 1;
            while end < blocks.len() && !is_boundary(prev, end, blocks[end].first_line) {
                end += 1;
            }
            if windows.len() >= 64 || (start == 0 && prev.front_matter_end.is_some()) {
                return None;
            }
            windows.push(start..end);
            covered = end;
        }
        windows.sort_by_key(|r| r.start);
        Some(windows)
    }

    pub fn context(&self) -> ReferenceContext {
        ReferenceContext {
            definitions: Arc::clone(&self.definitions),
            remaining: self.remaining,
        }
    }

    /// Replay successful lookups in document order, including those in
    /// reused blocks. If the expansion limit changes any answer, a full
    /// parse must reconsider the rest of that paragraph and later blocks.
    pub fn append(&mut self, lookups: &[(usize, String, bool)], delta: isize) -> Option<()> {
        for (line, label, resolved) in lookups {
            let cost = self
                .definitions
                .get(label)
                .map(|r| r.url.len() + r.title.len());
            let used = cost.filter(|&n| n <= self.remaining);
            if *resolved != used.is_some() {
                return None;
            }
            self.remaining -= used.unwrap_or(0);
            self.trace
                .lookups
                .push((line.checked_add_signed(delta)?, label.clone(), *resolved));
        }
        Some(())
    }
}
