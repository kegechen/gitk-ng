#pragma once

#include <QStringList>
#include <QVector>

// fzf-like filtering, shared by the branch switcher and the pickers: every space-separated
// token has to match `s` (a case-insensitive substring, or else a subsequence: "fb" matches
// "feature/bar"). Returns the score, higher is better (substrings beat subsequences, word
// starts and shorter strings win), < 0 when a token does not match. `hits` receives the
// matched character positions.
int fuzzyMatch(const QStringList& tokens, const QString& s, QVector<int>* hits);
