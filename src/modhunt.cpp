#include "modhunt.h"

#include "storeclient.h"

#include <QHash>
#include <QJsonArray>
#include <QSet>

#include <algorithm>
#include <cmath>

namespace {

QJsonArray toArray(const QStringList &list) {
    QJsonArray out;
    for (const QString &s : list)
        out.append(s);
    return out;
}

QStringList fromArray(const QJsonValue &value) {
    QStringList out;
    for (const QJsonValue &v : value.toArray())
        out << v.toString();
    return out;
}

} // namespace

bool ModHunt::isBase(const ModEntry &mod) {
    return !StoreClient::loaderFamily(mod).isEmpty() || StoreClient::githubTool(mod.id) != nullptr;
}

int ModHunt::testsLeft() const {
    return suspects.size() <= 1 ? 0 : int(std::ceil(std::log2(double(suspects.size()))));
}

ModHunt ModHunt::start(const QString &gameId, const ProfileEntry &pack) {
    QList<ModEntry> on;
    for (const ModEntry &m : pack.mods) {
        if (m.enabled)
            on.append(m);
    }
    std::stable_sort(on.begin(), on.end(), [](const ModEntry &a, const ModEntry &b) { return a.priority < b.priority; });
    if (on.size() < 2)
        return {};

    // Everything a mod needs first; loaders before all. Otherwise in load order.
    QList<ModEntry> order;
    QSet<QString> placed;
    const auto ready = [&](const ModEntry &m) {
        for (const ModEntry &other : on) {
            if (placed.contains(other.id) || other.id == m.id)
                continue;
            if (m.needs(other) || (isBase(other) && !isBase(m)))
                return false;
        }
        return true;
    };
    while (order.size() < on.size()) {
        auto next = std::find_if(on.cbegin(), on.cend(), [&](const ModEntry &m) { return !placed.contains(m.id) && ready(m); });
        if (next == on.cend()) // Mods that need each other: the first one left goes next
            next = std::find_if(on.cbegin(), on.cend(), [&](const ModEntry &m) { return !placed.contains(m.id); });
        placed.insert(next->id);
        order.append(*next);
    }

    ModHunt hunt;
    hunt.gameId = gameId;
    hunt.profile = pack.name;
    for (const ModEntry &m : on)
        hunt.original << m.id;
    for (const ModEntry &m : order)
        hunt.suspects << m.id;
    hunt.total = hunt.suspects.size();
    hunt.plan();
    return hunt;
}

void ModHunt::plan() {
    testing = suspects.size() > 1 ? suspects.mid(0, suspects.size() / 2) : QStringList();
}

void ModHunt::answer(bool stillBroken) {
    if (suspects.size() <= 1)
        return;
    if (stillBroken) {
        suspects = testing;
    } else {
        cleared += testing;
        for (const QString &id : std::as_const(testing))
            suspects.removeAll(id);
    }
    ++step;
    plan();
}

bool ModHunt::fit(const ProfileEntry &pack) {
    QSet<QString> there;
    for (const ModEntry &m : pack.mods)
        there.insert(m.id);
    const auto keep = [&](QStringList &list) { list.erase(std::remove_if(list.begin(), list.end(), [&](const QString &id) { return !there.contains(id); }), list.end()); };
    keep(original);
    keep(cleared);
    const int before = suspects.size();
    keep(suspects);
    if (suspects.isEmpty())
        return false;
    if (suspects.size() != before)
        plan();
    else
        keep(testing);
    return true;
}

QJsonObject ModHunt::toJson() const {
    return {{"gameId", gameId}, {"profile", profile}, {"original", toArray(original)}, {"suspects", toArray(suspects)},
            {"cleared", toArray(cleared)}, {"testing", toArray(testing)}, {"step", step}, {"total", total}};
}

ModHunt ModHunt::fromJson(const QJsonObject &obj) {
    ModHunt h;
    h.gameId = obj.value("gameId").toString();
    h.profile = obj.value("profile").toString();
    h.original = fromArray(obj.value("original"));
    h.suspects = fromArray(obj.value("suspects"));
    h.cleared = fromArray(obj.value("cleared"));
    h.testing = fromArray(obj.value("testing"));
    h.step = obj.value("step").toInt();
    h.total = obj.value("total").toInt();
    if (h.suspects.isEmpty() || h.profile.isEmpty())
        return {};
    return h;
}
