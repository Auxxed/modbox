#pragma once

#include <QString>
#include <QVariant>

// Reads the YAML that r2modman and Gale write into export.r2x: block and flow maps and lists,
// plain and quoted scalars, and long text folded over several lines. Every scalar comes back as a
// QString, maps as QVariantMap and lists as QVariantList. Anchors and tags are not followed.
QVariant parseYaml(const QString &text, bool *ok = nullptr);

// A string as a double-quoted YAML scalar.
QString quoteYaml(const QString &text);
