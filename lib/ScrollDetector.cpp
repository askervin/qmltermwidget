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
#include <limits>
#include <unordered_map>
#include <vector>

using namespace Konsole;

namespace
{

// Number of characters of unique text that must have moved together before
// a redrawn area is considered scrolled.
const int MinAnchorWeight = 3;
// A scrolled window may have a status line and a command line which change
// at the same time. Other changes in the columns of a rectangle mean that
// the rectangle is a coincidence in an unrelated redraw, unless the
// rectangle is supported by enough moved lines on its own.
const int MaxOtherChangedLines = 2;
const int MinSelfEvidentLines = 3;
// Limits for the work done for each image.
const int MaxShifts = 8;
const int MaxSeedsPerShift = 4;
// Number of lines that editors keep visible when paging. Fewer than two
// lines could be anything.
const int MinContextLines = 2;
const int MaxContextLines = 4;

// Scrolled text is matched by its characters only. Colors may legitimately
// differ, for instance when an editor highlights the line under the cursor.
inline quint32 textKey(const Character& c)
{
    return quint32(c.character) | ((c.rendition & RE_EXTENDED_CHAR) ? 0x80000000u : 0u);
}

inline bool isBlank(quint32 key)
{
    return key == ' ' || key == 0;
}

// Characters which draw borders around windows. They are not part of the
// words that anchor moves: a border stays where it is when the window
// next to it scrolls.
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

class Detector
{
public:
    Detector(const Character* oldImage, const Character* newImage, int lines, int columns, int maxRects)
        : _lines(lines), _columns(columns), _size(lines * columns), _maxRects(maxRects)
        , _old(_size), _new(_size), _changed(_size), _used(_size, 0)
    {
        for (int i = 0; i < _size; ++i) {
            _old[i] = textKey(oldImage[i]);
            _new[i] = textKey(newImage[i]);
            _changed[i] = _old[i] != _new[i];
        }
    }

    QVector<ScrolledRect> run(const quint64* oldLineIds, const quint64* newLineIds,
                              const QVector<ScrolledRect>& hints)
    {
        if (oldLineIds && newLineIds)
            detectMovedLines(oldLineIds, newLineIds);
        detectRedrawnScrolls();
        detectPageFlips();
        for (ScrolledRect& r : _result)
            widenToHints(r, hints);
        return _result;
    }

private:
    int index(int y, int x) const { return y * _columns + x; }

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

    bool rowBlank(const std::vector<quint32>& image, int y) const
    {
        for (int x = 0; x < _columns; ++x) {
            if (!isBlank(image[index(y, x)]))
                return false;
        }
        return true;
    }

    void accept(const ScrolledRect& r)
    {
        _result.append(r);
        for (int y = r.top; y <= r.bottom; ++y)
            std::fill_n(_used.begin() + index(y, r.left), r.right - r.left + 1, 1);
    }

    // -- Lines moved by the terminal emulation --

    // The new line y shows the old line y + shift, possibly with some
    // characters changed after the move.
    bool resembles(int y, int shift) const
    {
        int differences = 0;
        int text = 0;
        for (int x = 0; x < _columns; ++x) {
            const quint32 now = _new[index(y, x)];
            const quint32 before = _old[index(y + shift, x)];
            if (!isBlank(now) || !isBlank(before))
                ++text;
            if (now != before)
                ++differences;
        }
        return differences * 2 <= text;
    }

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

        int y = 0;
        while (y < _lines && _result.size() < _maxRects) {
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
                while (first - top < -shift && top > 0 && source[top - 1] < 0 && rowFree(top - 1, 0, _columns - 1))
                    --top;
            }

            // Skip lines whose text was replaced after the move, and moves
            // which are invisible.
            int text = 0;
            int similar = 0;
            for (int line = first; line <= last; ++line) {
                if (rowBlank(_new, line) && rowBlank(_old, line + shift))
                    continue;
                ++text;
                similar += resembles(line, shift) ? 1 : 0;
            }
            // The moved lines must have overlapped their old position, or
            // there is nothing for the eye to follow.
            if (text > 0 && similar * 2 >= text && bottom - top + 1 > std::abs(shift))
                acceptMovedLines(first, last, top, bottom, shift);
        }

        // Applications also move lines only because their text happens to
        // be needed elsewhere, like Emacs, which compares whole lines of
        // the screen, and then redraw the lines around them. The moves are
        // a scroll if they explain all changes. Otherwise they compete with
        // the text redrawn at another position, if they are believable on
        // their own.
        if (_result.isEmpty() || !unexplainedChanges())
            return;
        const QVector<ScrolledRect> moves = _result;
        _result.clear();
        std::fill(_used.begin(), _used.end(), 0);
        for (const ScrolledRect& r : moves) {
            if (believable(r))
                _movedLines.append(r);
        }
    }

    // Enough lines of text moved, or the rectangle covers the changes in
    // its columns.
    bool believable(const ScrolledRect& r)
    {
        computeMatches(r.shift);
        int movedLines = 0;
        for (int y = r.top; y <= r.bottom; ++y)
            movedLines += evidence(y, r.left, y, r.right) > 0 ? 1 : 0;
        if (movedLines >= MinSelfEvidentLines && movedLines >= std::abs(r.shift))
            return true;
        int otherChangedLines = 0;
        for (int y = 0; y < _lines; ++y) {
            if ((y < r.top || y > r.bottom) && lineChanged(y, r.left, r.right))
                ++otherChangedLines;
        }
        return otherChangedLines <= MaxOtherChangedLines;
    }

    bool unexplainedChanges() const
    {
        for (int i = 0; i < _size; ++i) {
            if (_changed[i] && !_used[i])
                return true;
        }
        return false;
    }

    bool rectFree(const ScrolledRect& r) const
    {
        for (int y = r.top; y <= r.bottom; ++y) {
            if (!rowFree(y, r.left, r.right))
                return false;
        }
        return true;
    }

    // Applications may scroll a window by moving lines of the full width,
    // and then redraw the windows next to it in their old place, like Emacs
    // does with windows side by side. That the lines of the windows next
    // to it are blank, or were redrawn, does not make those windows move.
    // Only the windows, between borders, whose text moved along with the
    // lines are part of the move. The application may have redrawn more
    // lines of these windows as moved, above and below the moved lines.
    void acceptMovedLines(int first, int last, int top, int bottom, int shift)
    {
        const int height = last - first + 1;
        // borders which stayed where they were on most of the lines
        auto isBorderColumn = [&](int x) {
            int borders = 0;
            for (int y = first; y <= last; ++y) {
                const int i = index(y, x);
                borders += isBorder(_new[i]) && _new[i] == _old[i] ? 1 : 0;
            }
            return borders * 2 > height;
        };

        // A window moved if more of its lines show the text from where
        // they came from, which is not blank, than the old text in their
        // place, and stayed if more of them show the old text. Otherwise
        // it looks the same either way. If no window moved, nothing
        // visible did.
        enum Motion { Stays, Same, Moves };
        struct Band
        {
            int left;
            int right;
            Motion motion;
        };
        std::vector<Band> bands;
        int count[3] = {0, 0, 0};
        for (int x = 0; x < _columns;) {
            if (isBorderColumn(x)) {
                ++x;
                continue;
            }
            const int left = x;
            while (x < _columns && !isBorderColumn(x))
                ++x;
            const int right = x - 1;
            int movedLines = 0;
            int stayedLines = 0;
            for (int y = first; y <= last; ++y) {
                const bool fromSource = sameText(y, y + shift, left, right);
                const bool inPlace = sameText(_new, y, _old, y, left, right);
                movedLines += fromSource && !inPlace && !lineBlank(y, left, right) ? 1 : 0;
                stayedLines += inPlace && !fromSource ? 1 : 0;
            }
            const Motion motion = movedLines > stayedLines ? Moves : stayedLines > movedLines ? Stays : Same;
            bands.push_back({left, right, motion});
            ++count[motion];
        }
        if (bands.size() < 2 || (count[Stays] == 0 && count[Same] == 0)) {
            accept({top, bottom, 0, _columns - 1, shift});
            return;
        }
        if (count[Moves] == 0)
            return;

        // Adjacent windows which moved make up one rectangle, with the
        // borders between them and the windows which look the same.
        computeMatches(shift);
        size_t b = 0;
        while (b < bands.size() && _result.size() < _maxRects) {
            if (bands[b].motion != Moves) {
                ++b;
                continue;
            }
            size_t end = b;
            for (size_t next = b + 1; next < bands.size() && bands[next].motion != Stays; ++next) {
                if (bands[next].motion == Moves)
                    end = next;
            }
            Area area;
            area.top = first;
            area.bottom = last;
            area.left = bands[b].left;
            area.right = bands[end].right;
            ScrolledRect rect;
            if (finalize(area, shift, rect))
                accept(rect);
            b = end + 1;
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

    bool columnChanged(int x, int top, int bottom) const
    {
        for (int y = top; y <= bottom; ++y) {
            const int i = index(y, x);
            if (_changed[i] && !_used[i])
                return true;
        }
        return false;
    }

    bool lineBlank(int y, int left, int right) const
    {
        for (int x = left; x <= right; ++x) {
            if (!isBlank(_new[index(y, x)]))
                return false;
        }
        return true;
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
            if (!lineBlank(y, area.left, area.right))
                area.top = y;
        }
        for (int y = area.bottom + 1; y < _lines && lineMatches(y, area.left, area.right); ++y) {
            if (!lineBlank(y, area.left, area.right))
                area.bottom = y;
        }

        int top = area.top;
        int bottom = area.bottom;
        if (shift > 0) {
            while (bottom < area.bottom + shift && rowFree(bottom + 1, area.left, area.right))
                ++bottom;
        } else {
            while (top > area.top + shift && rowFree(top - 1, area.left, area.right))
                --top;
        }

        if (bottom - top + 1 <= std::abs(shift))
            return false;

        int left = area.left;
        int right = area.right;
        while (left <= right && !columnChanged(left, top, bottom))
            ++left;
        while (right >= left && !columnChanged(right, top, bottom))
            --right;
        if (left > right)
            return false;

        out = {top, bottom, left, right, shift};
        return true;
    }

    bool lineChanged(int y, int left, int right) const
    {
        for (int x = left; x <= right; ++x) {
            const int i = index(y, x);
            if (_changed[i] && !_used[i])
                return true;
        }
        return false;
    }

    // Counts the characters on the target line y next to the columns from
    // left to right which contradict the move: in the same text, which
    // continues up to two blanks, characters which did not move along, and
    // further in the same window, that is, before a border, changes which
    // no move explains.
    int notMovedNextTo(int y, int left, int right, int shift) const
    {
        int count = 0;
        for (int direction = -1; direction <= 1; direction += 2) {
            int blanks = 0;
            for (int x = direction < 0 ? left - 1 : right + 1; x >= 0 && x < _columns; x += direction) {
                const int i = index(y, x);
                if (isBorder(_new[i]))
                    break;
                if (isBlank(_new[i])) {
                    ++blanks;
                    continue;
                }
                if (blanks < 2) {
                    // the same text, which may also have moved differently
                    blanks = 0;
                    count += _new[i] != _old[i + shift * _columns] ? 1 : 0;
                } else {
                    count += _changed[i] && !_used[i] ? 1 : 0;
                }
            }
        }
        return count;
    }

    // Rejects coincidental matches in unrelated redraws.
    bool plausible(const ScrolledRect& r, const Area& area, const std::vector<Anchor>& anchors) const
    {
        // characters of unique text which moved, each counted once
        std::vector<char> anchored(_size, 0);
        int anchorWeight = 0;
        for (const Anchor& a : anchors) {
            if (a.shift != r.shift || a.line < area.top || a.line > area.bottom
                || a.left < r.left || a.right > r.right)
                continue;
            for (int x = a.left; x <= a.right; ++x) {
                const int i = index(a.line, x);
                if (!anchored[i] && !isBlank(_new[i])) {
                    anchored[i] = 1;
                    ++anchorWeight;
                }
            }
        }
        if (anchorWeight < MinAnchorWeight)
            return false;

        // Lines of text move as a whole. If the moved part is only a
        // fragment of the text on its lines, it moved by chance.
        int movedLines = 0;
        long moved = 0;
        long notMoved = 0;
        for (int y = area.top; y <= area.bottom; ++y) {
            const long e = evidence(y, r.left, y, r.right);
            movedLines += e > 0 ? 1 : 0;
            moved += e;
            notMoved += notMovedNextTo(y, r.left, r.right, r.shift);
        }
        if (notMoved > moved)
            return false;

        if (movedLines >= MinSelfEvidentLines && movedLines >= std::abs(r.shift))
            return true;

        // Few lines moved a long way, like when paging through a document
        // so that a line or two remain visible. That is believable only if
        // the rectangle covers the changed area.
        int otherChangedLines = 0;
        for (int y = 0; y < _lines; ++y) {
            if ((y < r.top || y > r.bottom) && lineChanged(y, r.left, r.right))
                ++otherChangedLines;
        }
        return otherChangedLines <= MaxOtherChangedLines;
    }

    void detectRedrawnScrolls()
    {
        if (_result.size() >= _maxRects || !unexplainedChanges())
            return;

        std::vector<Anchor> anchors = findAnchors();

        // Examine the shifts with most anchored text first.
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

        // The rectangles grown from different anchors, and the lines moved
        // by the terminal emulation, may overlap. The largest one is the
        // window that scrolled, the smaller ones are likely parts of it, or
        // coincidences next to it. Accept the largest rectangle first, and
        // look for more in the rest of the image.
        while (_result.size() < _maxRects) {
            ScrolledRect best = {0, -1, 0, -1, 0};
            long bestSize = 0;
            long bestWeight = 0;
            for (const ScrolledRect& r : std::as_const(_movedLines)) {
                const long size = long(r.bottom - r.top + 1) * (r.right - r.left + 1);
                if (size > bestSize && rectFree(r)) {
                    best = r;
                    bestSize = size;
                    bestWeight = std::numeric_limits<long>::max();
                }
            }
            for (Anchor& a : anchors)
                a.covered = false;
            for (const auto& candidate : shifts) {
                const int shift = candidate.first;
                bool matchesValid = false;
                int seeds = 0;
                for (Anchor& seed : anchors) {
                    if (seed.shift != shift || seed.covered)
                        continue;
                    if (_used[index(seed.line, seed.left)] || _used[index(seed.line, seed.right)]) {
                        seed.covered = true;
                        continue;
                    }
                    if (seeds++ >= MaxSeedsPerShift)
                        break;
                    if (!matchesValid) {
                        computeMatches(shift);
                        matchesValid = true;
                    }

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
                    if (!finalize(area, shift, rect) || !plausible(rect, area, anchors))
                        continue;
                    const long size = long(rect.bottom - rect.top + 1) * (rect.right - rect.left + 1);
                    const long weight = evidence(rect.top, rect.left, rect.bottom, rect.right);
                    if (size > bestSize || (size == bestSize && weight > bestWeight)) {
                        best = rect;
                        bestSize = size;
                        bestWeight = weight;
                    }
                }
            }
            if (bestSize == 0)
                return;
            accept(best);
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
            if (_changed[i] && !_used[i])
                return false;
            borders += isBorder(_new[i]) ? 1 : 0;
        }
        return borders * 2 > bottom - top + 1;
    }

    bool sameText(const std::vector<quint32>& a, int lineA, const std::vector<quint32>& b, int lineB,
                  int left, int right) const
    {
        return std::equal(a.begin() + index(lineA, left), a.begin() + index(lineA, right) + 1,
                          b.begin() + index(lineB, left));
    }

    bool sameText(int newLine, int oldLine, int left, int right) const
    {
        return sameText(_new, newLine, _old, oldLine, left, right);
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

    // Whether the new lines from 'first' to 'last' showed the old lines
    // 'shift' lines below them, and that is telling.
    bool contextMatches(int first, int last, int shift, int left, int right) const
    {
        int text = 0;
        bool changed = false;
        for (int y = first; y <= last; ++y) {
            if (!sameText(y, y + shift, left, right))
                return false;
            for (int x = left; x <= right; ++x) {
                const int i = index(y, x);
                text += isBlank(_new[i]) ? 0 : 1;
                changed = changed || _changed[i];
            }
        }
        return changed && text >= MinAnchorWeight;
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
        for (int last = bottom; last > top && last >= bottom - MaxOtherChangedLines; --last) {
            const int height = last - top + 1;
            for (int k = qMin(MaxContextLines, height / 2); k >= MinContextLines; --k) {
                const int forward = last - k + 1 - top;
                if (contextMatches(top, top + k - 1, forward, left, right)
                    && mostlyChanged(top + k, last, left, right)
                    && !repeated(_old, last - k + 1, k, top, last, left, right)
                    && !repeated(_new, top, k, top, last, left, right)) {
                    accept({top, last, left, right, forward});
                    return;
                }
                if (contextMatches(last - k + 1, last, -forward, left, right)
                    && mostlyChanged(top, last - k, left, right)
                    && !repeated(_old, top, k, top, last, left, right)
                    && !repeated(_new, last - k + 1, k, top, last, left, right)) {
                    accept({top, last, left, right, -forward});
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
        while (x < _columns && _result.size() < _maxRects) {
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
                    const int i = index(y, column);
                    if (_changed[i] && !_used[i]) {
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

    // -- Continuing animations --

    bool quiet(int y, int x) const
    {
        const int i = index(y, x);
        return !_used[i] && !_changed[i] && isBlank(_new[i]);
    }

    bool columnsQuiet(int top, int bottom, int left, int right) const
    {
        for (int y = top; y <= bottom; ++y) {
            for (int x = left; x <= right; ++x) {
                if (!quiet(y, x))
                    return false;
            }
        }
        return true;
    }

    // Columns without changes are trimmed from the rectangles of redrawn
    // windows, so their width varies with the length of the scrolled lines.
    // Blank columns scroll onto blank columns, so the rectangle may as well
    // keep the width of a hinted one, which lets an ongoing animation
    // continue.
    void widenToHints(ScrolledRect& r, const QVector<ScrolledRect>& hints) const
    {
        for (const ScrolledRect& hint : hints) {
            if (hint.top != r.top || hint.bottom != r.bottom
                || hint.right < r.left - 1 || hint.left > r.right + 1)
                continue;
            if (hint.left < r.left && columnsQuiet(r.top, r.bottom, hint.left, r.left - 1))
                r.left = hint.left;
            if (hint.right > r.right && columnsQuiet(r.top, r.bottom, r.right + 1, hint.right))
                r.right = hint.right;
        }
    }

    const int _lines;
    const int _columns;
    const int _size;
    const int _maxRects;

    std::vector<quint32> _old;
    std::vector<quint32> _new;
    std::vector<char> _changed;
    std::vector<char> _used;
    std::vector<char> _matches;
    std::vector<int> _evidence;

    QVector<ScrolledRect> _result;
    // lines moved by the terminal emulation which do not explain all changes
    QVector<ScrolledRect> _movedLines;
};

}

QVector<ScrolledRect> Konsole::detectScrolledRects(const Character* oldImage,
                                                   const Character* newImage,
                                                   int lines, int columns,
                                                   const quint64* oldLineIds,
                                                   const quint64* newLineIds,
                                                   const QVector<ScrolledRect>& hints,
                                                   int maxRects)
{
    if (!oldImage || !newImage || lines < 2 || columns < 1 || maxRects < 1)
        return {};
    return Detector(oldImage, newImage, lines, columns, maxRects).run(oldLineIds, newLineIds, hints);
}
