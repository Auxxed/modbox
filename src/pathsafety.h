#pragma once

#include <QDir>
#include <QString>

// One file directly inside root, or empty when name is not a single segment.
// Game ids, store slugs and download names are untrusted text; joining them
// with + would let "../../x" leave the directory. Use childFile() instead.
// tests/check_child_paths.py refuses the concatenation.
inline QString childFile(const QString &root, const QString &name) {
    if (root.isEmpty() || name.isEmpty() || name == QLatin1String(".") || name == QLatin1String("..")
        || name.contains(QLatin1Char('/')) || name.contains(QLatin1Char('\\'))
        || name.contains(QLatin1Char(':')) || name.contains(QChar(0))
        || name.toUtf8().size() > 255)
        return {};
    for (const QChar c : name) {
        if (c.category() == QChar::Other_Control)
            return {};
    }
    const QString clean = QDir::cleanPath(root);
    if (clean.isEmpty())
        return {};
    return clean + QLatin1Char('/') + name;
}
