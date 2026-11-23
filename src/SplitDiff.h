#pragma once

#include "DiffDoc.h"

#include <vector>

// The side-by-side form of a unified diff document (what DiffView shows next to the git diff
// style): the old version's lines on the left, the new version's on the right.
//
// Context lines become one row with the same text on both sides. A run of removed lines followed
// by a run of added lines is paired off line by line (the surplus faces an LkGap cell), and the
// changed part of each pair is recorded in DiffLine::marks / marks2. Every other line (commit
// header, file bars, hunk headers, notes) is copied unchanged.
struct SplitDoc {
    std::vector<DiffLine> lines;
    std::vector<int> srcOf; // row -> the first line of the source it stems from
    std::vector<int> rowOf; // source line -> the row that shows it
};

// False when the document has lines with more than one +/- marker column (a combined diff of a
// merge, --cc): their columns are per parent, there is no old / new side.
bool canSplitDiff(const std::vector<DiffLine>& lines);

SplitDoc splitDiff(const std::vector<DiffLine>& lines);
