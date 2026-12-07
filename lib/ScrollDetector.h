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

#ifndef SCROLLDETECTOR_H
#define SCROLLDETECTOR_H

#include <QVector>

#include "Character.h"

namespace Konsole
{

/**
 * A rectangular area of the terminal image whose contents moved vertically
 * between two consecutive images.
 *
 * top, bottom, left and right are inclusive image coordinates.
 * shift is the number of lines the old contents moved: a positive value means
 * the contents moved up (new lines appeared at the bottom of the rectangle),
 * a negative value means they moved down (new lines appeared at the top).
 *
 * The new line y of the rectangle shows the old line y + shift, if that is
 * inside the rectangle, and otherwise a line that scrolled in.
 */
struct ScrolledRect
{
    int top;
    int bottom;
    int left;
    int right;
    int shift;
};

/** The moves that detectScrolledRects() looks for. */
enum class ScrollSources
{
    /** Lines moved by the terminal emulation, known from line identifiers. */
    MovedLines,
    /** Also text that the application redrew at another position. */
    MovedLinesAndRedrawnText,
};

/**
 * Compares two terminal images of size lines * columns (row-major) and returns
 * the non-overlapping rectangles in which the old contents were scrolled up or
 * down to produce the new image.
 *
 * A rectangle is a window that scrolled. At least two lines of text in it
 * show the text of other old lines, and the text around it stayed where it
 * was: the columns on both sides of it did not change, and neither did the
 * line above it and the lines below it, except for a status line and a
 * command line. Borders may change, like the thumb of a scroll bar. A part
 * of a larger change, which happens to show some text of the old image, is
 * not a scroll. Neither are moves narrower than eight columns, which are
 * more likely line numbers or marks than text.
 *
 * Moves are found in these ways:
 *
 * - The line identifiers of both images (see Screen::getLineIds()) tell
 *   which lines the terminal emulation moved, by scrolling or by inserting
 *   and deleting lines. Applications may also redraw parts of the moved
 *   lines in their old place, like Emacs does with a window next to the
 *   scrolled one. Only the columns whose text moved along with the lines
 *   are part of the move.
 *
 * - With ScrollSources::MovedLinesAndRedrawnText, also the windows that the
 *   application redrew at their new position are looked for, like tmux
 *   panes or editor windows side by side, which cannot be scrolled with the
 *   scrolling functions of the terminal. Text that occurs only once in both
 *   images, at the same columns but on different lines, anchors a move, and
 *   grows into the largest rectangle of text moved by the same distance.
 *   And when paging, editors keep a few lines of the old page at the other
 *   end of the new one, which are found by their position even if the same
 *   text occurs elsewhere on the screen. These moves are guessed from the
 *   text and may be wrong.
 *
 * Text is compared by its characters only, so that changed colors, like a
 * highlighted cursor line, do not prevent the detection. Blank columns next
 * to a rectangle are included in it, so that the rectangle of a window
 * does not depend on the length of the lines that scroll through it.
 */
QVector<ScrolledRect> detectScrolledRects(const Character* oldImage,
                                          const Character* newImage,
                                          int lines, int columns,
                                          const quint64* oldLineIds,
                                          const quint64* newLineIds,
                                          ScrollSources sources);

}

#endif // SCROLLDETECTOR_H
