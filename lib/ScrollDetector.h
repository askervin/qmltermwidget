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
 * For every cell (x, y) inside the rectangle whose source row y + shift is
 * also inside the rectangle, newImage[y][x] equals oldImage[y + shift][x].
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
 * down to produce the new image. The cursor position is ignored.
 *
 * Detected rectangles with the same rows as one of the 'hints' are widened
 * to the hint's columns when the extra columns are blank and unchanged.
 */
QVector<ScrolledRect> detectScrolledRects(const Character* oldImage,
                                          const Character* newImage,
                                          int lines, int columns,
                                          const QVector<ScrolledRect>& hints = {},
                                          int maxRects = 8);

}

#endif // SCROLLDETECTOR_H
