/**
 * \file HoverExpression.hpp
 * \brief Finds which expression is under the mouse
 * \author Diego Iastrubni diegoiast@gmail.com
 */

// SPDX-License-Identifier: MIT

#pragma once

#include <QString>

/// The word at this column, with what it belongs to: for `c` in `a->b.c` this is `a->b.c`.
/// Empty if its value cannot be displayed without running code, such as `f().c`.
QString hoverExpression(const QString &line, int column);
