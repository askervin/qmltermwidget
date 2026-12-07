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

/**
 * Compares two terminal images of size lines * columns (row-major) and returns
 * the non-overlapping rectangles in which the old contents were scrolled up or
 * down to produce the new image.
 *
 * Moves are found in three ways:
 *
 * - If line identifiers of both images are given (see
 *   Screen::getLineIds()), lines which the terminal emulation moved by
 *   scrolling are known exactly. They form rectangles of the full width,
 *   unless the application redrew windows next to the scrolled one in
 *   their old place. Then only the windows, between borders, whose text
 *   moved are part of the move. Applications also move lines only because
 *   the same text is needed elsewhere, and redraw the rest. Unless the
 *   moves explain all changes, they compete with the redrawn text below.
 *
 * - Applications which draw side by side windows, like tmux panes or
 *   vertically split editor windows, cannot use the scrolling functions of
 *   the terminal, and some applications redraw instead of scrolling. The
 *   moved text is then found by comparing the images: text which occurs
 *   only once in both images, at the same columns but on different lines,
 *   anchors a move. An anchor is grown into the largest rectangle whose
 *   text moved by the same number of lines, and the rectangle is a
 *   candidate if the lines moved as a whole and the rectangle explains the
 *   changes around it. The candidate with the largest area, including the
 *   lines moved by the terminal emulation, is accepted first, and more are
 *   looked for in the rest of the image.
 *
 * - When paging, editors keep the last lines of the old page at the top of
 *   the new one, or the first lines at the bottom when paging backward.
 *   Such lines are found even if they are too common to anchor a move, as
 *   long as they do not occur elsewhere in the window.
 *
 * Text is compared by its characters only, so that changed colors, like
 * a highlighted cursor line, do not prevent the detection.
 *
 * Detected rectangles with the same rows as one of the 'hints' are widened
 * to the hint's columns when the extra columns are blank and unchanged.
 */
QVector<ScrolledRect> detectScrolledRects(const Character* oldImage,
                                          const Character* newImage,
                                          int lines, int columns,
                                          const quint64* oldLineIds = nullptr,
                                          const quint64* newLineIds = nullptr,
                                          const QVector<ScrolledRect>& hints = {},
                                          int maxRects = 8);

}

#endif // SCROLLDETECTOR_H
