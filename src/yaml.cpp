#include "yaml.h"

#include <QList>
#include <QVariantList>
#include <QVariantMap>

namespace {

constexpr int kMaxDepth = 32;

// The index just past a quoted scalar that starts at `from`, or -1 when it never closes.
qsizetype quotedEnd(const QString &text, qsizetype from) {
    const QChar quote = text[from];
    for (qsizetype i = from + 1; i < text.size(); ++i) {
        if (quote == '"' && text[i] == '\\')
            ++i;
        else if (text[i] == quote && quote == '\'' && i + 1 < text.size() && text[i + 1] == quote)
            ++i;
        else if (text[i] == quote)
            return i + 1;
    }
    return -1;
}

bool isQuote(const QString &text, qsizetype at) {
    return at < text.size() && (text[at] == '"' || text[at] == '\'');
}

QString unquote(const QString &quoted) {
    const QString inner = quoted.mid(1, quoted.size() - 2);
    if (quoted[0] == '\'')
        return QString(inner).replace("''", "'");
    QString out;
    for (qsizetype i = 0; i < inner.size(); ++i) {
        if (inner[i] != '\\' || i + 1 >= inner.size()) {
            out += inner[i];
            continue;
        }
        const QChar c = inner[++i];
        const int digits = c == 'x' ? 2 : c == 'u' ? 4 : c == 'U' ? 8 : 0;
        if (digits) {
            bool hex = false;
            const uint code = inner.mid(i + 1, digits).toUInt(&hex, 16);
            if (hex && code <= 0x10ffff) {
                out += QString::fromUcs4(reinterpret_cast<const char32_t *>(&code), 1);
                i += digits;
            }
        } else {
            out += c == 'n' ? QChar('\n') : c == 't' ? QChar('\t') : c == 'r' ? QChar('\r') : c == '0' ? QChar(0) : c;
        }
    }
    return out;
}

// Where the ':' after a block map's key is, or -1 when the line is not "key: value".
qsizetype keyEnd(const QString &text) {
    qsizetype i = 0;
    if (isQuote(text, 0) && (i = quotedEnd(text, 0)) < 0)
        return -1;
    if (text.startsWith('[') || text.startsWith('{'))
        return -1;
    for (; i < text.size(); ++i) {
        if (text[i] == ':' && (i + 1 == text.size() || text[i + 1].isSpace()))
            return i;
    }
    return -1;
}

bool isItem(const QString &text) {
    return text == "-" || text.startsWith("- ");
}

struct Line {
    int indent;
    QString text;
};

class Parser {
public:
    explicit Parser(const QString &text) {
        for (QString raw : text.split('\n')) {
            while (!raw.isEmpty() && raw.back().isSpace())
                raw.chop(1);
            int indent = 0;
            while (indent < raw.size() && raw[indent] == ' ')
                ++indent;
            const QString body = raw.mid(indent);
            if (!body.isEmpty() && !body.startsWith('#') && body != "---" && body != "...")
                m_lines.append({indent, body});
        }
    }

    QVariant parse(bool *ok) {
        const QVariant root = block(0);
        if (ok)
            *ok = m_ok && m_at == m_lines.size();
        return root;
    }

private:
    bool more() const { return m_ok && m_at < m_lines.size(); }

    QVariant block(int minIndent) {
        if (!more() || m_lines[m_at].indent < minIndent)
            return {};
        if (++m_depth > kMaxDepth)
            m_ok = false;
        const int indent = m_lines[m_at].indent;
        QVariant value;
        if (isItem(m_lines[m_at].text)) {
            value = list(indent);
        } else if (keyEnd(m_lines[m_at].text) >= 0) {
            value = map(indent);
        } else {
            const QString text = m_lines[m_at++].text;
            value = inlineValue(withContinuation(text, indent - 1));
        }
        --m_depth;
        return value;
    }

    QVariantList list(int indent) {
        QVariantList out;
        while (more() && m_lines[m_at].indent == indent && isItem(m_lines[m_at].text)) {
            Line &line = m_lines[m_at];
            qsizetype skip = 1;
            while (skip < line.text.size() && line.text[skip].isSpace())
                ++skip;
            // What follows "- " is a block of its own, indented as far as it starts.
            line.text = line.text.mid(skip);
            line.indent += int(skip);
            if (line.text.isEmpty())
                ++m_at;
            out.append(block(indent + 1));
        }
        return out;
    }

    QVariantMap map(int indent) {
        QVariantMap out;
        while (more() && m_lines[m_at].indent == indent && !isItem(m_lines[m_at].text)) {
            const QString text = m_lines[m_at].text;
            const qsizetype colon = keyEnd(text);
            if (colon < 0) {
                m_ok = false;
                break;
            }
            ++m_at;
            const QString key = inlineValue(text.left(colon)).toString();
            const QString rest = text.mid(colon + 1).trimmed();
            QVariant value;
            if (rest.startsWith('>') || rest.startsWith('|'))
                value = blockText(rest, indent);
            else if (!rest.isEmpty() && !rest.startsWith('#'))
                value = inlineValue(withContinuation(rest, indent));
            else if (more() && m_lines[m_at].indent == indent && isItem(m_lines[m_at].text))
                value = list(indent); // A list may sit at the same indent as its key.
            else
                value = block(indent + 1);
            if (!out.contains(key))
                out.insert(key, value);
        }
        return out;
    }

    // Text under "key: >-" or "key: |-": r2modman writes names past 80 columns that way.
    QString blockText(const QString &header, int indent) {
        QStringList lines;
        while (more() && m_lines[m_at].indent > indent)
            lines << m_lines[m_at++].text;
        return lines.join(header.startsWith('>') ? ' ' : '\n');
    }

    // Deeper lines after a value continue it: writers fold long text at 80 columns.
    QString withContinuation(QString text, int indent) {
        while (more() && m_lines[m_at].indent > indent) {
            const bool escapedBreak = text.startsWith('"') && text.endsWith('\\');
            if (escapedBreak)
                text.chop(1);
            text += (escapedBreak ? "" : " ") + m_lines[m_at++].text;
        }
        return text;
    }

    QVariant inlineValue(const QString &raw) {
        const QString text = raw.trimmed();
        if (text.startsWith('[') || text.startsWith('{')) {
            qsizetype at = 0;
            return flow(text, &at);
        }
        if (isQuote(text, 0)) {
            const qsizetype end = quotedEnd(text, 0);
            if (end > 0)
                return unquote(text.left(end));
            m_ok = false;
            return {};
        }
        const qsizetype comment = text.indexOf(" #");
        return (comment < 0 ? text : text.left(comment)).trimmed();
    }

    QVariant flow(const QString &text, qsizetype *at) {
        const auto skipSpace = [&] {
            while (*at < text.size() && text[*at].isSpace())
                ++*at;
        };
        if (++m_depth > kMaxDepth)
            m_ok = false;
        skipSpace();
        QVariant out;
        if (m_ok && *at < text.size() && (text[*at] == '[' || text[*at] == '{')) {
            const bool isMap = text[(*at)++] == '{';
            const QChar close = isMap ? '}' : ']';
            QVariantList items;
            QVariantMap entries;
            for (skipSpace(); m_ok && *at < text.size() && text[*at] != close; skipSpace()) {
                const QVariant first = flow(text, at);
                skipSpace();
                if (isMap) {
                    QVariant value;
                    if (*at < text.size() && text[*at] == ':') {
                        ++*at;
                        value = flow(text, at);
                        skipSpace();
                    }
                    entries.insert(first.toString(), value);
                } else {
                    items.append(first);
                }
                if (*at < text.size() && text[*at] == ',')
                    ++*at;
                else if (*at >= text.size() || text[*at] != close)
                    m_ok = false;
            }
            if (*at >= text.size())
                m_ok = false;
            ++*at;
            out = isMap ? QVariant(entries) : QVariant(items);
        } else if (m_ok && isQuote(text, *at)) {
            const qsizetype end = quotedEnd(text, *at);
            if (end > 0)
                out = unquote(text.mid(*at, end - *at));
            else
                m_ok = false;
            *at = end > 0 ? end : text.size();
        } else if (m_ok) {
            const qsizetype start = *at;
            while (*at < text.size() && !QStringLiteral(",]}").contains(text[*at])
                   && !(text[*at] == ':' && (*at + 1 == text.size() || text[*at + 1].isSpace())))
                ++*at;
            out = text.mid(start, *at - start).trimmed();
        }
        --m_depth;
        return out;
    }

    QList<Line> m_lines;
    qsizetype m_at = 0;
    int m_depth = 0;
    bool m_ok = true;
};

} // namespace

QVariant parseYaml(const QString &text, bool *ok) {
    return Parser(text).parse(ok);
}

QString quoteYaml(const QString &text) {
    QString out = "\"";
    for (const QChar c : text) {
        if (c == '"' || c == '\\')
            out += '\\';
        const uint code = c.unicode();
        if (code < 0x20 || (code >= 0x7f && code < 0xa0))
            out += QStringLiteral("\\x%1").arg(code, 2, 16, QChar('0'));
        else
            out += c;
    }
    return out + '"';
}
