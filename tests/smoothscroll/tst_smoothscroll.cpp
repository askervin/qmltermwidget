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

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QtTest>

#include <algorithm>

#include "History.h"
#include "ScreenWindow.h"
#include "ScrollDetector.h"
#include "Vt102Emulation.h"

using namespace Konsole;

namespace
{

struct Image
{
    int lines = 0;
    int columns = 0;
    QVector<Character> cells;
    QVector<quint64> ids;
    const Screen* screen = nullptr;
};

ScrolledRect rect(int top, int bottom, int left, int right, int shift)
{
    return {top, bottom, left, right, shift};
}

QString describe(QVector<ScrolledRect> rects)
{
    std::sort(rects.begin(), rects.end(), [](const ScrolledRect& a, const ScrolledRect& b) {
        return a.top != b.top ? a.top < b.top : a.left < b.left;
    });
    QStringList parts;
    for (const ScrolledRect& r : std::as_const(rects))
        parts << QStringLiteral("rows %1-%2 cols %3-%4 shift %5").arg(r.top).arg(r.bottom).arg(r.left).arg(r.right).arg(r.shift);
    return parts.isEmpty() ? QStringLiteral("none") : parts.join(QStringLiteral("; "));
}

Image textImage(const QStringList& rows, int columns)
{
    Image image;
    image.lines = rows.size();
    image.columns = columns;
    image.cells.fill(Character(), image.lines * columns);
    for (int y = 0; y < rows.size(); ++y) {
        for (int x = 0; x < qMin(columns, int(rows[y].size())); ++x)
            image.cells[y * columns + x].character = rows[y][x].unicode();
    }
    return image;
}

QVector<ScrolledRect> detect(const Image& before, const Image& after, const QVector<ScrolledRect>& hints = {})
{
    // like TerminalDisplay, which does not look for moves when switching
    // between the normal and the alternate screen
    if (before.screen != after.screen)
        return {};
    const bool ids = !before.ids.isEmpty() && !after.ids.isEmpty();
    return detectScrolledRects(before.cells.constData(), after.cells.constData(), before.lines, before.columns,
                               ids ? before.ids.constData() : nullptr, ids ? after.ids.constData() : nullptr,
                               hints);
}

// A distinct line of text whose first and last characters differ from
// those of its neighbors.
QString textLine(int i, int width)
{
    const QChar mark(QLatin1Char('a' + (i % 26 + 26) % 26));
    QString line = QStringLiteral("%1 line %2 of the text").arg(mark).arg(i);
    line = line.left(width - 2).leftJustified(width - 2, QLatin1Char('.'));
    return line + QLatin1Char(' ') + mark;
}

QStringList textLines(int first, int count, int width)
{
    QStringList lines;
    for (int i = first; i < first + count; ++i)
        lines << textLine(i, width);
    return lines;
}

// Two windows next to each other, separated by a vertical border.
QStringList sideBySide(const QStringList& left, const QStringList& right, int leftWidth)
{
    QStringList rows;
    for (int y = 0; y < qMax(left.size(), right.size()); ++y) {
        const QString l = y < left.size() ? left[y] : QString();
        const QString r = y < right.size() ? right[y] : QString();
        rows << l.leftJustified(leftWidth, QLatin1Char(' '), true) + QChar(0x2502) + r;
    }
    return rows;
}

// Shell output of the same commands given again and again.
QStringList repeatedCommands(const QStringList& block, int first, int count)
{
    QStringList lines;
    for (int i = first; i < first + count; ++i)
        lines << block[i % block.size()];
    return lines;
}

const QStringList lsBlock = {QStringLiteral("$ ls"), QStringLiteral("a  b  c")};
const QStringList seqBlock = {QStringLiteral("$ seq 3"), QStringLiteral("1"), QStringLiteral("2"), QStringLiteral("3")};

// A terminal emulation with a window onto it, like the one shown by
// TerminalDisplay.
class Terminal
{
public:
    Terminal(int lines, int columns)
        : _lines(lines), _columns(columns)
    {
        _emulation.setImageSize(lines, columns);
        _emulation.setHistory(HistoryTypeBuffer(1000));
        _window = _emulation.createWindow();
        _window->setWindowLines(lines);
    }

    void feed(const QByteArray& bytes) { _emulation.receiveData(bytes.constData(), int(bytes.size())); }

    // the image which the display would show next
    Image frame()
    {
        QMetaObject::invokeMethod(&_emulation, "showBulk", Qt::DirectConnection);
        Image image;
        image.lines = _lines;
        image.columns = _columns;
        const Character* cells = _window->getImage();
        image.cells = QVector<Character>(cells, cells + _lines * _columns);
        image.ids = _window->getLineIds();
        image.screen = _window->screen();
        return image;
    }

    ScreenWindow* window() const { return _window; }

private:
    const int _lines;
    const int _columns;
    Vt102Emulation _emulation;
    ScreenWindow* _window;
};

QByteArray numberedLines(int first, int last)
{
    QByteArray bytes;
    for (int i = first; i <= last; ++i)
        bytes += QStringLiteral("output line %1 of the command\r\n").arg(i).toUtf8();
    return bytes;
}

}

class TestSmoothScroll : public QObject
{
    Q_OBJECT

private slots:
    // -- Text redrawn by applications --

    void scrollUpFullWidth()
    {
        const Image before = textImage(textLines(0, 10, 24), 30);
        const Image after = textImage(textLines(3, 7, 24) + textLines(100, 3, 24), 30);
        QCOMPARE(describe(detect(before, after)), describe({rect(0, 9, 0, 23, 3)}));
    }

    void scrollDownFullWidth()
    {
        const Image before = textImage(textLines(0, 10, 24), 30);
        const Image after = textImage(textLines(100, 2, 24) + textLines(0, 8, 24), 30);
        QCOMPARE(describe(detect(before, after)), describe({rect(0, 9, 0, 23, -2)}));
    }

    // tmux panes side by side: the left one scrolls, the right one shows
    // the same command again and again.
    void scrollLeftPaneNextToRepeatedOutput()
    {
        const QStringList right = repeatedCommands(lsBlock, 0, 11);
        const QString status = QStringLiteral("[0] 0:bash*");
        const Image before = textImage(sideBySide(textLines(0, 11, 20), right, 25) << status, 51);
        const Image after = textImage(sideBySide(textLines(2, 9, 20) + textLines(50, 2, 20), right, 25) << status, 51);
        QCOMPARE(describe(detect(before, after)), describe({rect(0, 10, 0, 19, 2)}));
    }

    void scrollRightPaneNextToRepeatedOutput()
    {
        const QStringList left = repeatedCommands(seqBlock, 0, 11);
        const Image before = textImage(sideBySide(left, textLines(0, 11, 20), 25), 46);
        const Image after = textImage(sideBySide(left, textLines(1, 10, 20) + textLines(70, 1, 20), 25), 46);
        QCOMPARE(describe(detect(before, after)), describe({rect(0, 10, 26, 45, 1)}));
    }

    void scrollBothPanes()
    {
        const Image before = textImage(sideBySide(textLines(0, 11, 20), textLines(30, 11, 20), 25), 46);
        const Image after = textImage(sideBySide(textLines(2, 9, 20) + textLines(50, 2, 20),
                                                 textLines(60, 1, 20) + textLines(30, 10, 20), 25), 46);
        QCOMPARE(describe(detect(before, after)), describe({rect(0, 10, 0, 19, 2), rect(0, 10, 26, 45, -1)}));
    }

    // An editor pages forward: the last two lines are shown at the top,
    // and the status line changes.
    void pageForwardKeepsTwoLines()
    {
        const Image before = textImage(textLines(0, 10, 30) << QStringLiteral("file.txt  10%") << QString(), 40);
        const Image after = textImage(textLines(8, 10, 30) << QStringLiteral("file.txt  60%") << QString(), 40);
        QCOMPARE(describe(detect(before, after)), describe({rect(0, 9, 0, 29, 8)}));
    }

    void pageBackwardKeepsTwoLines()
    {
        const Image before = textImage(textLines(8, 10, 30) << QStringLiteral("file.txt  60%") << QString(), 40);
        const Image after = textImage(textLines(0, 10, 30) << QStringLiteral("file.txt  10%") << QString(), 40);
        QCOMPARE(describe(detect(before, after)), describe({rect(0, 9, 0, 29, -8)}));
    }

    void pageForwardInLeftWindow()
    {
        const QStringList right = textLines(40, 10, 20);
        const Image before = textImage(sideBySide(textLines(0, 10, 25), right, 30)
                                       << QStringLiteral("left.txt  10%                 right.txt"), 51);
        const Image after = textImage(sideBySide(textLines(8, 10, 25), right, 30)
                                      << QStringLiteral("left.txt  60%                 right.txt"), 51);
        QCOMPARE(describe(detect(before, after)), describe({rect(0, 9, 0, 24, 8)}));
    }

    void pageForwardKeepsOneLine()
    {
        const Image before = textImage(textLines(0, 10, 30) << QStringLiteral("file.txt  10%"), 40);
        const Image after = textImage(textLines(9, 10, 30) << QStringLiteral("file.txt  70%"), 40);
        QCOMPARE(describe(detect(before, after)), describe({rect(0, 9, 0, 29, 9)}));
    }

    void pageForwardWithoutOverlap()
    {
        const Image before = textImage(textLines(0, 10, 30) << QStringLiteral("file.txt  10%"), 40);
        const Image after = textImage(textLines(10, 10, 30) << QStringLiteral("file.txt  70%"), 40);
        QCOMPARE(describe(detect(before, after)), describe({}));
    }

    // A completely different text that happens to contain one of the old
    // lines elsewhere.
    void unrelatedRedrawWithCommonLine()
    {
        QStringList newLines = textLines(50, 10, 30);
        newLines[5] = textLine(2, 30);
        const Image before = textImage(textLines(0, 10, 30), 40);
        const Image after = textImage(newLines, 40);
        QCOMPARE(describe(detect(before, after)), describe({}));
    }

    void unrelatedRedrawWithCommonLines()
    {
        QStringList newLines = textLines(50, 12, 30);
        newLines[3] = textLine(9, 30);
        newLines[4] = textLine(10, 30);
        newLines[9] = textLine(1, 30);
        const Image before = textImage(textLines(0, 12, 30), 40);
        const Image after = textImage(newLines, 40);
        QCOMPARE(describe(detect(before, after)), describe({}));
    }

    // The output scrolled by the length of the repeated block: nothing
    // seems to move.
    void repeatedOutputScrolledByItsPeriod()
    {
        const Image before = textImage(repeatedCommands(lsBlock, 0, 12), 30);
        const Image after = textImage(repeatedCommands(lsBlock, 2, 12), 30);
        QCOMPARE(describe(detect(before, after)), describe({}));
    }

    void newCommandAfterRepeatedOutput()
    {
        QStringList beforeLines = repeatedCommands(seqBlock, 1, 11);
        beforeLines << QStringLiteral("$ seq 5");
        QStringList afterLines = beforeLines.mid(6);
        afterLines << QStringLiteral("1") << QStringLiteral("2") << QStringLiteral("3") << QStringLiteral("4")
                   << QStringLiteral("5") << QStringLiteral("$ ");
        const Image before = textImage(beforeLines, 30);
        const Image after = textImage(afterLines, 30);
        QCOMPARE(describe(detect(before, after)), describe({rect(0, 11, 0, 6, 6)}));
    }

    void clearScreen()
    {
        const Image before = textImage(textLines(0, 10, 30), 40);
        const Image after = textImage(QStringList(10, QString()), 40);
        QCOMPARE(describe(detect(before, after)), describe({}));
    }

    // Line numbers relative to the cursor stay where they are while the
    // text scrolls.
    void staticLineNumbersAreNotScrolled()
    {
        QStringList beforeLines;
        QStringList afterLines;
        for (int y = 0; y < 10; ++y) {
            const QString number = QStringLiteral("%1 ").arg(qAbs(y - 4), 3);
            beforeLines << number + textLine(y, 30);
            afterLines << number + textLine(y + 1, 30);
        }
        const Image before = textImage(beforeLines, 40);
        const Image after = textImage(afterLines, 40);
        QCOMPARE(describe(detect(before, after)), describe({rect(0, 9, 4, 33, 1)}));
    }

    void colorChangeIsNotScroll()
    {
        const Image before = textImage(textLines(0, 10, 30), 40);
        Image after = before;
        for (int x = 0; x < 40; ++x)
            after.cells[3 * 40 + x].backgroundColor = CharacterColor(COLOR_SPACE_SYSTEM, 4);
        QCOMPARE(describe(detect(before, after)), describe({}));
    }

    // A clock stays in place next to the text of a window which scrolled.
    // The rectangle grown from the long line, which is the most distinctive
    // text, cannot include the clock's line, but the larger rectangle of
    // the columns next to the clock covers all the lines of the window.
    void largestRectangleFirst()
    {
        auto window = [](int first) {
            QStringList rows;
            for (int i = first; i < first + 12; ++i)
                rows << textLine(i, i == 9 ? 29 : 20);
            rows[4] = rows[4].leftJustified(22) + QStringLiteral("[12:00]");
            return rows;
        };
        const QStringList left = repeatedCommands(lsBlock, 0, 12);
        const Image before = textImage(sideBySide(left, window(0), 10), 41);
        const Image after = textImage(sideBySide(left, window(1), 10), 41);
        QCOMPARE(describe(detect(before, after)), describe({rect(0, 11, 11, 32, 1)}));
    }

    void statusLineChangesWhilePaneScrolls()
    {
        const QStringList right = textLines(40, 11, 20);
        const Image before = textImage(sideBySide(textLines(0, 11, 20), right, 25)
                                       << QStringLiteral("[0] 0:bash*                12:00"), 46);
        const Image after = textImage(sideBySide(textLines(3, 8, 20) + textLines(60, 3, 20), right, 25)
                                      << QStringLiteral("[0] 0:bash*                12:01"), 46);
        QCOMPARE(describe(detect(before, after)), describe({rect(0, 10, 0, 19, 3)}));
    }

    void widenToOngoingAnimation()
    {
        const Image before = textImage(textLines(0, 10, 20), 30);
        const Image after = textImage(textLines(1, 9, 20) + textLines(20, 1, 20), 30);
        QCOMPARE(describe(detect(before, after, {rect(0, 9, 0, 25, 0)})), describe({rect(0, 9, 0, 25, 1)}));
        // not over text which did not move
        QCOMPARE(describe(detect(before, after, {rect(0, 8, 0, 25, 0)})), describe({rect(0, 9, 0, 19, 1)}));
    }

    // -- Lines moved by the terminal emulation --

    void movedLineIdsOfRepeatedOutput()
    {
        Image before = textImage(repeatedCommands(lsBlock, 0, 10), 30);
        Image after = textImage(repeatedCommands(lsBlock, 2, 10), 30);
        before.ids = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
        after.ids = {3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
        QCOMPARE(describe(detect(before, after)), describe({rect(0, 9, 0, 29, 2)}));
    }

    void movedLineIdsInTwoRegions()
    {
        Image before = textImage(textLines(0, 10, 20), 30);
        Image after = textImage(textLines(1, 4, 20) + textLines(30, 1, 20) + textLines(5, 1, 20)
                                + textLines(31, 1, 20) + textLines(6, 3, 20), 30);
        before.ids = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
        after.ids = {2, 3, 4, 5, 11, 6, 12, 7, 8, 9};
        QCOMPARE(describe(detect(before, after)), describe({rect(0, 4, 0, 29, 1), rect(6, 9, 0, 29, -1)}));
    }

    void movedLineIdsWithReplacedText()
    {
        Image before = textImage(textLines(0, 10, 20), 30);
        Image after = textImage(textLines(50, 10, 20), 30);
        before.ids = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
        after.ids = {3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
        QCOMPARE(describe(detect(before, after)), describe({}));
    }

    // -- Escape sequences through the terminal emulation --

    void emulationOutputScrolls()
    {
        Terminal terminal(10, 40);
        terminal.feed(numberedLines(1, 9));
        const Image before = terminal.frame();
        terminal.feed(numberedLines(10, 12));
        QCOMPARE(describe(detect(before, terminal.frame())), describe({rect(0, 9, 0, 39, 3)}));
    }

    void emulationScrollRegion()
    {
        Terminal terminal(10, 40);
        terminal.feed(numberedLines(1, 9) + "status");
        const Image before = terminal.frame();
        // scroll lines 3-8 up by two lines, then one line down
        terminal.feed("\x1b[3;8r\x1b[8;1H\nnew 1\n\rnew 2\x1b[r");
        const Image middle = terminal.frame();
        QCOMPARE(describe(detect(before, middle)), describe({rect(2, 7, 0, 39, 2)}));
        terminal.feed("\x1b[3;8r\x1b[3;1H\x1bMnew 0\x1b[r");
        QCOMPARE(describe(detect(middle, terminal.frame())), describe({rect(2, 7, 0, 39, -1)}));
    }

    void emulationInsertAndDeleteLines()
    {
        Terminal terminal(10, 40);
        terminal.feed(numberedLines(1, 9) + "last");
        const Image before = terminal.frame();
        terminal.feed("\x1b[5;1H\x1b[2L");
        const Image inserted = terminal.frame();
        QCOMPARE(describe(detect(before, inserted)), describe({rect(4, 9, 0, 39, -2)}));
        terminal.feed("\x1b[5;1H\x1b[3M");
        QCOMPARE(describe(detect(inserted, terminal.frame())), describe({rect(4, 9, 0, 39, 3)}));
    }

    // Applications scroll windows one after another and in both
    // directions between two updates of the display.
    void emulationScrollsSeveralRegions()
    {
        Terminal terminal(12, 40);
        terminal.feed(numberedLines(1, 11) + "status");
        const Image before = terminal.frame();
        terminal.feed("\x1b[1;5r\x1b[5;1H\nA\nB"     // lines 1-5 up by two
                      "\x1b[7;11r\x1b[7;1H\x1bMC"    // lines 7-11 down by one
                      "\x1b[r");
        QCOMPARE(describe(detect(before, terminal.frame())), describe({rect(0, 4, 0, 39, 2), rect(6, 10, 0, 39, -1)}));
    }

    // An editor scrolls and then redraws the line numbers of all lines.
    void emulationLinesChangedAfterScroll()
    {
        Terminal terminal(10, 40);
        for (int i = 0; i < 10; ++i)
            terminal.feed(QStringLiteral("\x1b[%1;1H%2 %3").arg(i + 1).arg(qAbs(i - 4), 3).arg(textLine(i, 30)).toUtf8());
        const Image before = terminal.frame();
        terminal.feed("\x1b[10;1H\n");
        for (int i = 0; i < 10; ++i)
            terminal.feed(QStringLiteral("\x1b[%1;1H%2").arg(i + 1).arg(qAbs(i - 3), 3).toUtf8());
        QCOMPARE(describe(detect(before, terminal.frame())), describe({rect(0, 9, 0, 39, 1)}));
    }

    void emulationClearScreen()
    {
        Terminal terminal(10, 40);
        terminal.feed(numberedLines(1, 20));
        const Image before = terminal.frame();
        terminal.feed("\x1b[H\x1b[2J$ ");
        QCOMPARE(describe(detect(before, terminal.frame())), describe({}));
    }

    void emulationAlternateScreen()
    {
        Terminal terminal(10, 40);
        terminal.feed(numberedLines(1, 20));
        const Image before = terminal.frame();
        terminal.feed("\x1b[?1049h\x1b[H\x1b[2J" + numberedLines(5, 12));
        const Image alternate = terminal.frame();
        QCOMPARE(describe(detect(before, alternate)), describe({}));
        terminal.feed("\x1b[?1049l");
        QCOMPARE(describe(detect(alternate, terminal.frame())), describe({}));
    }

    void emulationScrollThroughHistory()
    {
        Terminal terminal(10, 40);
        terminal.feed(numberedLines(1, 50));
        const Image bottom = terminal.frame();
        ScreenWindow* window = terminal.window();
        // like TerminalDisplay does when the user scrolls
        window->setTrackOutput(false);
        window->scrollTo(window->currentLine() - 4);
        const Image up = terminal.frame();
        QCOMPARE(describe(detect(bottom, up)), describe({rect(0, 9, 0, 39, -4)}));
        window->scrollTo(window->currentLine() - 7);
        const Image further = terminal.frame();
        QCOMPARE(describe(detect(up, further)), describe({rect(0, 9, 0, 39, -7)}));
        window->scrollTo(window->currentLine() + 6);
        const Image down = terminal.frame();
        QCOMPARE(describe(detect(further, down)), describe({rect(0, 9, 0, 39, 6)}));
        window->scrollTo(window->currentLine() + 5);
        window->setTrackOutput(true);
        QCOMPARE(describe(detect(down, terminal.frame())), describe({rect(0, 9, 0, 39, 5)}));
        // a jump longer than the window leaves nothing to follow
        window->setTrackOutput(false);
        window->scrollTo(window->currentLine() - 10);
        QCOMPARE(describe(detect(bottom, terminal.frame())), describe({}));
    }

    // tmux panes next to each other cannot be scrolled with the scroll
    // functions of the terminal, so tmux redraws the scrolled pane.
    void emulationRedrawnPane()
    {
        auto drawPane = [](int left, int first) {
            QByteArray bytes;
            for (int y = 0; y < 9; ++y)
                bytes += QStringLiteral("\x1b[%1;%2H%3").arg(y + 1).arg(left + 1).arg(textLine(first + y, 18)).toUtf8();
            return bytes;
        };
        Terminal terminal(10, 41);
        QByteArray border;
        for (int y = 0; y < 9; ++y)
            border += QStringLiteral("\x1b[%1;21H│").arg(y + 1).toUtf8();
        terminal.feed(drawPane(0, 0) + border + drawPane(21, 40) + "\x1b[10;1H[0] 0:bash*");
        const Image before = terminal.frame();
        terminal.feed(drawPane(21, 42));
        QCOMPARE(describe(detect(before, terminal.frame())), describe({rect(0, 8, 21, 38, 2)}));
    }

    // Emacs scrolls a window next to another one by deleting lines of the
    // full width, and redraws the other window in its old place. Most of
    // the lines of the other window are blank, which looks like they moved.
    void emulationScrolledNextToRedrawnWindow()
    {
        auto drawLeft = [](int y) {
            const QString text = y % 4 == 1 ? textLine(20 + y, 18) : QString();
            return QStringLiteral("\x1b[%1;1H%2|").arg(y + 1).arg(text.leftJustified(19)).toUtf8();
        };
        auto drawRight = [](int y, int line) {
            return QStringLiteral("\x1b[%1;21H%2").arg(y + 1).arg(textLine(line, 18)).toUtf8();
        };
        Terminal terminal(10, 40);
        QByteArray screen;
        for (int y = 0; y < 9; ++y)
            screen += drawLeft(y) + drawRight(y, y);
        terminal.feed(screen + "\x1b[10;1H[0] 0:bash*");
        const Image before = terminal.frame();
        QByteArray scroll = "\x1b[1;9r\x1b[1;1H\x1b[M\x1b[r";
        for (int y = 0; y < 9; ++y)
            scroll += drawLeft(y);
        terminal.feed(scroll + drawRight(8, 9));
        QCOMPARE(describe(detect(before, terminal.frame())), describe({rect(0, 8, 20, 37, 1)}));
    }

    // Emacs also moves a line of the full width to where the same text is
    // needed, by inserting lines in front of it, and redraws the rest. The
    // line moved by coincidence, as the window it is in scrolled by another
    // distance.
    void emulationMovedLineOfRepetitiveText()
    {
        auto drawLeft = [](int y) {
            const QString text = y % 4 == 1 ? textLine(20 + y, 18) : QString();
            return QStringLiteral("\x1b[%1;1H%2|").arg(y + 1).arg(text.leftJustified(19)).toUtf8();
        };
        auto drawRight = [](int y, int line) {
            const QString text = line % 6 == 3 ? QStringLiteral("Author: A. Writer") : textLine(line, 18);
            return QStringLiteral("\x1b[%1;21H%2").arg(y + 1).arg(text.leftJustified(19)).toUtf8();
        };
        Terminal terminal(12, 40);
        QByteArray screen;
        for (int y = 0; y < 11; ++y)
            screen += drawLeft(y) + drawRight(y, y);
        terminal.feed(screen + "\x1b[12;1H[0] 0:bash*");
        const Image before = terminal.frame();
        // the line 3 is needed on the line 8
        QByteArray redraw = "\x1b[4;9r\x1b[4;1H\x1b[5L\x1b[r";
        for (int y = 0; y < 11; ++y)
            redraw += drawLeft(y) + drawRight(y, y + 1);
        terminal.feed(redraw);
        QCOMPARE(describe(detect(before, terminal.frame())), describe({rect(0, 10, 20, 37, 1)}));
    }

    // -- Performance on a large screen --

    void benchmark_data()
    {
        QTest::addColumn<int>("kind");
        QTest::newRow("unrelated redraw") << 0;
        QTest::newRow("four panes scrolled") << 1;
        QTest::newRow("page forward") << 2;
        QTest::newRow("moved line ids") << 3;
    }

    void benchmark()
    {
        QFETCH(int, kind);
        const int lines = 60;
        const int width = 49;
        auto words = [](int seed) {
            QStringList rows;
            for (int y = 0; y < 60; ++y) {
                QString row;
                for (int w = 0; row.size() < 190; ++w)
                    row += QStringLiteral("w%1 ").arg((seed * 7919 + y * 104729 + w * 31) % 1000);
                rows << row.left(199);
            }
            return rows;
        };
        Image before;
        Image after;
        if (kind == 0) {
            before = textImage(words(1), 200);
            after = textImage(words(2), 200);
        } else if (kind == 1) {
            QStringList oldRows(lines);
            QStringList newRows(lines);
            for (int pane = 0; pane < 4; ++pane) {
                const QStringList o = textLines(pane * 100, lines, width - 2);
                const QStringList n = textLines(pane * 100 + pane + 1, lines, width - 2);
                for (int y = 0; y < lines; ++y) {
                    oldRows[y] += o[y].leftJustified(width - 1) + QChar(0x2502);
                    newRows[y] += n[y].leftJustified(width - 1) + QChar(0x2502);
                }
            }
            before = textImage(oldRows, 200);
            after = textImage(newRows, 200);
        } else if (kind == 2) {
            before = textImage(textLines(0, lines, 190), 200);
            after = textImage(textLines(lines - 2, lines, 190), 200);
        } else {
            before = textImage(words(1), 200);
            after = textImage(words(1).mid(3) + words(2).mid(0, 3), 200);
            for (int y = 0; y < lines; ++y) {
                before.ids << quint64(y + 1);
                after.ids << quint64(y + 4);
            }
        }
        QVector<ScrolledRect> rects;
        QBENCHMARK {
            rects = detect(before, after);
        }
        if (kind == 0)
            QCOMPARE(describe(rects), describe({}));
        if (kind == 1)
            QCOMPARE(rects.size(), 4);
        if (kind >= 2)
            QCOMPARE(rects.size(), 1);
    }

    // -- Sessions recorded from real applications --

    void recordedSessions_data()
    {
        QTest::addColumn<QString>("path");
        const QDir dir(QStringLiteral(RECORDINGS_DIR));
        const QStringList files = dir.entryList({QStringLiteral("*.json")}, QDir::Files, QDir::Name);
        for (const QString& file : files)
            QTest::newRow(qPrintable(file)) << dir.filePath(file);
        if (files.isEmpty())
            QSKIP("no recordings");
    }

    void recordedSessions();
};

namespace
{

struct Expectation
{
    enum Kind { Shift, Document, Any };
    Kind kind;
    int shift;
    int top;
    int bottom;
    int left;
    int right;

    bool contains(const ScrolledRect& r) const
    {
        return r.left >= left && r.right <= right && r.top >= top && r.bottom <= bottom;
    }
};

QString lineText(const Image& image, int y, int left, int right)
{
    QString text;
    for (int x = left; x <= right; ++x) {
        const Character& c = image.cells[y * image.columns + x];
        text += (c.rendition & RE_EXTENDED_CHAR) || c.character == 0 ? QChar(QLatin1Char(' ')) : QChar(c.character);
    }
    return text;
}

// The text of the lines of the area, without a window border and line
// numbers in front of them.
QStringList areaText(const Image& image, const Expectation& e, QVector<int>* margins = nullptr)
{
    static const QRegularExpression margin(QStringLiteral("^\\|?( *\\d+( |$))?"));
    QStringList rows;
    for (int y = e.top; y <= e.bottom; ++y) {
        QString row = lineText(image, y, e.left, e.right);
        while (row.endsWith(QLatin1Char(' ')))
            row.chop(1);
        const int start = int(margin.match(row).capturedLength());
        rows << row.mid(start);
        if (margins)
            margins->append(start);
    }
    return rows;
}

// Finds the line of the document shown at the top of the area, if the
// area shows a part of it.
int documentTop(const Image& image, const Expectation& e, const QStringList& document)
{
    QVector<int> margins;
    const QStringList rows = areaText(image, e, &margins);
    const int width = e.right - e.left + 1;
    auto shows = [&](int y, const QString& line) {
        // long lines may be cut at the edge of the window
        return rows[y] == line || (margins[y] + rows[y].size() >= width - 1 && line.startsWith(rows[y]));
    };
    int found = -1;
    for (int top = 0; top + int(rows.size()) <= int(document.size()); ++top) {
        int y = 0;
        while (y < rows.size() && shows(y, document[top + y]))
            ++y;
        if (y == rows.size()) {
            if (found >= 0)
                return -1;
            found = top;
        }
    }
    return found;
}

// Whether a line which moved could be told apart: it occurs exactly once in
// the area before and after the move.
bool identifiable(const Image& before, const Image& after, const Expectation& e, int shift)
{
    const QStringList old = areaText(before, e);
    const QStringList now = areaText(after, e);
    for (int y = 0; y < now.size(); ++y) {
        const int source = y + shift;
        if (source < 0 || source >= old.size() || now[y] != old[source] || now[y].size() < 6)
            continue;
        if (old.count(now[y]) == 1 && now.count(now[y]) == 1)
            return true;
    }
    return false;
}

}

// Replays a recorded session through the emulation. The display is updated
// like Emulation does it: 10 ms after the output stops, or at the latest
// 40 ms after it started. After each recorded action, the rectangles
// detected until the next action must add up to the expected moves.
void TestSmoothScroll::recordedSessions()
{
    QFETCH(QString, path);
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QJsonObject session = QJsonDocument::fromJson(file.readAll()).object();
    const int lines = session.value(QStringLiteral("lines")).toInt();
    const int columns = session.value(QStringLiteral("columns")).toInt();
    QVERIFY(lines > 0 && columns > 0);
    QStringList document;
    for (const QJsonValue& line : session.value(QStringLiteral("document")).toArray())
        document << line.toString();
    // 1: what is detected after each action, 2: also the images before
    // and after each action, 3: also the images of each update
    const int verbosity = qEnvironmentVariableIntValue("SMOOTHSCROLL_VERBOSE");

    Terminal terminal(lines, columns);
    Image shown = terminal.frame();
    Image segmentStart = shown;
    double firstOutput = -1;
    double lastOutput = -1;

    QString action = QStringLiteral("start");
    bool checked = false;
    QVector<Expectation> expectations;
    QVector<ScrolledRect> detected;
    QStringList failures;
    int frames = 0;

    auto update = [&]() {
        const Image next = terminal.frame();
        const QVector<ScrolledRect> rects = detect(shown, next);
        if (verbosity > 0 && !rects.isEmpty())
            qDebug("  frame %d: %s", frames, qPrintable(describe(rects)));
        if (verbosity > 2) {
            for (int y = 0; y < lines; ++y)
                qDebug("  frame %d %2d %s | %s", frames, y, qPrintable(lineText(shown, y, 0, columns - 1)),
                       qPrintable(lineText(next, y, 0, columns - 1)));
        }
        detected += rects;
        shown = next;
        firstOutput = lastOutput = -1;
        ++frames;
    };
    auto check = [&]() {
        QStringList problems;
        QStringList truth;
        for (const Expectation& e : std::as_const(expectations)) {
            if (e.kind == Expectation::Any)
                continue;
            int shift = 0;
            for (const ScrolledRect& r : std::as_const(detected))
                shift += e.contains(r) ? r.shift : 0;
            int expected = e.shift;
            if (e.kind == Expectation::Document) {
                // where the document is shown tells how far it moved
                const int before = documentTop(segmentStart, e, document);
                const int after = documentTop(shown, e, document);
                if (before < 0 || after < 0) {
                    problems << QStringLiteral("document not found");
                    continue;
                }
                expected = qAbs(after - before) <= e.bottom - e.top ? after - before : 0;
                const bool clear = expected == 0 || identifiable(segmentStart, shown, e, expected);
                truth << QStringLiteral("document moved by %1%2").arg(expected).arg(clear ? "" : ", not identifiable");
                // a move which cannot be told apart may be missed, but not
                // mistaken for another one
                if (!clear && shift == 0)
                    continue;
            }
            if (shift != expected)
                problems << QStringLiteral("expected shift %1 in rows %2-%3 cols %4-%5, got %6")
                                .arg(expected).arg(e.top).arg(e.bottom).arg(e.left).arg(e.right).arg(shift);
        }
        for (const ScrolledRect& r : std::as_const(detected)) {
            if (std::none_of(expectations.begin(), expectations.end(), [&](const Expectation& e) { return e.contains(r); }))
                problems << QStringLiteral("unexpected %1").arg(describe({r}));
        }
        if (verbosity > 1) {
            for (int y = 0; y < lines; ++y)
                qDebug("  %2d %s | %s", y, qPrintable(lineText(segmentStart, y, 0, columns - 1)),
                       qPrintable(lineText(shown, y, 0, columns - 1)));
        }
        if (verbosity > 0)
            qDebug("%s%s: %s%s", checked ? "" : "(unchecked) ", qPrintable(action), qPrintable(describe(detected)),
                   truth.isEmpty() ? "" : qPrintable(QStringLiteral(" (%1)").arg(truth.join(QStringLiteral(", ")))));
        if (checked && !problems.isEmpty())
            failures << QStringLiteral("%1: %2 (detected: %3)").arg(action, problems.join(QStringLiteral(", ")), describe(detected));
    };

    const QJsonArray events = session.value(QStringLiteral("events")).toArray();
    for (const QJsonValue& value : events) {
        const QJsonObject event = value.toObject();
        const double t = event.value(QStringLiteral("t")).toDouble();
        if (firstOutput >= 0 && t >= qMin(lastOutput + 10, firstOutput + 40))
            update();

        if (event.contains(QStringLiteral("out"))) {
            terminal.feed(QByteArray::fromBase64(event.value(QStringLiteral("out")).toString().toLatin1()));
            if (firstOutput < 0)
                firstOutput = t;
            lastOutput = t;
        } else if (event.contains(QStringLiteral("action"))) {
            check();
            action = event.value(QStringLiteral("action")).toString();
            const QJsonValue expect = event.value(QStringLiteral("expect"));
            checked = expect.isArray();
            expectations.clear();
            for (const QJsonValue& e : expect.toArray()) {
                const QJsonObject o = e.toObject();
                const QJsonValue shift = o.value(QStringLiteral("shift"));
                expectations.append({shift.isString() ? Expectation::Document
                                     : shift.isDouble() ? Expectation::Shift : Expectation::Any,
                                     shift.toInt(),
                                     o.value(QStringLiteral("top")).toInt(0),
                                     o.value(QStringLiteral("bottom")).toInt(lines - 1),
                                     o.value(QStringLiteral("left")).toInt(0),
                                     o.value(QStringLiteral("right")).toInt(columns - 1)});
            }
            detected.clear();
            segmentStart = shown;
        }
    }
    if (firstOutput >= 0)
        update();
    check();

    if (!failures.isEmpty())
        QFAIL(qPrintable(failures.join(QStringLiteral("\n"))));
}

QTEST_GUILESS_MAIN(TestSmoothScroll)

#include "tst_smoothscroll.moc"
