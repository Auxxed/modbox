#pragma once

#include <QFileInfo>
#include <QString>

// A regular file whose real path is inside root. Symlinks are not: QFile::copy
// follows them and would pull a file from outside a dropped folder into the mod.
// Check with pathStaysInside() before copying. tests/check_plain_copies.py
// refuses a copy that skips the check.
inline bool pathStaysInside(const QString &rootDir, const QString &candidatePath) {
    const QFileInfo candidate(candidatePath);
    if (candidate.isSymLink() || !candidate.isFile())
        return false;
    const QString root = QFileInfo(rootDir).canonicalFilePath();
    const QString file = candidate.canonicalFilePath();
    if (root.isEmpty() || file.isEmpty())
        return false;
    return file == root || file.startsWith(root + QLatin1Char('/'));
}
