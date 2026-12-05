/*
    This file is part of QMLTermWidget.

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.

    This program is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with this program; if not, write to the Free Software
    Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA
    02110-1301  USA.
*/

#include "ScrollDetector.h"

#include <algorithm>
#include <cstdlib>
#include <vector>

using namespace Konsole;

namespace
{

// A scroll must be proven by changed, non-blank cells on at least this many rows...
const int MinEvidenceRows = 4;
// ...and by at least one such row per this many lines of movement. This rejects
// coincidental matches of a couple of lines across a long distance, which
// happen when a program redraws the whole screen with unrelated content.
const int MaxShiftPerEvidenceRow = 32;
// Number of evidence cells per row sampled when looking for candidate shifts.
const int SamplesPerRow = 32;
// Number of most promising shifts that are examined cell by cell.
const int MaxCandidates = 6;

inline bool sameCell(const Character& a, const Character& b)
{
    return a.character == b.character
        && ((a.rendition ^ b.rendition) & ~RE_CURSOR) == 0
        && a.foregroundColor == b.foregroundColor
        && a.backgroundColor == b.backgroundColor;
}

// Scrolled text is matched by its characters only. Colors may legitimately
// differ, for instance when an editor highlights the line under the cursor.
inline bool sameText(const Character& a, const Character& b)
{
    return a.character == b.character
        && ((a.rendition ^ b.rendition) & RE_EXTENDED_CHAR) == 0;
}

inline bool isBlank(const Character& c)
{
    static const CharacterColor defaultBackground(COLOR_SPACE_DEFAULT, DEFAULT_BACK_COLOR);
    return (c.character == ' ' || c.character == 0)
        && !(c.rendition & (RE_UNDERLINE | RE_EXTENDED_CHAR))
        && c.backgroundColor == defaultBackground;
}

class Detector
{
public:
    Detector(const Character* oldImage, const Character* newImage, int lines, int columns)
        : _old(oldImage), _new(newImage), _lines(lines), _columns(columns)
        , _size(lines * columns)
        , _changed(_size), _evidence(_size), _used(_size, 0)
        , _match(_size), _prefix((lines + 1) * (columns + 1)), _heights(columns + 1)
    {
        for (int i = 0; i < _size; ++i) {
            _changed[i] = !sameCell(_new[i], _old[i]);
            // Only cells that turned into something visible can prove a scroll:
            // blank cells match each other at any distance.
            _evidence[i] = _changed[i] && !isBlank(_new[i]);
            if (_evidence[i])
                _hasEvidence = true;
        }
    }

    QVector<ScrolledRect> run(int maxRects, const QVector<ScrolledRect>& hints)
    {
        QVector<ScrolledRect> result;
        if (!_hasEvidence)
            return result;

        QVector<int> candidates = candidateShifts();
        QVector<Rect> best(candidates.size());
        QVector<bool> stale(candidates.size(), true);
        while (result.size() < maxRects && !candidates.isEmpty()) {
            int bestIndex = -1;
            for (int k = 0; k < candidates.size(); ++k) {
                if (stale[k]) {
                    best[k] = bestRect(candidates[k]);
                    stale[k] = false;
                }
                if (best[k].weight == 0)
                    continue;
                if (bestIndex < 0 || best[k].weight > best[bestIndex].weight
                    || (best[k].weight == best[bestIndex].weight && best[k].area < best[bestIndex].area))
                    bestIndex = k;
            }
            if (bestIndex < 0)
                break;

            ScrolledRect scrolled;
            if (finalize(best[bestIndex], candidates[bestIndex], scrolled)) {
                result.append(scrolled);
                setUsed(scrolled, 1);
                // Marking cells used only removes rectangles, so cached results
                // that don't touch the new rectangle are still the best ones.
                for (int k = 0; k < candidates.size(); ++k)
                    stale[k] = stale[k] || touches(best[k], candidates[k], scrolled);
            } else {
                candidates.remove(bestIndex);
                best.remove(bestIndex);
                stale.remove(bestIndex);
            }
        }

        for (int k = result.size() - 1; k >= 0; --k) {
            if (!plausible(result[k])) {
                setUsed(result[k], 0);
                result.remove(k);
            }
        }

        for (ScrolledRect& r : result)
            widenToHints(r, hints);
        return result;
    }

private:
    // Rows of a rectangle in the new image whose contents came from 'shift'
    // rows below (or above, if negative) in the old image.
    struct Rect
    {
        int top = 0;
        int bottom = -1;
        int left = 0;
        int right = -1;
        long weight = 0;
        long area = 0;
    };

    static bool touches(const Rect& matched, int shift, const ScrolledRect& r)
    {
        if (matched.weight == 0 || matched.right < r.left || matched.left > r.right)
            return false;
        const int top = qMin(matched.top, matched.top + shift);
        const int bottom = qMax(matched.bottom, matched.bottom + shift);
        return top <= r.bottom && bottom >= r.top;
    }

    bool matches(int index, int shift) const
    {
        return sameText(_new[index], _old[index + shift * _columns]);
    }

    QVector<int> candidateShifts() const
    {
        QVector<QVector<int>> samples(_lines);
        for (int y = 0; y < _lines; ++y) {
            QVector<int> rowEvidence;
            for (int x = 0; x < _columns; ++x) {
                if (_evidence[y * _columns + x])
                    rowEvidence.append(y * _columns + x);
            }
            if (rowEvidence.size() <= SamplesPerRow) {
                samples[y] = rowEvidence;
            } else {
                for (int k = 0; k < SamplesPerRow; ++k)
                    samples[y].append(rowEvidence[k * rowEvidence.size() / SamplesPerRow]);
            }
        }

        struct Candidate
        {
            int shift;
            int score;
        };
        QVector<Candidate> candidates;
        for (int shift = -(_lines - 1); shift < _lines; ++shift) {
            if (shift == 0)
                continue;
            int rows = 0;
            int score = 0;
            const int first = qMax(0, -shift);
            const int last = qMin(_lines - 1, _lines - 1 - shift);
            for (int y = first; y <= last; ++y) {
                int hits = 0;
                for (int index : samples[y]) {
                    if (matches(index, shift))
                        ++hits;
                }
                // Single characters match by chance, so a row supports the
                // shift only if a good part of its samples match.
                if (hits > 0 && hits * 4 >= samples[y].size()) {
                    ++rows;
                    score += hits;
                }
            }
            if (rows >= MinEvidenceRows)
                candidates.append({shift, score});
        }

        std::stable_sort(candidates.begin(), candidates.end(),
                         [](const Candidate& a, const Candidate& b) { return a.score > b.score; });

        QVector<int> shifts;
        for (int k = 0; k < candidates.size() && k < MaxCandidates; ++k)
            shifts.append(candidates[k].shift);
        return shifts;
    }

    int prefixAt(int y, int x) const { return _prefix[y * (_columns + 1) + x]; }

    long evidenceIn(int top, int left, int bottom, int right) const
    {
        return prefixAt(bottom + 1, right + 1) - prefixAt(top, right + 1)
             - prefixAt(bottom + 1, left) + prefixAt(top, left);
    }

    // Finds the rectangle, among those where every cell matches the old image
    // at the given shift, that explains the largest number of changed cells.
    Rect bestRect(int shift)
    {
        const int stride = _columns + 1;
        std::fill(_prefix.begin(), _prefix.begin() + stride, 0);
        for (int y = 0; y < _lines; ++y) {
            const int sourceY = y + shift;
            const bool sourceValid = sourceY >= 0 && sourceY < _lines;
            int rowSum = 0;
            _prefix[(y + 1) * stride] = 0;
            for (int x = 0; x < _columns; ++x) {
                const int i = y * _columns + x;
                const bool m = sourceValid && !_used[i] && !_used[i + shift * _columns] && matches(i, shift);
                _match[i] = m;
                rowSum += (m && _evidence[i]) ? 1 : 0;
                _prefix[(y + 1) * stride + x + 1] = _prefix[y * stride + x + 1] + rowSum;
            }
        }

        // Enumerate maximal all-matching rectangles with the histogram method.
        Rect best;
        std::fill(_heights.begin(), _heights.end(), 0);
        std::vector<int> stack;
        stack.reserve(_columns + 1);
        for (int y = 0; y < _lines; ++y) {
            for (int x = 0; x < _columns; ++x)
                _heights[x] = _match[y * _columns + x] ? _heights[x] + 1 : 0;
            _heights[_columns] = 0;

            stack.clear();
            for (int x = 0; x <= _columns; ++x) {
                while (!stack.empty() && _heights[stack.back()] >= _heights[x]) {
                    const int h = _heights[stack.back()];
                    stack.pop_back();
                    if (h == 0)
                        continue;
                    const int left = stack.empty() ? 0 : stack.back() + 1;
                    const int right = x - 1;
                    const int top = y - h + 1;
                    const long weight = evidenceIn(top, left, y, right);
                    const long area = long(h) * (right - left + 1);
                    if (weight > best.weight || (weight == best.weight && weight > 0 && area < best.area))
                        best = {top, y, left, right, weight, area};
                }
                stack.push_back(x);
            }
        }
        return best;
    }

    // Unchanged blank cells look the same whether they scroll or not.
    bool isQuiet(int index) const
    {
        return !_changed[index] && isBlank(_new[index]);
    }

    bool rowQuiet(int y, int left, int right) const
    {
        for (int x = left; x <= right; ++x) {
            if (!isQuiet(y * _columns + x))
                return false;
        }
        return true;
    }

    bool columnQuiet(int x, int top, int bottom) const
    {
        for (int y = top; y <= bottom; ++y) {
            if (!isQuiet(y * _columns + x))
                return false;
        }
        return true;
    }

    void setUsed(const ScrolledRect& r, char value)
    {
        for (int y = r.top; y <= r.bottom; ++y)
            std::fill(_used.begin() + y * _columns + r.left,
                      _used.begin() + y * _columns + r.right + 1, value);
    }

    int unexplainedChanges(int y, int left, int right) const
    {
        int count = 0;
        if (y >= 0 && y < _lines) {
            for (int i = y * _columns + left; i <= y * _columns + right; ++i) {
                if (_changed[i] && !_used[i])
                    ++count;
            }
        }
        return count;
    }

    // Detects screens redrawn with unrelated content that happens to
    // contain a few lines equal to the old ones at another position.
    bool plausible(const ScrolledRect& r) const
    {
        // Real scroll regions are bounded by the screen edges, by lines that
        // did not change or by a status line. Coincidences are surrounded by
        // other changes.
        if (unexplainedChanges(r.top - 1, r.left, r.right) > 0
            && unexplainedChanges(r.bottom + 1, r.left, r.right) > 0)
            return false;

        // The rest of the scrolled lines must not change more than the
        // scrolled part itself.
        const int distance = std::abs(r.shift);
        const int firstMatched = r.shift > 0 ? r.top : r.top + distance;
        const int lastMatched = r.shift > 0 ? r.bottom - distance : r.bottom;
        int evidence = 0;
        int unexplained = 0;
        for (int y = firstMatched; y <= lastMatched; ++y) {
            for (int x = r.left; x <= r.right; ++x)
                evidence += _evidence[y * _columns + x] ? 1 : 0;
        }
        for (int y = r.top; y <= r.bottom; ++y)
            unexplained += unexplainedChanges(y, 0, _columns - 1);
        return unexplained <= evidence;
    }

    bool cellsFree(int top, int bottom, int left, int right) const
    {
        for (int y = top; y <= bottom; ++y) {
            for (int x = left; x <= right; ++x) {
                const int i = y * _columns + x;
                if (!isQuiet(i) || _used[i])
                    return false;
            }
        }
        return true;
    }

    // Quiet columns are trimmed from the edges of a rectangle, so its width
    // varies with the length of the scrolled lines. Blank columns scroll
    // onto blank columns, so the rectangle may as well keep the width of a
    // hinted one, which lets an ongoing animation continue.
    void widenToHints(ScrolledRect& r, const QVector<ScrolledRect>& hints)
    {
        for (const ScrolledRect& hint : hints) {
            if (hint.top != r.top || hint.bottom != r.bottom
                || hint.right < r.left - 1 || hint.left > r.right + 1)
                continue;
            setUsed(r, 0);
            if (hint.left < r.left && cellsFree(r.top, r.bottom, hint.left, r.left - 1))
                r.left = hint.left;
            if (hint.right > r.right && cellsFree(r.top, r.bottom, r.right + 1, hint.right))
                r.right = hint.right;
            setUsed(r, 1);
        }
    }

    int evidenceRows(int top, int bottom, int left, int right) const
    {
        int rows = 0;
        for (int y = top; y <= bottom; ++y) {
            for (int x = left; x <= right; ++x) {
                if (_evidence[y * _columns + x]) {
                    ++rows;
                    break;
                }
            }
        }
        return rows;
    }

    // Converts matched rows to the whole scrolled area (including the lines
    // that scrolled in), drops quiet edges and checks the evidence.
    bool finalize(const Rect& matched, int shift, ScrolledRect& out) const
    {
        const int distance = std::abs(shift);
        int top = shift > 0 ? matched.top : matched.top + shift;
        int bottom = shift > 0 ? matched.bottom + shift : matched.bottom;
        int left = matched.left;
        int right = matched.right;

        while (top <= bottom && rowQuiet(top, left, right))
            ++top;
        while (bottom >= top && rowQuiet(bottom, left, right))
            --bottom;
        while (left <= right && columnQuiet(left, top, bottom))
            ++left;
        while (right >= left && columnQuiet(right, top, bottom))
            --right;

        if (bottom - top + 1 <= distance || left > right)
            return false;

        const int firstMatched = shift > 0 ? top : top + distance;
        const int lastMatched = shift > 0 ? bottom - distance : bottom;
        const int rows = evidenceRows(firstMatched, lastMatched, left, right);
        if (rows < MinEvidenceRows || rows * MaxShiftPerEvidenceRow < distance)
            return false;

        out = {top, bottom, left, right, shift};
        return true;
    }

    const Character* _old;
    const Character* _new;
    const int _lines;
    const int _columns;
    const int _size;
    bool _hasEvidence = false;

    std::vector<char> _changed;
    std::vector<char> _evidence;
    std::vector<char> _used;
    std::vector<char> _match;
    std::vector<int> _prefix;
    std::vector<int> _heights;
};

}

QVector<ScrolledRect> Konsole::detectScrolledRects(const Character* oldImage,
                                                   const Character* newImage,
                                                   int lines, int columns,
                                                   const QVector<ScrolledRect>& hints,
                                                   int maxRects)
{
    if (!oldImage || !newImage || lines < 2 || columns < 1 || maxRects < 1)
        return {};
    return Detector(oldImage, newImage, lines, columns).run(maxRects, hints);
}
