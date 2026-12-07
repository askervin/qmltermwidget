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

#include <QHash>

#include <algorithm>
#include <cstdlib>
#include <unordered_map>
#include <vector>

using namespace Konsole;

namespace
{

// One line that shows the old text of another one could be anything: a
// line that repeats, a blank line with a border, a coincidence. A move
// must be seen in at least this many lines.
const int MinMovedLines = 2;
// Lines that may change below a window while it scrolls: a status line
// and a command line.
const int MaxStatusLines = 2;
// Narrower moves are of line numbers or marks next to a window, rather
// than of a window of text.
const int MinColumns = 8;
// Number of characters of unique text that must have moved together before
// redrawn text is looked at as a move.
const int MinAnchorWeight = 3;
// Number of lines that editors keep from the previous page.
const int MaxContextLines = 4;
// Limits for the work done for each image.
const int MaxRects = 8;
const int MaxShifts = 8;
const int MaxSeedsPerShift = 4;

// Text is matched by its characters only. Colors may legitimately differ,
// for instance when an editor highlights the line under the cursor.
inline quint32 textKey(const Character& c)
{
    return quint32(c.character) | ((c.rendition & RE_EXTENDED_CHAR) ? 0x80000000u : 0u);
}

inline bool isBlank(quint32 key)
{
    return key == ' ' || key == 0;
}

// Characters which draw the borders of windows and scroll bars.
inline bool isBorder(quint32 key)
{
    return key == '|' || (key >= 0x2500 && key <= 0x259f);
}

inline quint64 mix(quint64 h)
{
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdULL;
    h ^= h >> 33;
    h *= 0xc4ceb9fe1a85ec53ULL;
    h ^= h >> 33;
    return h;
}

// How a move was found.
enum class Origin
{
    Emulation,
    Text,
};

class Detector
{
public:
    Detector(const Character* oldImage, const Character* newImage, int lines, int columns)
        : _lines(lines), _columns(columns), _size(lines * columns)
        , _old(_size), _new(_size), _changed(_size), _used(_size, 0), _anchored(_size, 0)
    {
        for (int i = 0; i < _size; ++i) {
            _old[i] = textKey(oldImage[i]);
            _new[i] = textKey(newImage[i]);
            _changed[i] = _old[i] != _new[i];
        }
    }

    QVector<ScrolledRect> run(const quint64* oldLineIds, const quint64* newLineIds, ScrollSources sources)
    {
        if (!unexplainedChanges())
            return {};
        if (oldLineIds && newLineIds)
            detectMovedLines(oldLineIds, newLineIds);
        if (sources == ScrollSources::MovedLinesAndRedrawnText) {
            detectRedrawnScrolls();
            detectPageFlips();
        }
        for (ScrolledRect& r : _result)
            includeBlankColumns(r);
        return _result;
    }

private:
    int index(int y, int x) const { return y * _columns + x; }

    // A change which no accepted rectangle explains.
    bool unexplained(int i) const { return _changed[i] && !_used[i]; }

    bool unexplainedChanges() const
    {
        for (int i = 0; i < _size; ++i) {
            if (unexplained(i))
                return true;
        }
        return false;
    }

    bool lineChanged(int y, int left, int right) const
    {
        for (int x = left; x <= right; ++x) {
            if (unexplained(index(y, x)))
                return true;
        }
        return false;
    }

    bool columnChanged(int x, int top, int bottom) const
    {
        for (int y = top; y <= bottom; ++y) {
            if (unexplained(index(y, x)))
                return true;
        }
        return false;
    }

    bool lineBlank(const std::vector<quint32>& image, int y, int left, int right) const
    {
        for (int x = left; x <= right; ++x) {
            if (!isBlank(image[index(y, x)]))
                return false;
        }
        return true;
    }

    bool rowFree(int y, int left, int right) const
    {
        if (y < 0 || y >= _lines)
            return false;
        for (int x = left; x <= right; ++x) {
            if (_used[index(y, x)])
                return false;
        }
        return true;
    }

    bool rectFree(const ScrolledRect& r) const
    {
        for (int y = r.top; y <= r.bottom; ++y) {
            if (!rowFree(y, r.left, r.right))
                return false;
        }
        return true;
    }

    void mark(const ScrolledRect& r, char used)
    {
        for (int y = r.top; y <= r.bottom; ++y)
            std::fill_n(_used.begin() + index(y, r.left), r.right - r.left + 1, used);
    }

    void accept(const ScrolledRect& r)
    {
        _result.append(r);
        mark(r, 1);
    }

    bool sameText(const std::vector<quint32>& a, int lineA, const std::vector<quint32>& b, int lineB,
                  int left, int right) const
    {
        return std::equal(a.begin() + index(lineA, left), a.begin() + index(lineA, right) + 1,
                          b.begin() + index(lineB, left));
    }

    // -- What a scroll looks like --

    // Whether the cell did not change, apart from borders and blanks
    // replacing each other, like when the thumb of a scroll bar moves.
    bool still(int i) const
    {
        return !unexplained(i) || ((isBorder(_new[i]) || isBlank(_new[i])) && (isBorder(_old[i]) || isBlank(_old[i])));
    }

    bool lineStill(int y, int left, int right) const
    {
        for (int x = left; x <= right; ++x) {
            if (!still(index(y, x)))
                return false;
        }
        return true;
    }

    bool columnStill(int x, int top, int bottom) const
    {
        for (int y = top; y <= bottom; ++y) {
            if (!still(index(y, x)))
                return false;
        }
        return true;
    }

    // A window which scrolls is surrounded by things which stay where they
    // are: the edges of the screen, borders and other windows, except for a
    // status line below it, which may change. If the text around the
    // rectangle changed, it is only a part of a larger change, in which
    // some text happens to look like old text from elsewhere.
    bool stillAround(const ScrolledRect& r) const
    {
        if ((r.left > 0 && !columnStill(r.left - 1, r.top, r.bottom))
            || (r.right + 1 < _columns && !columnStill(r.right + 1, r.top, r.bottom))
            || (r.top > 0 && !lineStill(r.top - 1, r.left, r.right)))
            return false;
        int statusLines = 0;
        for (int y = r.bottom + 1; y < _lines && !lineStill(y, r.left, r.right); ++y)
            ++statusLines;
        return statusLines <= MaxStatusLines;
    }

    // Counts the characters on the line y next to the columns from left to
    // right which contradict a move: in the same text, which continues up
    // to two blanks, characters which did not move along, and further in
    // the same window, that is, before a border, changes which no move
    // explains.
    int notMovedNextTo(int y, int left, int right, int shift) const
    {
        int count = 0;
        for (int direction = -1; direction <= 1; direction += 2) {
            int blanks = 0;
            for (int x = direction < 0 ? left - 1 : right + 1; x >= 0 && x < _columns; x += direction) {
                const int i = index(y, x);
                if (_used[i] || isBorder(_new[i]))
                    break;
                if (isBlank(_new[i])) {
                    ++blanks;
                    continue;
                }
                if (blanks < 2) {
                    blanks = 0;
                    count += _new[i] != _old[i + shift * _columns] ? 1 : 0;
                } else {
                    count += _changed[i] ? 1 : 0;
                }
            }
        }
        return count;
    }

    // What the lines of a rectangle tell about a move by its shift.
    struct Evidence
    {
        // lines which show their old text, or most of it, after the move
        int lines = 0;
        // of those, lines which look different than the old line in their place
        int changedLines = 0;
        // changed characters which show the old text
        long moved = 0;
        // characters next to the rectangle which did not move along
        long notMoved = 0;
    };

    Evidence evidenceOf(const ScrolledRect& r) const
    {
        Evidence e;
        for (int y = qMax(r.top, r.top - r.shift); y <= qMin(r.bottom, r.bottom - r.shift); ++y) {
            // A line which was blank carried no text along.
            if (lineBlank(_old, y + r.shift, r.left, r.right))
                continue;
            int text = 0;
            int same = 0;
            int moved = 0;
            for (int x = r.left; x <= r.right; ++x) {
                const int i = index(y, x);
                const quint32 now = _new[i];
                const quint32 before = _old[i + r.shift * _columns];
                if (isBlank(now) && isBlank(before))
                    continue;
                ++text;
                if (now == before) {
                    ++same;
                    moved += _changed[i] && !isBlank(now) ? 1 : 0;
                }
            }
            // Otherwise the text was replaced after the move.
            if (same * 2 < text)
                continue;
            ++e.lines;
            e.changedLines += moved > 0 ? 1 : 0;
            e.moved += moved;
            e.notMoved += notMovedNextTo(y, r.left, r.right, r.shift);
        }
        return e;
    }

    // Whether the rectangle shows a window that scrolled. Lines of text move
    // as a whole: if only a part of them moved, it moved by chance, but a
    // few characters next to it may have been redrawn, like line numbers
    // relative to the cursor. The terminal emulation tells which lines
    // moved, even if their text looks the same as the old text in their
    // place, but redrawn text tells only where it changed.
    bool isScroll(const ScrolledRect& r, Origin origin) const
    {
        if (widthWithBlankColumns(r) < MinColumns)
            return false;
        const Evidence e = evidenceOf(r);
        const bool enough = origin == Origin::Emulation ? e.lines >= MinMovedLines && e.changedLines > 0
                                                        : e.changedLines >= MinMovedLines;
        return enough && e.notMoved <= e.moved && stillAround(r);
    }

    // Columns at the edges of the rectangle which did not change look the
    // same before and after the move, and need not move.
    bool trimColumns(ScrolledRect& r) const
    {
        while (r.left <= r.right && !columnChanged(r.left, r.top, r.bottom))
            ++r.left;
        while (r.right >= r.left && !columnChanged(r.right, r.top, r.bottom))
            --r.right;
        return r.left <= r.right;
    }

    // -- Lines moved by the terminal emulation --

    void detectMovedLines(const quint64* oldLineIds, const quint64* newLineIds)
    {
        QHash<quint64, int> oldLines;
        oldLines.reserve(_lines);
        for (int y = 0; y < _lines; ++y) {
            if (oldLineIds[y])
                oldLines.insert(oldLineIds[y], y);
        }
        std::vector<int> source(_lines, -1);
        for (int y = 0; y < _lines; ++y) {
            if (newLineIds[y])
                source[y] = oldLines.value(newLineIds[y], -1);
        }

        std::vector<ScrolledRect> moves;
        int free = 0; // the first line which no move claimed
        int y = 0;
        while (y < _lines) {
            if (source[y] < 0 || source[y] == y) {
                ++y;
                continue;
            }
            // consecutive lines which moved by the same distance
            const int shift = source[y] - y;
            const int first = y;
            while (y + 1 < _lines && source[y + 1] == source[y] + 1)
                ++y;
            const int last = y++;

            // The lines which scrolled in replaced the ones which scrolled out.
            int top = first;
            int bottom = last;
            if (shift > 0) {
                while (bottom - last < shift && bottom + 1 < _lines && source[bottom + 1] < 0)
                    ++bottom;
            } else {
                while (first - top < -shift && top > free && source[top - 1] < 0)
                    --top;
            }
            free = bottom + 1;
            splitMovedColumns(first, last, top, bottom, shift, moves);
        }

        // Moves next to each other explain each other's changes.
        for (const ScrolledRect& r : moves)
            mark(r, 1);
        std::vector<ScrolledRect> scrolls;
        for (const ScrolledRect& r : moves) {
            if (isScroll(r, Origin::Emulation))
                scrolls.push_back(r);
        }
        std::fill(_used.begin(), _used.end(), 0);
        for (const ScrolledRect& r : scrolls) {
            if (_result.size() < MaxRects)
                accept(r);
        }
    }

    // Applications may scroll a window by moving lines of the full width,
    // and then redraw the windows next to it in their old place, like Emacs
    // does with windows side by side. Each character of the moved lines
    // tells whether its column moved along with the lines, if it shows the
    // text from where the line came from rather than the old text in its
    // place, or stayed, if the other way round. The columns which did not
    // stay make up the windows that moved, without the columns at their
    // edges which did not change.
    void splitMovedColumns(int first, int last, int top, int bottom, int shift,
                           std::vector<ScrolledRect>& moves) const
    {
        std::vector<int> votes(_columns, 0);
        for (int y = first; y <= last; ++y) {
            // A line which was blank carried no text along.
            if (lineBlank(_old, y + shift, 0, _columns - 1))
                continue;
            for (int x = 0; x < _columns; ++x) {
                const int i = index(y, x);
                const quint32 moved = _old[i + shift * _columns];
                if (moved != _old[i])
                    votes[x] += _new[i] == moved ? 1 : _new[i] == _old[i] ? -1 : 0;
            }
        }
        int x = 0;
        while (x < _columns) {
            if (votes[x] < 0) {
                ++x;
                continue;
            }
            ScrolledRect r = {top, bottom, x, x, shift};
            bool moved = false;
            for (; x < _columns && votes[x] >= 0; ++x) {
                moved = moved || votes[x] > 0;
                r.right = x;
            }
            if (moved && trimColumns(r))
                moves.push_back(r);
        }
    }

    // -- Text redrawn at another position by the application --

    struct Token
    {
        int line;
        int left;
        int right;
        int weight;
        quint64 key;
    };

    // A token which occurs exactly once in the old and once in the new
    // image, at the same columns but on different lines. This is how
    // Heckel's algorithm finds moved lines in files ("A technique for
    // isolating differences between files", 1978), and how curses finds
    // lines that it can scroll on the screen.
    struct Anchor
    {
        int line;
        int left;
        int right;
        int weight;
        int shift;
        bool covered;
    };

    struct Area
    {
        int top = 0;
        int bottom = -1;
        int left = 0;
        int right = -1;
        long weight = 0;
        long size = 0;
    };

    bool isWordChar(const std::vector<quint32>& image, int y, int x) const
    {
        const int i = index(y, x);
        return !_used[i] && !isBlank(image[i]) && !isBorder(image[i]);
    }

    void addToken(const std::vector<quint32>& image, int y, int left, int right, quint64 kind,
                  std::vector<Token>& tokens) const
    {
        quint64 key = mix(kind ^ (quint64(left) << 16) ^ quint64(right));
        int weight = 0;
        for (int x = left; x <= right; ++x) {
            key = mix(key ^ image[index(y, x)]);
            weight += isBlank(image[index(y, x)]) ? 0 : 1;
        }
        tokens.push_back({y, left, right, weight, key});
    }

    bool isDigits(const std::vector<quint32>& image, int y, int left, int right) const
    {
        for (int x = left; x <= right; ++x) {
            const quint32 key = image[index(y, x)];
            if (key < '0' || key > '9')
                return false;
        }
        return true;
    }

    // Splits the lines into tokens, which are identified by their text and
    // columns, as only vertical moves are detected. Tokens are the text of
    // each window on the line, which is distinctive even if made of
    // common words, and the words of the line, which still match when
    // other parts of the line change. A number in front of the text of a
    // window is left out: it is likely a line number, which may be relative
    // to the cursor and then tells nothing about the text, except that it
    // makes any line look unique.
    void tokenize(const std::vector<quint32>& image, std::vector<Token>& tokens) const
    {
        for (int y = 0; y < _lines; ++y) {
            int segmentLeft = -1;
            int segmentRight = -1;
            int numberLeft = -1;
            int numberRight = -1;
            int x = 0;
            while (x <= _columns) {
                if (x == _columns || !isWordChar(image, y, x)) {
                    const bool boundary = x == _columns || _used[index(y, x)] || isBorder(image[index(y, x)]);
                    if (boundary) {
                        if (segmentLeft >= 0)
                            addToken(image, y, segmentLeft, segmentRight, 1, tokens);
                        else if (numberLeft >= 0) // only a number after all
                            addToken(image, y, numberLeft, numberRight, 2, tokens);
                        segmentLeft = numberLeft = -1;
                    }
                    ++x;
                    continue;
                }
                const int left = x;
                while (x < _columns && isWordChar(image, y, x))
                    ++x;
                const int right = x - 1;
                if (segmentLeft < 0 && numberLeft < 0 && isDigits(image, y, left, right)) {
                    numberLeft = left;
                    numberRight = right;
                    continue;
                }
                addToken(image, y, left, right, 2, tokens);
                if (segmentLeft < 0)
                    segmentLeft = left;
                segmentRight = right;
            }
        }
    }

    std::vector<Anchor> findAnchors() const
    {
        std::vector<Token> oldTokens;
        std::vector<Token> newTokens;
        tokenize(_old, oldTokens);
        tokenize(_new, newTokens);

        struct Occurrences
        {
            int inOld = 0;
            int inNew = 0;
            int oldLine = -1;
            int newToken = -1;
        };
        std::unordered_map<quint64, Occurrences> occurrences;
        occurrences.reserve(oldTokens.size() + newTokens.size());
        for (const Token& t : oldTokens) {
            Occurrences& o = occurrences[t.key];
            ++o.inOld;
            o.oldLine = t.line;
        }
        for (int k = 0; k < int(newTokens.size()); ++k) {
            Occurrences& o = occurrences[newTokens[k].key];
            ++o.inNew;
            o.newToken = k;
        }

        std::vector<Anchor> anchors;
        for (const auto& entry : occurrences) {
            const Occurrences& o = entry.second;
            if (o.inOld != 1 || o.inNew != 1)
                continue;
            const Token& t = newTokens[o.newToken];
            if (o.oldLine != t.line)
                anchors.push_back({t.line, t.left, t.right, t.weight, o.oldLine - t.line, false});
        }
        // strongest first, in a deterministic order
        std::sort(anchors.begin(), anchors.end(), [](const Anchor& a, const Anchor& b) {
            if (a.weight != b.weight)
                return a.weight > b.weight;
            return a.line != b.line ? a.line < b.line : a.left < b.left;
        });
        return anchors;
    }

    // Marks the cells of the new image which show the old text 'shift'
    // lines below them, and sums up the changed ones.
    void computeMatches(int shift)
    {
        _matches.assign(_size, 0);
        _evidence.assign((_lines + 1) * (_columns + 1), 0);
        const int stride = _columns + 1;
        for (int y = 0; y < _lines; ++y) {
            const bool sourceValid = y + shift >= 0 && y + shift < _lines;
            int rowSum = 0;
            for (int x = 0; x < _columns; ++x) {
                const int i = index(y, x);
                const int source = i + shift * _columns;
                const bool m = sourceValid && !_used[i] && !_used[source] && _new[i] == _old[source];
                _matches[i] = m;
                rowSum += (m && _changed[i] && !isBlank(_new[i])) ? 1 : 0;
                _evidence[(y + 1) * stride + x + 1] = _evidence[y * stride + x + 1] + rowSum;
            }
        }
    }

    long evidence(int top, int left, int bottom, int right) const
    {
        const int stride = _columns + 1;
        return _evidence[(bottom + 1) * stride + right + 1] - _evidence[top * stride + right + 1]
             - _evidence[(bottom + 1) * stride + left] + _evidence[top * stride + left];
    }

    // Finds the rectangle of matching cells which contains the anchor and
    // the largest number of changed characters. Its lines are the
    // destinations of the move.
    bool growArea(const Anchor& anchor, Area& best) const
    {
        std::vector<int> leftEdge(_lines);
        std::vector<int> rightEdge(_lines);
        // the widest run of matching cells around the anchor on line y
        auto measure = [&](int y) {
            const char* m = &_matches[index(y, 0)];
            for (int x = anchor.left; x <= anchor.right; ++x) {
                if (!m[x])
                    return false;
            }
            int left = anchor.left;
            while (left > 0 && m[left - 1])
                --left;
            int right = anchor.right;
            while (right + 1 < _columns && m[right + 1])
                ++right;
            leftEdge[y] = left;
            rightEdge[y] = right;
            return true;
        };

        const int y0 = anchor.line;
        if (!measure(y0))
            return false;
        int firstLine = y0;
        while (firstLine > 0 && measure(firstLine - 1))
            --firstLine;
        int lastLine = y0;
        while (lastLine + 1 < _lines && measure(lastLine + 1))
            ++lastLine;

        // column limits of the lines from y0 down to each bottom line
        std::vector<int> downLeft(lastLine - y0 + 1);
        std::vector<int> downRight(lastLine - y0 + 1);
        for (int bottom = y0; bottom <= lastLine; ++bottom) {
            const int k = bottom - y0;
            downLeft[k] = k == 0 ? leftEdge[y0] : qMax(downLeft[k - 1], leftEdge[bottom]);
            downRight[k] = k == 0 ? rightEdge[y0] : qMin(downRight[k - 1], rightEdge[bottom]);
        }

        best = Area();
        int upLeft = leftEdge[y0];
        int upRight = rightEdge[y0];
        for (int top = y0; top >= firstLine; --top) {
            upLeft = qMax(upLeft, leftEdge[top]);
            upRight = qMin(upRight, rightEdge[top]);
            for (int bottom = y0; bottom <= lastLine; ++bottom) {
                const int left = qMax(upLeft, downLeft[bottom - y0]);
                const int right = qMin(upRight, downRight[bottom - y0]);
                const long weight = evidence(top, left, bottom, right);
                const long size = long(bottom - top + 1) * (right - left + 1);
                if (weight > best.weight || (weight == best.weight && size < best.size))
                    best = {top, bottom, left, right, weight, size};
            }
        }
        return best.weight > 0;
    }

    bool lineMatches(int y, int left, int right) const
    {
        for (int x = left; x <= right; ++x) {
            if (!_matches[index(y, x)])
                return false;
        }
        return true;
    }

    // Extends the destination lines of the move over unchanged lines which
    // fit it as well, adds the lines which scrolled in and drops the
    // columns which did not change.
    bool finalize(Area& area, int shift, ScrolledRect& out) const
    {
        // Blank lines match any other blank lines. At the edges of the
        // area, they tell nothing about where the window ends.
        for (int y = area.top - 1; y >= 0 && lineMatches(y, area.left, area.right); --y) {
            if (!lineBlank(_new, y, area.left, area.right))
                area.top = y;
        }
        for (int y = area.bottom + 1; y < _lines && lineMatches(y, area.left, area.right); ++y) {
            if (!lineBlank(_new, y, area.left, area.right))
                area.bottom = y;
        }

        out = {area.top, area.bottom, area.left, area.right, shift};
        if (shift > 0) {
            while (out.bottom < area.bottom + shift && rowFree(out.bottom + 1, area.left, area.right))
                ++out.bottom;
        } else {
            while (out.top > area.top + shift && rowFree(out.top - 1, area.left, area.right))
                --out.top;
        }
        return out.bottom - out.top + 1 > std::abs(shift) && trimColumns(out);
    }

    // The number of characters of unique text which moved with the
    // rectangle, each counted once.
    int anchorWeight(const ScrolledRect& r, const Area& area, const std::vector<Anchor>& anchors)
    {
        auto inside = [&](const Anchor& a) {
            return a.shift == r.shift && a.line >= area.top && a.line <= area.bottom
                && a.left >= r.left && a.right <= r.right;
        };
        int weight = 0;
        for (const Anchor& a : anchors) {
            if (!inside(a))
                continue;
            for (int x = a.left; x <= a.right; ++x) {
                const int i = index(a.line, x);
                if (!_anchored[i] && !isBlank(_new[i])) {
                    _anchored[i] = 1;
                    ++weight;
                }
            }
        }
        for (const Anchor& a : anchors) {
            if (inside(a))
                std::fill_n(_anchored.begin() + index(a.line, a.left), a.right - a.left + 1, 0);
        }
        return weight;
    }

    struct Candidate
    {
        ScrolledRect rect;
        long size;
        long weight;
    };

    // Grows the anchors of the shifts with most anchored text into the
    // rectangles of scrolled windows.
    std::vector<Candidate> findRedrawnScrolls()
    {
        std::vector<Anchor> anchors = findAnchors();

        std::vector<std::pair<int, int>> shifts; // shift, weight
        {
            std::unordered_map<int, int> weights;
            for (const Anchor& a : anchors)
                weights[a.shift] += a.weight;
            for (const auto& w : weights) {
                if (w.second >= MinAnchorWeight)
                    shifts.push_back({w.first, w.second});
            }
            std::sort(shifts.begin(), shifts.end(), [](const std::pair<int, int>& a, const std::pair<int, int>& b) {
                if (a.second != b.second)
                    return a.second > b.second;
                return std::abs(a.first) != std::abs(b.first) ? std::abs(a.first) < std::abs(b.first)
                                                              : a.first > b.first;
            });
            if (int(shifts.size()) > MaxShifts)
                shifts.resize(MaxShifts);
        }

        std::vector<Candidate> candidates;
        for (const auto& candidate : shifts) {
            const int shift = candidate.first;
            computeMatches(shift);
            int seeds = 0;
            for (Anchor& seed : anchors) {
                if (seed.shift != shift || seed.covered)
                    continue;
                if (seeds++ >= MaxSeedsPerShift)
                    break;
                Area area;
                seed.covered = true;
                if (!growArea(seed, area))
                    continue;
                // Anchors inside the area would grow the same rectangle.
                for (Anchor& a : anchors) {
                    if (a.shift == shift && a.line >= area.top && a.line <= area.bottom
                        && a.left >= area.left && a.right <= area.right)
                        a.covered = true;
                }

                ScrolledRect rect;
                if (finalize(area, shift, rect) && anchorWeight(rect, area, anchors) >= MinAnchorWeight
                    && isScroll(rect, Origin::Text)) {
                    const long size = long(rect.bottom - rect.top + 1) * (rect.right - rect.left + 1);
                    candidates.push_back({rect, size, evidence(rect.top, rect.left, rect.bottom, rect.right)});
                }
            }
        }
        return candidates;
    }

    void detectRedrawnScrolls()
    {
        // The rectangles grown from different anchors may overlap. The
        // largest one is the window that scrolled, the smaller ones are
        // likely parts of it. The windows which were accepted explain the
        // changes next to the others, so look again in the rest of the
        // image.
        while (_result.size() < MaxRects && unexplainedChanges()) {
            std::vector<Candidate> candidates = findRedrawnScrolls();
            std::stable_sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
                return a.size != b.size ? a.size > b.size : a.weight > b.weight;
            });
            const int found = _result.size();
            for (const Candidate& c : candidates) {
                if (_result.size() < MaxRects && rectFree(c.rect))
                    accept(c.rect);
            }
            if (_result.size() == found)
                return;
        }
    }

    // -- Pages with a few lines of context --

    // A column which separates windows: border characters which did not
    // change on most of the lines.
    bool isBorderColumn(int x, int top, int bottom) const
    {
        int borders = 0;
        for (int y = top; y <= bottom; ++y) {
            const int i = index(y, x);
            if (unexplained(i))
                return false;
            borders += isBorder(_new[i]) ? 1 : 0;
        }
        return borders * 2 > bottom - top + 1;
    }

    // Whether the k lines from 'first' occur elsewhere in the lines from
    // top to bottom of the image.
    bool repeated(const std::vector<quint32>& image, int first, int k, int top, int bottom,
                  int left, int right) const
    {
        for (int p = top; p + k - 1 <= bottom; ++p) {
            if (p == first)
                continue;
            int line = 0;
            while (line < k && sameText(image, p + line, image, first + line, left, right))
                ++line;
            if (line == k)
                return true;
        }
        return false;
    }

    // Whether the new lines from 'first' to 'last' show the old lines
    // 'shift' lines below them.
    bool contextMatches(int first, int last, int shift, int left, int right) const
    {
        for (int y = first; y <= last; ++y) {
            if (!sameText(_new, y, _old, y + shift, left, right))
                return false;
        }
        return true;
    }

    // Most of the page must be new.
    bool mostlyChanged(int top, int bottom, int left, int right) const
    {
        int changed = 0;
        for (int y = top; y <= bottom; ++y)
            changed += lineChanged(y, left, right) ? 1 : 0;
        return changed * 2 >= bottom - top + 1;
    }

    // Editors keep the last lines of the old page at the top of the new
    // one when paging forward, and the first ones at the bottom when paging
    // backward. Those lines may be too common to anchor a move, but their
    // position tells where they came from, unless the same lines occur
    // elsewhere in the window: in repetitive text, any jump could look like
    // that. The window is the changed area between borders; a status line
    // and a command line may follow it.
    void detectPageFlip(int top, int bottom, int left, int right)
    {
        for (int last = bottom; last > top && last >= bottom - MaxStatusLines; --last) {
            const int height = last - top + 1;
            for (int k = qMin(MaxContextLines, height / 2); k >= MinMovedLines; --k) {
                const int forward = last - k + 1 - top;
                const ScrolledRect page = {top, last, left, right, forward};
                if (contextMatches(top, top + k - 1, forward, left, right)
                    && mostlyChanged(top + k, last, left, right)
                    && !repeated(_old, last - k + 1, k, top, last, left, right)
                    && !repeated(_new, top, k, top, last, left, right)
                    && isScroll(page, Origin::Text)) {
                    accept(page);
                    return;
                }
                const ScrolledRect back = {top, last, left, right, -forward};
                if (contextMatches(last - k + 1, last, -forward, left, right)
                    && mostlyChanged(top, last - k, left, right)
                    && !repeated(_old, top, k, top, last, left, right)
                    && !repeated(_new, last - k + 1, k, top, last, left, right)
                    && isScroll(back, Origin::Text)) {
                    accept(back);
                    return;
                }
            }
        }
    }

    void detectPageFlips()
    {
        int top = _lines;
        int bottom = -1;
        for (int y = 0; y < _lines; ++y) {
            if (lineChanged(y, 0, _columns - 1)) {
                top = qMin(top, y);
                bottom = y;
            }
        }
        if (bottom < 0)
            return;

        int x = 0;
        while (x < _columns && _result.size() < MaxRects) {
            while (x < _columns && isBorderColumn(x, top, bottom))
                ++x;
            const int bandLeft = x;
            while (x < _columns && !isBorderColumn(x, top, bottom))
                ++x;
            const int bandRight = x - 1;

            // the changed area of the window
            int first = _lines;
            int last = -1;
            int left = _columns;
            int right = -1;
            for (int y = top; y <= bottom; ++y) {
                for (int column = bandLeft; column <= bandRight; ++column) {
                    if (unexplained(index(y, column))) {
                        first = qMin(first, y);
                        last = y;
                        left = qMin(left, column);
                        right = qMax(right, column);
                    }
                }
            }
            if (last >= 0)
                detectPageFlip(first, last, left, right);
        }
    }

    // -- Blank columns --

    // Blank columns next to the rectangle look the same whether they move
    // or not.
    bool blankColumn(const ScrolledRect& r, int x) const
    {
        for (int y = r.top; y <= r.bottom; ++y) {
            const int i = index(y, x);
            if (_used[i] || !isBlank(_new[i]) || !isBlank(_old[i]))
                return false;
        }
        return true;
    }

    int widthWithBlankColumns(const ScrolledRect& r) const
    {
        int left = r.left;
        while (left > 0 && blankColumn(r, left - 1))
            --left;
        int right = r.right;
        while (right + 1 < _columns && blankColumn(r, right + 1))
            ++right;
        return right - left + 1;
    }

    // Including the blank columns keeps the rectangle of a window the same
    // while lines of different lengths scroll through it.
    void includeBlankColumns(ScrolledRect& r)
    {
        const int left = r.left;
        const int right = r.right;
        while (r.left > 0 && blankColumn(r, r.left - 1))
            --r.left;
        while (r.right + 1 < _columns && blankColumn(r, r.right + 1))
            ++r.right;
        if (r.left < left)
            mark({r.top, r.bottom, r.left, left - 1, 0}, 1);
        if (r.right > right)
            mark({r.top, r.bottom, right + 1, r.right, 0}, 1);
    }

    const int _lines;
    const int _columns;
    const int _size;

    std::vector<quint32> _old;
    std::vector<quint32> _new;
    std::vector<char> _changed;
    std::vector<char> _used;
    std::vector<char> _anchored;
    std::vector<char> _matches;
    std::vector<int> _evidence;

    QVector<ScrolledRect> _result;
};

}

QVector<ScrolledRect> Konsole::detectScrolledRects(const Character* oldImage,
                                                   const Character* newImage,
                                                   int lines, int columns,
                                                   const quint64* oldLineIds,
                                                   const quint64* newLineIds,
                                                   ScrollSources sources)
{
    if (!oldImage || !newImage || lines < 2 || columns < 1)
        return {};
    return Detector(oldImage, newImage, lines, columns).run(oldLineIds, newLineIds, sources);
}
