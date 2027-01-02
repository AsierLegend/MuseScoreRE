/*
 * SPDX-License-Identifier: GPL-3.0-only
 * MuseScore-Studio-CLA-applies
 *
 * MuseScore Studio
 * Music Composition & Notation
 *
 * Copyright (C) 2026 MuseScoreRE contributors
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 3 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */
#pragma once

#include <QLocale>
#include <QString>

#include "global/settings.h"
#include "global/types/translatablestring.h"

namespace mu::notation {

inline bool isSpanishUi()
{
    static const muse::Settings::Key kLangKey("languages", "language");
    const std::string code = muse::settings()->value(kLangKey).toString();
    if (code.empty() || code == "system") {
        return QLocale::system().language() == QLocale::Spanish;
    }
    return QString::fromStdString(code).startsWith(QLatin1String("es"), Qt::CaseInsensitive);
}

inline QString reTr(const char* en, const char* es)
{
    return QString::fromUtf8(isSpanishUi() ? es : en);
}

inline muse::TranslatableString reTrc(const char* ctx, const char* en, const char* es)
{
    return muse::TranslatableString(ctx, isSpanishUi() ? es : en);
}

} // namespace mu::notation
